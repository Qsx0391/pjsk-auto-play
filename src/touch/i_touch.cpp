#include "i_touch.h"

#include <thread>
#include <cmath>

#include <spdlog/spdlog.h>

namespace {

double CubicSpline(double slope_0, double slope_1, double t) {
    const double a = slope_0;
    const double b = -(2 * slope_0 + slope_1 - 3);
    const double c = -(-slope_0 - slope_1 + 2);
    return a * t + b * std::pow(t, 2) + c * std::pow(t, 3);
};

int Lerp(int a, int b, double t) { return static_cast<int>(a + (b - a) * t); };

} // namespace

namespace psh {

void TouchTaskStream::AddTask(Milliseconds offset, TouchAction action,
                              cv::Point pos) {
    if (tasks_.empty()) {
        if (action == TouchAction::Up || action == TouchAction::Move) {
            throw std::runtime_error("First task must be TouchAction::Down");
        }
    } else {
        TouchAction prev = tasks_.back().action;
        if ((action == TouchAction::Down && prev != TouchAction::Up) ||
            (action == TouchAction::Move && prev == TouchAction::Up) ||
            (action == TouchAction::Up && prev == TouchAction::Up)) {
            throw std::runtime_error("Invalid touch action sequence");
        }
    }
    tasks_.push_back(TouchTask{action, pos, offset});
}

void TouchTaskStream::AddTap(Milliseconds offset, cv::Point pos,
                             Milliseconds duration) {
    AddTask(offset, TouchAction::Down, pos);
    AddTask(offset + duration, TouchAction::Up, {});
}

void TouchTaskStream::AddSlide(Milliseconds offset, cv::Point from,
                               cv::Point to, Milliseconds duration,
                               Milliseconds step_delay,
                               double slope_in, double slope_out,
                               bool touch_down, bool touch_up) {
    if (touch_down) {
        AddTask(offset, TouchAction::Down, from);
    }
    for (auto cur_duration = step_delay; cur_duration < duration;
         cur_duration += step_delay) {
        double progress =
            CubicSpline(slope_in, slope_out,
                        static_cast<double>(cur_duration.count()) / duration.count());
        int cur_x = static_cast<int>(Lerp(from.x, to.x, progress));
        int cur_y = static_cast<int>(Lerp(from.y, to.y, progress));
        AddTask(offset + cur_duration, TouchAction::Move,
                cv::Point{cur_x, cur_y});
    }
    AddTask(offset + duration, TouchAction::Move, to);
    if (touch_up) {
        AddTask(offset + duration, TouchAction::Up, {});
    }
}

TouchExecutor::~TouchExecutor() { Shutdown(true); }

void TouchExecutor::SetBaseTime(TimePoint base_time) {
    std::lock_guard<std::mutex> lock(mutex_);
    base_time_ = base_time;
    cv_.notify_one();
}

bool TouchExecutor::Start() {
    int expected = kStop;
    if (touch_thread_.joinable() ||
        !run_flag_.compare_exchange_strong(expected, kRun)) {
        return false;
    }
    touch_thread_ = std::thread(&TouchExecutor::ProcessTouchTasksLoop, this);
    return true;
}

void TouchExecutor::SetDispatchObserver(
    std::function<void(TimePoint, TouchAction, int, cv::Point)> observer) {
    std::lock_guard<std::mutex> lock(mutex_);
    dispatch_observer_ = std::move(observer);
}

void TouchExecutor::Shutdown(bool force) {
    if (!force) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            run_flag_.store(kShutdown, std::memory_order_release);
        }
        cv_.notify_one();
        if (touch_thread_.joinable()) {
            touch_thread_.join();
        }
    } else {
        Stop();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (const int slot : slots_) {
        if (touch_.TouchUp(slot) && dispatch_observer_) {
            dispatch_observer_(Now(), TouchAction::Up, slot, {});
        }
    }
    slots_.clear();
    touch_tasks_ = {};
}

void TouchExecutor::Stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        run_flag_.store(kStop, std::memory_order_release);
    }
    cv_.notify_one();
    if (touch_thread_.joinable()) {
        touch_thread_.join();
    }
}

void TouchExecutor::Execute(std::unique_ptr<TouchTaskStream> task_stream) {
    if (task_stream->Empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    bool notify = touch_tasks_.empty() ||
                  task_stream->GetCurrent().offset <
                      touch_tasks_.top()->GetCurrent().offset;
    touch_tasks_.push(std::move(task_stream));
    if (notify) {
        cv_.notify_all();
    }
}

void TouchExecutor::Execute(const TouchTaskStream &task_stream) {
    Execute(std::make_unique<TouchTaskStream>(task_stream));
}

void TouchExecutor::Execute(TouchTaskStream &&task_stream) {
    Execute(std::make_unique<TouchTaskStream>(std::move(task_stream)));
}

void TouchExecutor::TouchTap(Milliseconds offset, cv::Point pos,
                             Milliseconds duration) {
    auto task_stream = std::make_unique<TouchTaskStream>();
    task_stream->AddTap(offset, pos, duration);
    Execute(std::move(task_stream));
}

void TouchExecutor::TouchSlide(Milliseconds offset, cv::Point from,
                               cv::Point to, Milliseconds duration,
                               Milliseconds step_delay,
                               double slope_in, double slope_out) {
    auto task_stream = std::make_unique<TouchTaskStream>();
    task_stream->AddSlide(offset, from, to, duration, step_delay,
                          slope_in, slope_out);
    Execute(std::move(task_stream));
}

TimePoint TouchExecutor::GetExecuteTime(const TouchTaskStream &task) const {
    return base_time_ + task.GetCurrent().offset;
}

void TouchExecutor::ProcessTouch(TouchTaskStream &task_stream) {
    const auto &curr = task_stream.GetCurrent();
    bool dispatched = false;
    switch (curr.action) {
        case TouchAction::Down: {
            int slot = touch_.TouchDown(curr.pos, &dispatched);
            if (slot == -1) {
                task_stream.cur_index_ = task_stream.tasks_.size();
                return;
            } else {
                task_stream.slot_index_ = slot;
            }
            slots_.insert(slot);
            break;
        }
        case TouchAction::Up: {
            int slot = task_stream.slot_index_;
            dispatched = touch_.TouchUp(slot);
            slots_.erase(slot);
            break;
        }
        case TouchAction::Move:
            dispatched = touch_.TouchMove(task_stream.slot_index_, curr.pos);
            break;
    }
    if (dispatched && dispatch_observer_) {
        dispatch_observer_(Now(), curr.action, task_stream.slot_index_, curr.pos);
    }
    task_stream.Next();
}

void TouchExecutor::ProcessTouchTasksLoop() {
    std::unique_lock<std::mutex> lock(mutex_);
    int run_flag;
    while ((run_flag = run_flag_.load(std::memory_order_acquire)) != kStop) {
        if (touch_tasks_.empty()) {
            if (run_flag == kShutdown) {
                return;
            }
            cv_.wait(lock);
            continue;
        }

        const auto deadline = GetExecuteTime(*touch_tasks_.top());
        const auto now = SteadyClock::now();
        if (deadline > now) {
            cv_.wait_until(lock, deadline);
            continue;
        }

        auto task_stream = touch_tasks_.top();
        touch_tasks_.pop();
        ProcessTouch(*task_stream);
        if (task_stream->HasNext()) {
            touch_tasks_.push(std::move(task_stream));
        }
    }
}

TouchController::TouchController(ITouch &touch) : touch_(touch) {
    for (int slot : touch.GetSupportedSlots()) {
        unused_slots_.push(slot);
        slot_pos_map_[slot] = kUnusedSlotPos;
    }
}

TouchExecutor TouchController::CreateExecutor() { return TouchExecutor(*this); }

std::vector<std::pair<int, cv::Point>>
TouchController::GetCurrentTouchPoints() {
    std::vector<std::pair<int, cv::Point>> points;
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &pair : slot_pos_map_) {
        if (pair.second != kUnusedSlotPos) {
            points.push_back(pair);
        }
    }
    return points;
}

int TouchController::TouchDown(cv::Point pos, bool* dispatched) {
    if (pos == kUnusedSlotPos) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (unused_slots_.empty()) {
        spdlog::warn("No available slots for touch");
        return -1;
    }
    int slot = unused_slots_.front();
    const bool sent = touch_.TouchDown(slot, pos);
    if (dispatched) *dispatched = sent;
    unused_slots_.pop();
    slot_pos_map_[slot] = pos;
    spdlog::debug("Touch down at slot {} position ({}, {})", slot, pos.x,
                  pos.y);
    return slot;
}

bool TouchController::TouchUp(int slot) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = slot_pos_map_.find(slot);
    if (it == slot_pos_map_.end()) {
        spdlog::warn("Slot {} is not supported", slot);
        return false;
    }
    if (it->second == kUnusedSlotPos) {
        spdlog::warn("Slot {} is not in use", slot);
        return false;
    }
    const bool sent = touch_.TouchUp(slot);
    it->second = kUnusedSlotPos;
    unused_slots_.push(slot);
    spdlog::debug("Touch up at slot {}", slot);
    return sent;
}

bool TouchController::TouchMove(int slot, cv::Point pos) {
    if (pos == kUnusedSlotPos) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = slot_pos_map_.find(slot);
    if (it == slot_pos_map_.end()) {
        spdlog::warn("Slot {} is not supported", slot);
        return false;
    }
    if (it->second == kUnusedSlotPos) {
        spdlog::warn("Slot {} is not in use", slot);
        return false;
    }
    const bool sent = touch_.TouchMove(slot, pos);
    it->second = pos;
    spdlog::debug("Touch move at slot {} position ({}, {})", slot, pos.x,
                  pos.y);
    return sent;
}

void TouchController::TouchTap(cv::Point pos, Milliseconds duration) {
    int slot = TouchDown(pos);
    if (slot != -1) {
        std::this_thread::sleep_for(duration);
        TouchUp(slot);
    }
}

} // namespace psh

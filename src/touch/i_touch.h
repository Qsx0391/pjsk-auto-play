#pragma once

#ifndef PSH_TOUCH_I_TOUCH_H_
#define PSH_TOUCH_I_TOUCH_H_

#include "common/time_utils.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <queue>
#include <mutex>
#include <thread>
#include <vector>
#include <unordered_set>
#include <unordered_map>

#include <opencv2/opencv.hpp>

namespace psh {

enum class TouchAction { Down, Up, Move };

struct TouchTask {
    TouchAction action;
    cv::Point pos;
    Milliseconds offset;
};

class ITouch {
public:
    virtual ~ITouch() {}
    virtual bool TouchDown(int slot_id, cv::Point pos) = 0;
    virtual bool TouchUp(int slot_id) = 0;
    virtual bool TouchMove(int slot_id, cv::Point pos) = 0;
    virtual const std::vector<int>& GetSupportedSlots() const = 0;
};

class TouchExecutor;
class TouchController;

class TouchTaskStream {
public:
    TouchTaskStream() = default;
    TouchTaskStream(const std::vector<TouchTask>& tasks) : tasks_(tasks) {}
    TouchTaskStream(std::vector<TouchTask>&& tasks)
        : tasks_(std::move(tasks)) {}
    TouchTaskStream(const TouchTaskStream& other) = default;
    TouchTaskStream(TouchTaskStream&& other) = default;

    bool Empty() const { return tasks_.empty(); }
    const TouchTask& GetCurrent() const { return tasks_[cur_index_]; }

    void AddTask(Milliseconds offset, TouchAction action, cv::Point pos);
    void AddTap(Milliseconds offset, cv::Point pos,
                Milliseconds duration = Milliseconds{20});
    void AddSlide(Milliseconds offset, cv::Point from, cv::Point to,
                  Milliseconds duration = Milliseconds{100},
                  Milliseconds step_delay = Milliseconds{5},
                  double slope_in = 1, double slope_out = 1,
                  bool touch_down = true, bool touch_up = true);

private:
    friend class TouchExecutor;

    bool HasNext() { return cur_index_ < tasks_.size(); }
    void Next() { ++cur_index_; }

    int cur_index_ = 0;
    int slot_index_ = -1;
    std::vector<TouchTask> tasks_;
};

class TouchExecutor {
public:
    virtual ~TouchExecutor();

    // All queued offsets are relative to the current base time.
    void SetBaseTime(TimePoint base_time);
    // Install before Start. Called after a successful backend dispatch.
    void SetDispatchObserver(std::function<void(TimePoint, TouchAction, int, cv::Point)> observer);

    bool Start();
    void Shutdown(bool force);
    void Stop();

    void Execute(std::unique_ptr<TouchTaskStream> task_stream);
    void Execute(const TouchTaskStream& task_stream);
    void Execute(TouchTaskStream&& task_stream);

    void TouchTap(Milliseconds offset, cv::Point pos,
                  Milliseconds duration = Milliseconds{20});
    void TouchSlide(Milliseconds offset, cv::Point from, cv::Point to,
                    Milliseconds duration = Milliseconds{100},
                    Milliseconds step_delay = Milliseconds{5},
                    double slope_in = 1, double slope_out = 1);

private:
    friend class TouchController;

    static const int kStop = 0;
    static const int kShutdown = 1;
    static const int kRun = 2;

    TouchExecutor(TouchController& touch) : touch_(touch) {}
    TimePoint GetExecuteTime(const TouchTaskStream& task) const;
    void ProcessTouch(TouchTaskStream& task_stream);
    void ProcessTouchTasksLoop();

    TouchController& touch_;

    struct TouchTaskStreamComp {
        bool operator()(const std::shared_ptr<TouchTaskStream>& lhs,
                        const std::shared_ptr<TouchTaskStream>& rhs) const {
            const auto& left = lhs->GetCurrent();
            const auto& right = rhs->GetCurrent();
            if (left.offset != right.offset) {
                return left.offset > right.offset;
            }
            const auto priority = [](TouchAction action) {
                return action == TouchAction::Move ? 0 : action == TouchAction::Up ? 1 : 2;
            };
            return priority(left.action) > priority(right.action);
        }
    };

    std::priority_queue<std::shared_ptr<TouchTaskStream>,
                        std::vector<std::shared_ptr<TouchTaskStream>>,
                        TouchTaskStreamComp>
        touch_tasks_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::atomic_int run_flag_ = kStop;
    std::thread touch_thread_;
    std::unordered_set<int> slots_;

    TimePoint base_time_{};
    std::function<void(TimePoint, TouchAction, int, cv::Point)> dispatch_observer_;
};

class TouchController {
public:
    TouchController(ITouch& touch);
    virtual ~TouchController() {}

    int TouchDown(cv::Point pos, bool* dispatched = nullptr);
    bool TouchUp(int slot);
    bool TouchMove(int slot, cv::Point pos);
    void TouchTap(cv::Point pos, Milliseconds duration = Milliseconds{20});

    std::size_t SlotCapacity() const { return touch_.GetSupportedSlots().size(); }
    TouchExecutor CreateExecutor();

    std::vector<std::pair<int, cv::Point>> GetCurrentTouchPoints();

private:
    friend class TouchExecutor;

    inline static const cv::Point kUnusedSlotPos = cv::Point{-1, -1};

    ITouch& touch_;

    std::mutex mutex_;
    std::queue<int> unused_slots_;
    std::unordered_map<int, cv::Point> slot_pos_map_;
};

} // namespace psh

#endif // !PSH_TOUCH_I_TOUCH_H_

#include "story/story_auto_reader.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "common/finalizer.hpp"
#include "common/interruptible_wait.h"
#include "common/time_utils.h"
#include "scene/scene_navigation.h"
#include "scene/scene_stability.h"

namespace psh {
namespace {

using namespace std::chrono;
const std::vector<SceneId> kStoryLists{
    SceneId::StoryChoosing1, SceneId::StoryChoosing2};
constexpr auto kNavigationTimeout = 15s;
constexpr auto kButtonRetryInterval = 1s;
constexpr auto kButtonTimeout = 30s;

bool IsStoryList(SceneId id) {
    return id == SceneId::StoryChoosing1 || id == SceneId::StoryChoosing2;
}

} // namespace

StoryAutoReader::StoryAutoReader(TouchController &touch, IScreen &screen)
    : touch_(touch), screen_(screen) {}

StoryAutoReader::~StoryAutoReader() { Stop(); }

bool StoryAutoReader::Start(int loop_count) {
    if (run_flag_.load(std::memory_order_acquire)) {
        spdlog::info("Auto read already running");
        return false;
    }
    if (worker_.joinable()) {
        worker_.join();
    }

    SetLoopCount(loop_count);
    run_flag_.store(true, std::memory_order_release);
    try {
        worker_ = std::thread(&StoryAutoReader::MainLoop, this);
    } catch (...) {
        run_flag_.store(false, std::memory_order_release);
        throw;
    }

    return true;
}

void StoryAutoReader::Stop() {
    run_flag_.store(false, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void StoryAutoReader::MainLoop() {
    Finalizer finalizer([this]() {
        run_flag_.store(false, std::memory_order_release);
        emit stopped();
        spdlog::info("Auto read stopped");
    });
    try {
        spdlog::info("Auto read started");
        ReadStories();
    } catch (const std::exception &e) {
        spdlog::error("Auto read error: {}", e.what());
    }
}

bool StoryAutoReader::Swipe(cv::Point from, cv::Point to) {
    if (!InterruptibleWait(run_flag_)) {
        return false;
    }
    constexpr auto kSwipeDuration = 400ms;
    auto executor = touch_.CreateExecutor();
    if (!executor.Start()) {
        throw std::runtime_error("Could not start the story list swipe");
    }
    executor.SetBaseTime(Now());
    executor.TouchSlide(0ms, from, to, kSwipeDuration, 20ms);
    executor.Shutdown(!InterruptibleWait(run_flag_, kSwipeDuration));
    return InterruptibleWait(run_flag_);
}

void StoryAutoReader::Tap(const Scene& scene, SceneItem button) {
    const auto point = scene.GetButton(button);
    if (InterruptibleWait(run_flag_)) {
        touch_.TouchTap(point);
    }
}

std::shared_ptr<const Scene> StoryAutoReader::WaitForScene(
    const std::vector<SceneId>& scenes, Milliseconds timeout) {
    SceneStability stability([this] { return !InterruptibleWait(run_flag_); });
    return stability.WaitForMatch(
        scenes, [this] { return frame_ = screen_.GetFrame().img; },
        timeout);
}

bool StoryAutoReader::Navigate(const Scene& source, SceneItem button) {
    const auto result = WaitForSceneExit(
        source, [this] { return frame_ = screen_.GetFrame().img; }, run_flag_,
        [] { return false; }, [&] { Tap(source, button); }, kButtonTimeout, 30);
    if (result.status == SceneExit::TimedOut) {
        spdlog::warn("Auto read timed out after tapping '{}' in '{}'",
                     GetSceneItemName(button).toStdString(), source.name.toStdString());
    }
    return result.status == SceneExit::Left;
}

bool StoryAutoReader::OpenStory(const Scene& list) {
    const auto list_region = list.GetRect(SceneItem::StoryList);
    // Both list layouts use 112-pixel row spacing at 1280x720.
    const int row_height = frame_.rows * 112 / 720;
    const cv::Rect bounds(0, 0, frame_.cols, frame_.rows);
    const int swipe_inset = row_height / 5;
    if (row_height < 2 || list_region.empty() || (list_region & bounds) != list_region ||
        list_region.height <= row_height + 2 * swipe_inset + 1) {
        throw std::runtime_error("Invalid 'story_list' rectangle in '" +
                                 list.name.toStdString() + "'");
    }
    const int center_x = list_region.x + list_region.width / 2;
    const cv::Point upper(center_x, list_region.y + swipe_inset);
    const cv::Point lower(center_x, list_region.br().y - 1 - swipe_inset);
    const int first_y = list_region.br().y - 1 - row_height / 3;
    const int last_y = list_region.y + row_height / 10;

    auto scroll = [&](cv::Point from, cv::Point to) -> std::optional<bool> {
        const cv::Mat before = frame_(list_region).clone();
        if (!Swipe(from, to) || !InterruptibleWait(run_flag_, 450ms)) {
            return std::nullopt;
        }
        frame_ = screen_.GetFrame().img;
        if (!list.Check(frame_) || (list_region & cv::Rect(
                0, 0, frame_.cols, frame_.rows)) != list_region) {
            throw std::runtime_error("Story list disappeared while scrolling");
        }
        return cv::norm(before, frame_(list_region), cv::NORM_L1) /
                   (before.total() * before.channels()) > 2.0;
    };

    constexpr int kScrollLimit = 30;
    for (int i = 0; ; ++i) {
        if (i == kScrollLimit) {
            throw std::runtime_error("Could not reach the bottom of the story list");
        }
        const auto moved = scroll(lower, upper);
        if (!moved) {
            return false;
        }
        if (!*moved) {
            break;
        }
    }

    for (int page = 0; page < kScrollLimit; ++page) {
        // Half-row steps also cover rows whose centers shift after scrolling.
        for (int y = first_y; y >= last_y; y -= row_height / 2) {
            if (!InterruptibleWait(run_flag_)) {
                return false;
            }
            for (int attempt = 0; attempt < 2; ++attempt) {
                if (!InterruptibleWait(run_flag_)) {
                    return false;
                }
                touch_.TouchTap({center_x, y});
                if (!InterruptibleWait(run_flag_, 500ms)) {
                    return false;
                }
                const auto scene = WaitForScene(
                    {SceneId::StoryConfirm, list.id}, kNavigationTimeout);
                if (!scene) {
                    if (!InterruptibleWait(run_flag_)) {
                        return false;
                    }
                    throw std::runtime_error("Unrecognized screen after choosing a story");
                }
                if (scene->id == SceneId::StoryConfirm) {
                    return ConfirmStory(*scene);
                }
            }
        }
        // Keep some overlap with the previous page when looking for higher rows.
        const auto moved = scroll(upper, {upper.x, lower.y - row_height});
        if (!moved || !*moved) {
            return false;
        }
    }
    throw std::runtime_error("Story list search limit reached");
}

bool StoryAutoReader::ConfirmStory(const Scene& confirmation) {
    Tap(confirmation, SceneItem::ContinuousReading);
    if (!InterruptibleWait(run_flag_, 200ms)) {
        return false;
    }
    Tap(confirmation, SceneItem::Confirm);
    return true;
}

bool StoryAutoReader::ReadStory(bool retry_confirmation) {
    const auto reading = Scenes::GetSceneCopy(GetSceneDefinition(SceneId::StoryReading).name);
    const auto pass = reading.btns.value(GetSceneItemName(SceneItem::Pass));
    const auto confirm_deadline = steady_clock::now() + kButtonTimeout;
    auto next_retry = steady_clock::now() + kButtonRetryInterval;
    SceneStability stability;
    // Allow the confirmation dialog and its transition to clear before tapping.
    for (bool running = InterruptibleWait(run_flag_, 1000ms); running; running = InterruptibleWait(run_flag_, 100ms)) {
        frame_ = screen_.GetFrame().img;
        auto scene = Scenes::MatchScene(
            {SceneId::StoryReward, SceneId::StoryChoosing1,
             SceneId::StoryChoosing2, SceneId::StoryEventChoosing}, frame_);
        if (!scene) {
            scene = Scenes::MatchScene({SceneId::StoryConfirm}, frame_, 40.0);
        }
        const auto detected = scene ? scene->id : SceneId::Count;
        const auto now = steady_clock::now();
        stability.Observe(detected, now);
        if (scene && !stability.IsStableFor(scene->check.stable_for, now)) {
            continue;
        }
        if (scene && scene->id == SceneId::StoryReward) {
            return Navigate(*scene, SceneItem::Confirm);
        }
        if (scene && IsStoryList(scene->id)) {
            return true;
        }
        if (scene && scene->id == SceneId::StoryEventChoosing) {
            spdlog::warn("Auto read returned to event selection during reading");
            return false;
        }
        if (detected == SceneId::StoryConfirm) {
            if (now >= confirm_deadline) {
                spdlog::warn("Auto read is waiting for the story confirmation to close");
                return false;
            }
            if (retry_confirmation && now >= next_retry) {
                Tap(*scene, SceneItem::Confirm);
                next_retry = steady_clock::now() + kButtonRetryInterval;
            }
            continue;
        }
        if (retry_confirmation && !stability.IsStableFor(600ms, now)) {
            continue;
        }
        if (!frame_.empty() && InterruptibleWait(run_flag_)) {
            const cv::Rect bounds(0, 0, frame_.cols, frame_.rows);
            const cv::Point fallback(frame_.cols * 400 / 1280, frame_.rows * 400 / 720);
            touch_.TouchTap(pass && bounds.contains(*pass) ? *pass : fallback);
        }
    }
    return false;
}

void StoryAutoReader::ReadStories() {
    const std::vector<SceneId> scenes{
        SceneId::StoryReward, SceneId::StoryConfirm, SceneId::StoryChoosing1,
        SceneId::StoryChoosing2, SceneId::StoryEventChoosing, SceneId::StoryReading};
    Milliseconds recognition_timeout = 5s;
    std::uint64_t completed_rounds = 0;
    while (InterruptibleWait(run_flag_)) {
        const auto scene = WaitForScene(scenes, recognition_timeout);
        if (!scene) {
            if (InterruptibleWait(run_flag_)) {
                spdlog::warn("Auto read could not identify a supported screen");
            }
            return;
        }
        recognition_timeout = kNavigationTimeout;
        bool opened = true;
        bool retry_confirmation = false;
        switch (scene->id) {
        case SceneId::StoryEventChoosing:
            if (!Navigate(*scene, SceneItem::Confirm)) {
                return;
            }
            continue;
        case SceneId::StoryChoosing1:
        case SceneId::StoryChoosing2:
            opened = OpenStory(*scene);
            retry_confirmation = true;
            break;
        case SceneId::StoryConfirm:
            opened = ConfirmStory(*scene);
            retry_confirmation = true;
            break;
        default:
            break;
        }
        if (!InterruptibleWait(run_flag_) || (opened && !ReadStory(retry_confirmation))) {
            return;
        }
        const auto returned = WaitForScene(
            {SceneId::StoryChoosing1, SceneId::StoryChoosing2, SceneId::StoryEventChoosing},
            kNavigationTimeout);
        if (!returned ||
            (IsStoryList(returned->id) && !Navigate(*returned, SceneItem::Exit))) {
            return;
        }
        if (!opened) {
            spdlog::warn("Auto read found no readable story in the current event");
            return;
        }
        ++completed_rounds;
        if (const int limit = loop_count_.load(std::memory_order_relaxed);
            limit > 0 && completed_rounds >= static_cast<std::uint64_t>(limit)) {
            spdlog::info("Auto read completed {} rounds", completed_rounds);
            return;
        }
    }
}

} // namespace psh

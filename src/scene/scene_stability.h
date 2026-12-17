#pragma once

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <utility>

#include "common/interruptible_wait.h"
#include "scene/scenes.h"

namespace psh {

class SceneStability {
public:
    using Clock = std::chrono::steady_clock;

    explicit SceneStability(std::function<bool()> should_exit = [] { return false; })
        : should_exit_(std::move(should_exit)) {}

    std::shared_ptr<const Scene> WaitForMatch(
        const std::vector<SceneId>& scenes, const std::function<cv::Mat()>& capture,
        std::chrono::milliseconds timeout) {
        using namespace std::chrono_literals;
        Reset();
        const auto deadline = Clock::now() + timeout;
        do {
            if (should_exit_()) {
                return nullptr;
            }
            const auto image = capture();
            if (should_exit_()) {
                return nullptr;
            }
            auto scene = Match(scenes, image);
            if (should_exit_()) {
                return nullptr;
            }
            if (scene && IsStableFor(scene->check.stable_for)) {
                return scene;
            }

            const auto next_poll = std::min(deadline, Clock::now() + 100ms);
            if (!InterruptibleWaitUntil(next_poll, should_exit_)) {
                return nullptr;
            }
        } while (Clock::now() < deadline);
        return nullptr;
    }

    void Reset() {
        since_.reset();
    }

    std::shared_ptr<const Scene> Match(const std::vector<SceneId>& scenes,
                                       const cv::Mat& image) {
        auto scene = Scenes::MatchScene(scenes, image);
        Observe(scene ? scene->id : SceneId::Count);
        return scene;
    }

    void Observe(SceneId detected, Clock::time_point now = Clock::now()) {
        if (!since_ || detected != candidate_) {
            candidate_ = detected;
            since_ = now;
        }
    }

    bool IsStableFor(Clock::duration duration,
                     Clock::time_point now = Clock::now()) const {
        return since_ && now - *since_ >= duration;
    }

private:
    std::function<bool()> should_exit_;
    SceneId candidate_ = SceneId::Count;
    std::optional<Clock::time_point> since_;
};

} // namespace psh

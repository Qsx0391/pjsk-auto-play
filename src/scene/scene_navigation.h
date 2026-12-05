#pragma once

#include <algorithm>
#include <chrono>
#include <functional>

#include "common/interruptible_wait.h"
#include "scene/scene_stability.h"

namespace psh {

enum class SceneExit { Left, Interrupted, TimedOut, ReachedDestination };

struct SceneExitResult {
    SceneExit status;
    std::shared_ptr<const Scene> destination{};
};

inline SceneExitResult WaitForSceneExit(
    const Scene& source, const std::function<cv::Mat()>& capture,
    const std::atomic_bool& running, const std::function<bool()>& should_interrupt,
    const std::function<void()>& tap, std::chrono::milliseconds timeout,
    int max_attempts, const std::vector<SceneId>& destinations = {}) {
    using namespace std::chrono;
    using Clock = SceneStability::Clock;
    const auto deadline = Clock::now() + timeout;
    auto next_attempt = Clock::now();
    int attempts = 0;
    SceneStability stability;
    const auto interrupted = [&] {
        return !InterruptibleWait(running) || should_interrupt();
    };
    while (!interrupted()) {
        const auto image = capture();
        if (interrupted()) {
            return {SceneExit::Interrupted};
        }
        if (!image.empty() && !destinations.empty()) {
            if (auto destination = Scenes::MatchScene(destinations, image)) {
                return {SceneExit::ReachedDestination, std::move(destination)};
            }
        }
        const bool matches = !image.empty() && source.Check(image);
        const auto now = Clock::now();
        if (now >= deadline) {
            return {SceneExit::TimedOut};
        }
        if (image.empty()) {
            stability.Reset();
        } else {
            stability.Observe(matches ? source.id : SceneId::Count, now);
            if (!matches && stability.IsStableFor(200ms, now)) {
                return {SceneExit::Left};
            }
            if (matches && tap && attempts < max_attempts && now >= next_attempt &&
                (attempts == 0 || stability.IsStableFor(200ms, now))) {
                if (interrupted()) {
                    return {SceneExit::Interrupted};
                }
                tap();
                ++attempts;
                next_attempt = Clock::now() + 1s;
            }
        }
        const auto next_poll = std::min(deadline, Clock::now() + 100ms);
        if (!InterruptibleWaitUntil(next_poll, interrupted)) {
            break;
        }
    }
    return {SceneExit::Interrupted};
}

} // namespace psh

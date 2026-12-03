#pragma once

#ifndef PSH_COMMON_INTERRUPTIBLE_WAIT_H_
#define PSH_COMMON_INTERRUPTIBLE_WAIT_H_

#include "common/time_utils.h"

#include <algorithm>
#include <atomic>
#include <thread>

namespace psh {

// 中断条件成立时提前返回 false。
template <typename ShouldInterrupt>
bool InterruptibleWaitUntil(SteadyClock::time_point deadline,
                            const ShouldInterrupt& should_interrupt) {
    using namespace std::chrono_literals;
    while (!should_interrupt()) {
        const auto now = SteadyClock::now();
        if (now >= deadline) {
            return true;
        }
        std::this_thread::sleep_until(std::min(deadline, now + 25ms));
    }
    return false;
}

// 时长小于或等于零时只检查运行标志。
inline bool InterruptibleWait(const std::atomic_bool& running,
                              Milliseconds timeout = {}) {
    return InterruptibleWaitUntil(
        SteadyClock::now() + timeout,
        [&] { return !running.load(std::memory_order_acquire); });
}

} // namespace psh

#endif // !PSH_COMMON_INTERRUPTIBLE_WAIT_H_

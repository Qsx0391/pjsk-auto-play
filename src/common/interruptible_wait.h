#pragma once

#ifndef PSH_COMMON_INTERRUPTIBLE_WAIT_H_
#define PSH_COMMON_INTERRUPTIBLE_WAIT_H_

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

namespace psh {

// 中断条件成立时提前返回 false。
template <typename ShouldInterrupt>
bool InterruptibleWaitUntil(std::chrono::steady_clock::time_point deadline,
                            const ShouldInterrupt& should_interrupt) {
    using namespace std::chrono;
    using namespace std::chrono_literals;
    while (!should_interrupt()) {
        const auto now = steady_clock::now();
        if (now >= deadline) {
            return true;
        }
        std::this_thread::sleep_until(std::min(deadline, now + 25ms));
    }
    return false;
}

// timeout_ms <= 0 时只检查运行标志。
inline bool InterruptibleWait(const std::atomic_bool& running, int64_t timeout_ms = 0) {
    return InterruptibleWaitUntil(
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms),
        [&] { return !running.load(std::memory_order_acquire); });
}

} // namespace psh

#endif // !PSH_COMMON_INTERRUPTIBLE_WAIT_H_

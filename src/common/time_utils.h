#pragma once

#ifndef PSH_COMMON_TIME_UTILS_H_
#define PSH_COMMON_TIME_UTILS_H_

#include <chrono>

namespace psh {

using Milliseconds = std::chrono::milliseconds;
using SteadyClock = std::chrono::steady_clock;
// Preserve the millisecond resolution used by gameplay timestamps.
using TimePoint = std::chrono::time_point<SteadyClock, Milliseconds>;

inline TimePoint Now() {
    return std::chrono::time_point_cast<Milliseconds>(SteadyClock::now());
}

} // namespace psh

#endif // !PSH_COMMON_TIME_UTILS_H_
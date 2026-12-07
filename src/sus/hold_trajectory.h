#pragma once

#include "sus/score_touch.h"

namespace psh {

struct HoldPathPoint {
    NoteTouch note;
    MikuMikuWorld::EaseType ease;
};

using HoldPath = std::vector<HoldPathPoint>;

inline constexpr Milliseconds kHoldSampleInterval{10};
inline constexpr float kPreferredHoldSpacing = 3.0f;

float HoldLaneAt(const HoldPath& path, Milliseconds offset);
HoldTouch SampleAuthoredHold(const HoldPath& path);
void BuildOrdinaryHolds(const std::vector<HoldPath>& paths, std::vector<HoldTouch>& holds);

} // namespace psh

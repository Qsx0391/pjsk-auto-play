#pragma once

#include <optional>

#include "sus/score_touch.h"

namespace psh {

// Intermediate chart geometry used only while constructing contacts.
struct NoteTouch {
    Milliseconds offset{};
    int tick{};
    float lane;
    bool friction;
    MikuMikuWorld::FlickType flick;
    float half_width{};
    bool end_without_judgment{};
    bool start_without_judgment{};
    std::optional<int> judgment_id{};
    std::optional<int> press_judgment_id{};
    bool critical{};
};

struct HoldStepTouch {
    Milliseconds offset{};
    float lane;
};

struct HoldTouch {
    NoteTouch start;
    NoteTouch end;
    std::vector<HoldStepTouch> steps;
    bool fixed_contact{};
    bool release_only{};
    std::vector<int> release_judgments{};
};

struct HoldPathPoint {
    NoteTouch note;
    MikuMikuWorld::EaseType ease;
    std::optional<float> judgment_lane{};
    bool is_control_point{true};
    bool is_judgment{};
};

using HoldPath = std::vector<HoldPathPoint>;

inline constexpr float kFixedContactWidth = 3.0f;

struct HoldCrossSection {
    float lane;
    float half_width;
};

HoldCrossSection HoldCrossSectionAt(const HoldPath& path, Milliseconds offset);
inline float HoldLaneAt(const HoldPath& path, Milliseconds offset) {
    return HoldCrossSectionAt(path, offset).lane;
}
void BuildHoldTrajectories(const std::vector<HoldPath>& paths, std::vector<HoldTouch>& holds,
                           std::vector<NoteTouch>& notes);

} // namespace psh

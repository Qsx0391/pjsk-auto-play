#pragma once

#include <cstddef>
#include <optional>
#include <vector>

#include <MikuMikuWorld/NoteTypes.h>
#include <MikuMikuWorld/Score.h>

#include "common/time_utils.h"

namespace MikuMikuWorld {
struct SUS;
}

namespace psh {

enum class PlannedAction { Down, Move, Up };

struct PlannedTouchEvent {
    Milliseconds offset;
    float lane;
    float slide_height;
    PlannedAction action;
};

struct TouchContact {
    std::size_t id;
    std::vector<PlannedTouchEvent> events;
};

enum class JudgmentAction { Press, Release, Sustain, Slide };

// Inclusive Move indices for one gesture within a friction chain.
struct SlideSegment {
    std::size_t first;
    std::size_t last;
};

struct JudgmentAssignment {
    int note_id;
    int tick;
    JudgmentAction action;
    std::size_t contact_id;
    std::optional<SlideSegment> segment{};
};

struct JudgmentRequirement {
    int note_id;
    int tick;
    Milliseconds offset;
    float lane;
    float half_width;
    JudgmentAction action;
    Milliseconds tolerance{};
    MikuMikuWorld::FlickType flick{};
    bool friction{};
};

struct ScoreTouch {
    std::vector<TouchContact> contacts;
    std::vector<JudgmentAssignment> assignments;
    std::vector<JudgmentRequirement> requirements;
};

MikuMikuWorld::Score ConvertSusToScore(const MikuMikuWorld::SUS& sus);
ScoreTouch ScoreToTouch(const MikuMikuWorld::Score& score);
Milliseconds SusTickOffset(const MikuMikuWorld::Score& score, int tick);
std::chrono::duration<double, std::milli> EstimateSusHitDelay(
    const MikuMikuWorld::Score& score, int note_tick, Milliseconds nominal_delay);

} // namespace psh

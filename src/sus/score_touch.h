#pragma once

#include <vector>

#include <MikuMikuWorld/NoteTypes.h>
#include <MikuMikuWorld/Score.h>

#include "common/time_utils.h"

namespace psh {

struct NoteTouch {
    Milliseconds offset{};
    float lane;
    bool friction;
    MikuMikuWorld::FlickType flick;
};

struct HoldStepTouch {
    Milliseconds offset{};
    float lane;
};

struct HoldTouch {
    NoteTouch start;
    NoteTouch end;
    std::vector<HoldStepTouch> steps;
};

struct ScoreTouch {
    std::vector<NoteTouch> notes;
    std::vector<HoldTouch> holds;
};

ScoreTouch ScoreToTouch(const MikuMikuWorld::Score& score);

} // namespace psh
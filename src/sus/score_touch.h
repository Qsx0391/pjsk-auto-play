#pragma once

#include <vector>

#include <MikuMikuWorld/NoteTypes.h>
#include <MikuMikuWorld/Score.h>

#include "common/time_utils.h"

namespace MikuMikuWorld {
struct SUS;
}

namespace psh {

struct NoteTouch {
    Milliseconds offset{};
    int tick{};
    float lane;
    bool friction;
    MikuMikuWorld::FlickType flick;
    float half_width{};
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

MikuMikuWorld::Score ConvertSusToScore(const MikuMikuWorld::SUS& sus);
ScoreTouch ScoreToTouch(const MikuMikuWorld::Score& score,
                        std::vector<HoldTouch>* authored_holds = nullptr);
std::chrono::duration<double, std::milli> EstimateSusHitDelay(
    const MikuMikuWorld::Score& score, int note_tick, Milliseconds nominal_delay);

} // namespace psh

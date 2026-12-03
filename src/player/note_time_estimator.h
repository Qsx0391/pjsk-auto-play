#pragma once

#ifndef PSH_PLAYER_NOTE_TIME_ESTIMATOR_H_
#define PSH_PLAYER_NOTE_TIME_ESTIMATOR_H_

#include "common/time_utils.h"

namespace psh {

enum class SpeedFactor {
    kSpeed10x = 10,
    kSpeed11x = 11,
    kSpeed12x = 12,
};

class NoteTimeEstimator {
public:
    explicit NoteTimeEstimator(SpeedFactor speed_factor);
    Milliseconds EstimateHitTime(int track_row, int hit_line_row) const;

private:
    const int* delays_;
};

} // namespace psh

#endif // !PSH_PLAYER_NOTE_TIME_ESTIMATOR_H_

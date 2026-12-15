#pragma once

#ifndef PSH_PLAYER_NOTE_TIME_ESTIMATOR_H_
#define PSH_PLAYER_NOTE_TIME_ESTIMATOR_H_

#include "common/time_utils.h"

namespace psh {

inline constexpr double kMinNoteSpeed = 1.0;
inline constexpr double kMaxNoteSpeed = 12.0;

class NoteTimeEstimator {
public:
    explicit NoteTimeEstimator(double speed);
    Milliseconds EstimateHitTime(int track_row, int hit_line_row, double vanishing_row) const;

private:
    double duration_ms_;
    double time_scale_;
};

} // namespace psh

#endif // !PSH_PLAYER_NOTE_TIME_ESTIMATOR_H_

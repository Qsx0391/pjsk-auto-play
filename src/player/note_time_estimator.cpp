#include "player/note_time_estimator.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace psh {

NoteTimeEstimator::NoteTimeEstimator(double speed) {
    if (!std::isfinite(speed) || speed < kMinNoteSpeed || speed > kMaxNoteSpeed) {
        throw std::invalid_argument("Invalid note speed");
    }
    const double ratio = (kMaxNoteSpeed - speed) / (kMaxNoteSpeed - kMinNoteSpeed);
    duration_ms_ = 350.0 + 3650.0 * std::pow(ratio, 1.31);
    time_scale_ = duration_ms_ / (45.0 * std::log(1.06));
}

Milliseconds NoteTimeEstimator::EstimateHitTime(
    int track_row, int hit_line_row, double vanishing_row) const {
    // Invert the exponential approach using distances from the track's vanishing point.
    const int row = std::clamp(track_row, 0, hit_line_row);
    const double ratio = (hit_line_row - vanishing_row) / (row - vanishing_row);
    return Milliseconds{std::lround(std::min(duration_ms_, time_scale_ * std::log(ratio)))};
}

} // namespace psh

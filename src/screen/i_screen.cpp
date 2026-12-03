#include "screen/i_screen.h"

#include <spdlog/spdlog.h>

namespace psh {

Frame IScreen::GetFrame() {
    std::lock_guard<std::mutex> lock(frame_mutex_);
    frame_ = Frame{Capture(), Now()};
    return frame_;
}

Frame IScreen::GetFrame(Milliseconds max_interval) {
    std::lock_guard<std::mutex> lock(frame_mutex_);
    if (frame_.img.empty() || Now() - frame_.capture_time >= max_interval) {
        frame_ = Frame{Capture(), Now()};
    }
    return frame_;
}

} // namespace psh
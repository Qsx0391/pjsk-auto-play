#pragma once

#ifndef PSH_SCREEN_I_SCREEN_H_
#define PSH_SCREEN_I_SCREEN_H_

#include "common/time_utils.h"

#include <atomic>
#include <mutex>

#include <opencv2/opencv.hpp>

namespace psh {

struct Frame {
    cv::Mat img;
    TimePoint capture_time{};

    Frame() = default;
    Frame(cv::Mat image, TimePoint time)
        : img(std::move(image)), capture_time(time) {}
    Frame(const Frame&) = default;
    Frame(Frame&&) = default;
    Frame& operator=(const Frame&) = default;
    Frame& operator=(Frame&&) = default;

    ~Frame() = default;
};

class IScreen {
public:
    virtual ~IScreen() = default;

    Frame GetFrame();
    Frame GetFrame(Milliseconds max_interval);

    virtual cv::Mat Capture() = 0;
    virtual int GetDisplayWidth() = 0;
    virtual int GetDisplayHeight() = 0;

private:
    Frame frame_;

    mutable std::mutex frame_mutex_;
};

} // namespace psh

#endif // !PSH_SCREEN_I_SCREEN_H_
#pragma once

#ifndef PSH_COMMON_HORIZONTAL_SEGMENT_H_
#define PSH_COMMON_HORIZONTAL_SEGMENT_H_

#include <opencv2/opencv.hpp>

namespace psh {

struct HorizontalSegment {
    HorizontalSegment() = default;
    HorizontalSegment(const cv::Point &pos, int length) : pos(pos), length(length){};
    HorizontalSegment(const HorizontalSegment &) = default;

    HorizontalSegment &operator=(const HorizontalSegment &) = default;
    bool operator==(const HorizontalSegment &other) const;
    bool operator!=(const HorizontalSegment &other) const;

    std::vector<HorizontalSegment> Split(int n) const;
    cv::Point Left() const { return pos; };
    cv::Point Right() const { return pos + cv::Point{length, 0}; }
    cv::Point PosOf(double t) const;
    cv::Point PosOf(const HorizontalSegment &other, cv::Point p) const;

    cv::Point pos;
    int length = 0;
};

} // namespace psh

#endif // !PSH_COMMON_HORIZONTAL_SEGMENT_H_

#include "common/horizontal_segment.h"

namespace psh {

bool HorizontalSegment::operator==(const HorizontalSegment &other) const {
    return pos == other.pos && length == other.length;
}

bool HorizontalSegment::operator!=(const HorizontalSegment &other) const { return !(*this == other); }

std::vector<HorizontalSegment> HorizontalSegment::Split(int n) const {
    std::vector<HorizontalSegment> lines(n);
    int len = length / n;
    for (int i = 0; i < n; ++i) {
        lines[i].length = len;
        lines[i].pos.x = pos.x + length * i / n;
        lines[i].pos.y = pos.y;
    }
    return lines;
}

cv::Point HorizontalSegment::PosOf(double t) const {
    return pos + cv::Point{static_cast<int>(length * t), 0};
}

cv::Point HorizontalSegment::PosOf(const HorizontalSegment &other, cv::Point p) const {
    return pos + cv::Point{(length * (p.x - other.pos.x) / other.length), 0};
}

} // namespace psh
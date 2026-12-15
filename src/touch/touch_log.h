#pragma once

#include <QString>

#include "common/horizontal_segment.h"
#include "touch/i_touch.h"

namespace MikuMikuWorld {
struct Score;
}

namespace psh {

struct TouchLogEvent {
    int time_ms;
    TouchAction action;
    int slot;
    cv::Point pos;
};

struct TouchLog {
    QString song;
    QString chart_id;
    HorizontalSegment hit_line;
    int end_ms = 0;
    std::vector<TouchLogEvent> events;
};

QString TouchLogDirectory();
QString TouchLogChartId(const MikuMikuWorld::Score& score);
QString LoadTouchLog(const QString& path, TouchLog& log);

class TouchLogRecorder {
public:
    ~TouchLogRecorder();
    void Start(TouchExecutor& executor, TimePoint origin, HorizontalSegment hit_line,
               QString song = {}, QString chart_id = {});

private:
    TimePoint origin_{};
    TouchLog log_;
    bool started_ = false;
    bool truncated_ = false;
};

} // namespace psh

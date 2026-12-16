#pragma once

#ifndef PSH_PLAYER_NOTE_FINDER_H_
#define PSH_PLAYER_NOTE_FINDER_H_

#include "common/time_utils.h"

#include <vector>
#include <qstring.h>

#include <opencv2/opencv.hpp>

#include "screen/i_screen.h"
#include "common/horizontal_segment.h"
#include "player/auto_play_constant.h"
#include "player/note_time_estimator.h"

namespace psh {

class Scene;

struct Note {
    bool is_slide;
    bool is_friction = false;
    HoldType hold;
    NoteColor color;
    cv::Rect box;
    cv::Point hit_pos;
    TimePoint hit_time{};
    int hit_width;

    bool IsHold() const { return hold != HoldType::None; }
    bool IsHoldBegin() const { return hold == HoldType::HoldBegin; }
    bool IsHoldEnd() const { return hold == HoldType::HoldEnd; }
};

class NoteFinder {
public:
    static constexpr int kMinNoteWidth = 45;

    NoteFinder(NoteTimeEstimator& estimator, const Scene& scene);
    NoteFinder(const NoteFinder&) = default;
    NoteFinder(NoteFinder&&) = default;

    std::vector<std::pair<NoteColor, std::vector<Note>>> FindAllNotes(
        const Frame& frame);
    HorizontalSegment GetHitLine() const { return hit_line_; }
    int GetNoteEntryY() const { return note_entry_y_; }
    Milliseconds EstimateHitTimeFromTrackRow(int row) const;
    cv::Mat GetTrackImg(const cv::Mat& img) const;

private:
    void FindFrictionNotes(const Frame& frame,
                           std::vector<std::pair<NoteColor, std::vector<Note>>>& found) const;
    HoldType FindHoldType(const Frame& frame, const Note& note) const;
    HorizontalSegment TrackLineOf(int line_y) const;

    NoteTimeEstimator& estimator_;

    std::vector<std::vector<cv::Point>> note_contours_;
    HorizontalSegment track_top_;
    HorizontalSegment track_bottom_;
    double vanishing_row_;
    int note_entry_y_ = 0;
    cv::Rect track_area_;
    cv::Rect check_area_;
    cv::Mat track_mask_;
    cv::Mat check_mask_;
    HorizontalSegment hit_line_;
};

} // namespace psh

#endif // !PSH_PLAYER_NOTE_FINDER_H_

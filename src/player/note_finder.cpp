#include "player/note_finder.h"

#include <algorithm>
#include <array>
#include <stdexcept>

#include "common/cv_utils.h"
#include "scene/scenes.h"

namespace {

constexpr int kTapColorDelta = 6;
constexpr int kHoldColorDelta = 20;

const std::array<cv::Vec3b, static_cast<int>(psh::NoteColor::Count)> kNoteColors = {
	cv::Vec3b{255, 243, 243}, // Blue
	cv::Vec3b{251, 255, 243}, // Green
	cv::Vec3b{247, 239, 255}, // Red
	cv::Vec3b{203, 251, 255}  // Yellow
};

const std::array<cv::Vec3b, static_cast<int>(psh::HoldColor::Count)> kHoldColors = {
	cv::Vec3b{180, 189, 112}, // Green
	cv::Vec3b{176, 190, 178}  // Yellow
};

cv::Point CenterOf(const cv::Rect &rect) { return (rect.tl() + rect.br()) / 2; }

} // namespace

namespace psh {

NoteFinder::NoteFinder(NoteTimeEstimator& estimator, const Scene& scene)
    : estimator_(estimator) {
    const auto track = scene.GetArea(SceneItem::Track);
    const auto hit = scene.GetRect(SceneItem::HitLine);
    const int check_top = scene.GetPoint(SceneItem::NoteCheckTop).y;
    const int check_bottom = scene.GetPoint(SceneItem::NoteCheckBottom).y;
    note_entry_y_ = scene.GetPoint(SceneItem::NoteEntry).y;
    hit_line_ = {{hit.x, hit.y + hit.height / 2}, hit.width};
    const auto& corners = track.src_pts;
    if (corners.size() != 4 || corners[0].y != corners[1].y ||
        corners[2].y != corners[3].y || corners[0].x >= corners[1].x ||
        corners[3].x >= corners[2].x || hit.empty() ||
        !(0 <= corners[0].y && corners[0].y <= check_top &&
          check_top < note_entry_y_ && note_entry_y_ <= check_bottom &&
          check_bottom < hit_line_.pos.y && hit_line_.pos.y <= corners[3].y)) {
        throw std::runtime_error("Invalid track geometry in scene '" + scene.name.toStdString() + "'");
    }
    track_top_ = {cv::Point(corners[0]), static_cast<int>(corners[1].x - corners[0].x)};
    track_bottom_ = {cv::Point(corners[3]), static_cast<int>(corners[2].x - corners[3].x)};
    if (std::min(track_top_.pos.x, track_bottom_.pos.x) < 0 || hit.x < 0 ||
        std::max({track_top_.Right().x, track_bottom_.Right().x, hit.br().x}) > scene.full_img.cols ||
        track_bottom_.pos.y > scene.full_img.rows || hit.br().y > scene.full_img.rows) {
        throw std::runtime_error("Track exceeds screenshot bounds in scene '" +
                                 scene.name.toStdString() + "'");
    }

    const int width_delta = track_bottom_.length - track_top_.length;
    if (width_delta <= 0 || track_top_.length <= 0) {
        throw std::runtime_error("Invalid track perspective in scene '" +
                                 scene.name.toStdString() + "'");
    }
    // All timing coordinates are relative to the top of the track.
    const double height = track_bottom_.pos.y - track_top_.pos.y;
    vanishing_row_ = -height * track_top_.length / width_delta;

    auto build_mask = [](const HorizontalSegment& upper, const HorizontalSegment& lower, cv::Rect& area, cv::Mat& mask) {
        const int left = std::min(upper.Left().x, lower.Left().x);
        const int right = std::max(upper.Right().x, lower.Right().x);
        area = cv::Rect(left, upper.pos.y, right - left, lower.pos.y - upper.pos.y);
        mask = cv::Mat::zeros(area.height, area.width, CV_8UC1);
        std::vector<std::vector<cv::Point>> mask_pts = {
            {upper.Left() - area.tl(), upper.Right() - area.tl(),
             lower.Right() - area.tl(), lower.Left() - area.tl()}};
        cv::fillPoly(mask, mask_pts, cv::Scalar(255));
    };

    build_mask(track_top_, track_bottom_, track_area_, track_mask_);
    build_mask(TrackLineOf(check_top), TrackLineOf(check_bottom), check_area_, check_mask_);
}

std::vector<std::pair<NoteColor, std::vector<Note>>> NoteFinder::FindAllNotes(
    const Frame &frame) {
    cv::Mat check_img;
    frame.img(check_area_).copyTo(check_img, check_mask_);
    std::vector<std::pair<NoteColor, std::vector<Note>>> ret;

    for (int i = 0; i < kNoteColors.size(); ++i) {
        NoteColor color_enum = static_cast<NoteColor>(i);
        const cv::Scalar &color = kNoteColors[i];

        std::vector<Note> notes;
        cv::Mat mask = CreateMask(check_img, color, kTapColorDelta);
        // A compressed frame can split a note's horizontal highlight.
        static const cv::Mat horizontal_kernel =
            cv::getStructuringElement(cv::MORPH_RECT, {5, 1});
        cv::morphologyEx(mask, mask, cv::MORPH_CLOSE, horizontal_kernel);
        cv::findContours(mask, note_contours_, cv::RETR_EXTERNAL,
                         cv::CHAIN_APPROX_SIMPLE);
        for (const auto &contour : note_contours_) {
            cv::Rect box = cv::boundingRect(contour) + check_area_.tl();
            if (box.y == check_area_.y || box.br().y == check_area_.br().y) {
                continue;
            }
            cv::Point pos = CenterOf(box);
            const auto line = TrackLineOf(pos.y);
            const int projected_width = box.width * hit_line_.length / line.length;
            if (projected_width < kMinNoteWidth || box.height < 2) {
                continue;
            }
            if (box.width < 2 * box.height &&
                (color_enum != NoteColor::Yellow || box.width < box.height ||
                 cv::contourArea(contour) < 0.55 * box.area())) {
                continue;
            }
            // clang-format off
            Note note;
            note.color       = color_enum;
            note.box         = box;
            note.hit_pos     = hit_line_.PosOf(line, pos);
            note.hit_time    = EstimateHitTimeFromTrackRow(pos.y - track_area_.y) + frame.capture_time;
            note.hit_width   = projected_width;
            note.hold        = FindHoldType(frame, color_enum, box);
            note.is_slide    = color_enum == NoteColor::Red || color_enum == NoteColor::Yellow;
            // clang-format on
            notes.push_back(note);
        }
        ret.emplace_back(color_enum, std::move(notes));
    }

    return ret;
}

cv::Mat NoteFinder::GetTrackImg(const cv::Mat &img) const { 
	cv::Mat track_img;
	img(track_area_).copyTo(track_img, track_mask_);
	return track_img;
}

HoldType NoteFinder::FindHoldType(const Frame &frame, NoteColor color,
                                  cv::Rect rect) {
    if (color == NoteColor::Blue) {
        return HoldType::None;
    }

    HoldColor hold_color =
        color == NoteColor::Yellow ? HoldColor::Yellow : HoldColor::Green;
    const cv::Vec3b &target = kHoldColors[static_cast<int>(hold_color)];

    const auto center = CenterOf(rect);
    const cv::Point offset{0, kHoldCheckDY + rect.height / 2};
    const auto lower = center + offset;
    if (lower.y < frame.img.rows &&
        ColorSimilar(frame.img.at<cv::Vec3b>(lower), target, kHoldColorDelta)) {
        return HoldType::HoldEnd;
    }

    const auto upper = center - offset;
    if (upper.y >= 0 &&
        ColorSimilar(frame.img.at<cv::Vec3b>(upper), target, kHoldColorDelta)) {
        return HoldType::HoldBegin;
    }

    return HoldType::None;
}

HorizontalSegment NoteFinder::TrackLineOf(int line_y) const {
    const int height = track_bottom_.pos.y - track_top_.pos.y;
    const int from_bottom = track_bottom_.pos.y - line_y;
    const int width = track_bottom_.length -
        (track_bottom_.length - track_top_.length) * from_bottom / height;
    const int top_center = track_top_.pos.x + (track_top_.length + 1) / 2;
    const int bottom_center = track_bottom_.pos.x + (track_bottom_.length + 1) / 2;
    const int center = bottom_center + (top_center - bottom_center) * from_bottom / height;
    return {{center - (width + 1) / 2, line_y}, width};
}

Milliseconds NoteFinder::EstimateHitTimeFromTrackRow(int row) const {
    return estimator_.EstimateHitTime(row, hit_line_.pos.y - track_area_.y, vanishing_row_);
}

} // namespace psh

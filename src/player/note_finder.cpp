#include "player/note_finder.h"

#include <algorithm>
#include <array>
#include <optional>
#include <stdexcept>
#include <tuple>

#include "common/cv_utils.h"
#include "scene/scenes.h"

namespace {

constexpr int kNoteColorDelta = 6;
constexpr int kFrictionColorDelta = 16;

// Bar colors in BGR, shaded between a top and a bottom color.
struct Fill {
    cv::Vec3b low;
    cv::Vec3b high;

    explicit Fill(const cv::Vec3b& flat) : low(flat), high(flat) {}
    Fill(const cv::Vec3b& top, const cv::Vec3b& bottom) {
        for (int i = 0; i < 3; ++i) std::tie(low[i], high[i]) = std::minmax(top[i], bottom[i]);
    }
};

using FillTable = std::array<std::vector<Fill>, static_cast<int>(psh::NoteColor::Count)>;

// The game has two note skins. Where they differ, the pill skin comes first.
const FillTable kNoteFills = {{
    {Fill{{255, 243, 243}}, Fill{{255, 230, 236}, {255, 243, 224}}}, // Blue
    {Fill{{251, 255, 243}}, Fill{{247, 253, 218}, {234, 253, 218}}}, // Green
    {Fill{{247, 239, 255}}},                                         // Red
    {Fill{{203, 251, 255}}},                                         // Yellow
}};

const FillTable kFrictionFills = {{
    {},                                                              // Blue
    {Fill{{188, 252, 5}}, Fill{{180, 240, 98}, {160, 240, 113}}},    // Green
    {Fill{{213, 175, 253}}, Fill{{192, 162, 255}, {214, 154, 255}}}, // Red
    {Fill{{63, 194, 254}}, Fill{{129, 211, 254}, {137, 229, 254}}},  // Yellow
}};

bool Matches(const FillTable& table, psh::NoteColor note, const cv::Vec3b& color, int delta) {
    const auto& fills = table[static_cast<int>(note)];
    return std::any_of(fills.begin(), fills.end(), [&](const Fill& fill) {
        for (int i = 0; i < 3; ++i) {
            if (color[i] < fill.low[i] - delta || color[i] > fill.high[i] + delta) return false;
        }
        return true;
    });
}

cv::Mat CreateMask(const cv::Mat& img, const std::vector<Fill>& fills, int delta) {
    const auto margin = cv::Scalar::all(delta);
    cv::Mat mask = cv::Mat::zeros(img.size(), CV_8U), part;
    for (const auto& fill : fills) {
        cv::inRange(img, cv::Scalar(fill.low) - margin, cv::Scalar(fill.high) + margin, part);
        mask |= part;
    }
    return mask;
}

cv::Point CenterOf(const cv::Rect &rect) { return (rect.tl() + rect.br()) / 2; }

using psh::ColorSimilar;
using psh::NoteColor;

std::optional<NoteColor> FrictionColor(const cv::Vec3b* row, int x, int radius) {
    const auto left = row[x - radius];
    const auto right = row[x + radius];
    if (!ColorSimilar(left, right, 38)) return std::nullopt;
    // A simultaneous tap can cover the colored bar, leaving only the diamond.
    NoteColor color;
    bool overlay = false;
    if (Matches(kFrictionFills, NoteColor::Green, left, kFrictionColorDelta)) {
        color = NoteColor::Green;
    } else if (Matches(kFrictionFills, NoteColor::Yellow, left, kFrictionColorDelta)) {
        color = NoteColor::Yellow;
    } else if (Matches(kFrictionFills, NoteColor::Red, left, kFrictionColorDelta)) {
        color = NoteColor::Red;
    } else if (Matches(kNoteFills, NoteColor::Blue, left, kNoteColorDelta)) {
        color = NoteColor::Red;
        overlay = true;
    } else if (Matches(kNoteFills, NoteColor::Yellow, left, kNoteColorDelta)) {
        color = NoteColor::Yellow;
        overlay = true;
    } else {
        return std::nullopt;
    }
    // Look for both facets, excluding flat bars and arrow highlights.
    int bright = 0;
    int tinted = 0;
    for (int dx = -radius / 2; dx <= radius / 2; ++dx) {
        const auto pixel = row[x + dx];
        if (pixel[0] >= 227 && pixel[1] >= 231 && pixel[2] >= 226) ++bright;
        if (color == NoteColor::Red && ColorSimilar(pixel, {241, 207, 255}, 16)) ++tinted;
        if (color == NoteColor::Yellow && ColorSimilar(pixel, {148, 233, 255}, 23)) ++tinted;
    }
    const int min_facet = std::max(2, radius / 5);
    if (bright < min_facet || (color != NoteColor::Green && tinted < min_facet)) {
        return std::nullopt;
    }
    if (overlay && color == NoteColor::Red && bright > radius * 0.75) return std::nullopt;
    if (color == NoteColor::Red && !overlay &&
        (!Matches(kFrictionFills, color, row[x - radius * 3 / 2], kFrictionColorDelta) ||
         !Matches(kFrictionFills, color, row[x + radius * 3 / 2], kFrictionColorDelta)))
        return std::nullopt;
    if (color == NoteColor::Yellow && !overlay &&
        !ColorSimilar(row[x + radius * 3 / 2], left, 30)) return std::nullopt;
    return color;
}

// A pink diamond has a dark magenta upper rim, even over a white tap.
bool HasPinkRim(const cv::Mat& image, int x, int y, double pitch) {
    const int half_width = cvRound(0.27 * pitch);
    const int top = std::max(0, y - cvRound(0.34 * pitch));
    int rim = 0;
    for (int row = top; row < y; ++row) {
        const auto* pixels = image.ptr<cv::Vec3b>(row);
        for (int col = x - half_width; col < x + half_width; ++col) {
            const auto& pixel = pixels[col];
            const int b = pixel[0], g = pixel[1], r = pixel[2];
            if (r > 122 && g < 135 && r - g > 52 && b - g > 24) ++rim;
        }
    }
    return rim > 0.12 * (y - top) * 2 * half_width;
}

void BridgeGoldDiamonds(const cv::Mat& image, cv::Mat& mask) {
    const int max_gap = image.cols / 12;
    for (int y = 0; y < mask.rows; ++y) {
        auto* highlight = mask.ptr<uchar>(y);
        const auto* pixels = image.ptr<cv::Vec3b>(y);
        int left = -1;
        for (int x = 0; x < mask.cols; ++x) {
            if (highlight[x]) {
                // Require a solid highlight on either side of the diamond.
                // Thin gold arrow outlines and sparkles can also have bright gaps.
                if (left >= 3 && x > left + 1 && x + 3 < mask.cols &&
                    highlight[left - 3] && highlight[x + 3]) {
                    std::fill(highlight + left + 1, highlight + x, 255);
                }
                left = x;
            } else if (left >= 0) {
                const auto& p = pixels[x];
                if (x - left > max_gap || p[0] < 75 || p[1] < 155 || p[2] < 175) left = -1;
            }
        }
    }
}

// Arrow opacity and height animate. Reject flat bars and solid hold paths
// by measuring the gold chevron's bounds and fill ratio in lane units.
bool HasGoldArrow(const cv::Mat& image, int x, int y, double pitch) {
    const int half_width = cvRound(2.5 * pitch);
    const int top = cvRound(y - 3.9 * pitch);
    const cv::Rect search = cv::Rect(x - half_width, top, 2 * half_width,
                                     cvRound(y - 0.37 * pitch) - top) &
                            cv::Rect({}, image.size());
    if (search.empty()) return false;
    cv::Mat mask(search.size(), CV_8U);
    for (int row = 0; row < search.height; ++row) {
        const auto* pixels = image.ptr<cv::Vec3b>(row + search.y) + search.x;
        auto* out = mask.ptr<uchar>(row);
        for (int col = 0; col < search.width; ++col) {
            const auto& pixel = pixels[col];
            const int b = pixel[0], g = pixel[1], r = pixel[2];
            out[col] = g - b > 26 && r - g > 14 && r - g < 98 &&
                       r > 128 && g > 85 && b < 140;
        }
    }
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    for (const auto& contour : contours) {
        const auto box = cv::boundingRect(contour);
        // Wide diagonal flicks can shift the arrow center by a full lane.
        const double offset = std::abs(search.x + box.x + 0.5 * box.width - x);
        if (box.width < pitch || box.width > 3.4 * pitch || box.height < 0.72 * pitch ||
            y - (search.y + box.br().y) > 3.0 * pitch ||
            offset > std::min(1.05 * pitch, 0.48 * box.width)) continue;
        const double fill = cv::contourArea(contour) / box.area();
        if (fill > 0.15 && fill < 0.6) return true;
    }
    return false;
}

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

    for (int i = 0; i < kNoteFills.size(); ++i) {
        NoteColor color_enum = static_cast<NoteColor>(i);

        std::vector<Note> notes;
        cv::Mat mask = CreateMask(check_img, kNoteFills[i], kNoteColorDelta);
        // A compressed frame can split a note's horizontal highlight. Bars side by side
        // near the top are only 4 px apart, so bridge smaller gaps.
        static const cv::Mat horizontal_kernel =
            cv::getStructuringElement(cv::MORPH_RECT, {3, 1});
        cv::morphologyEx(mask, mask, cv::MORPH_CLOSE, horizontal_kernel);
        if (color_enum == NoteColor::Yellow) {
            // A gold diamond over a tap splits its highlight. Bridge only gaps
            // filled with gold so the arrow search uses the full bar's center.
            BridgeGoldDiamonds(check_img, mask);
        }
        cv::findContours(mask, note_contours_, cv::RETR_EXTERNAL,
                         cv::CHAIN_APPROX_SIMPLE);
        for (const auto &contour : note_contours_) {
            cv::Rect box = cv::boundingRect(contour) + check_area_.tl();
            if (box.y == check_area_.y || box.br().y == check_area_.br().y) {
                continue;
            }
            cv::Point pos = CenterOf(box);
            const auto line = TrackLineOf(pos.y);
            const double pitch = line.length / 12.0;
            const int projected_width = box.width * hit_line_.length / line.length;
            // Simultaneous-note lines and hold path nodes are thinner than a bar.
            if (projected_width < kMinNoteWidth || box.height < 0.25 * pitch) {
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
            note.is_slide    = color_enum == NoteColor::Red ||
                (color_enum == NoteColor::Yellow &&
                 HasGoldArrow(frame.img, pos.x, pos.y, pitch));
            note.hold        = FindHoldType(frame, note);
            // clang-format on
            notes.push_back(note);
        }
        ret.emplace_back(color_enum, std::move(notes));
    }

    FindFrictionNotes(frame, ret);
    return ret;
}

void NoteFinder::FindFrictionNotes(
    const Frame& frame, std::vector<std::pair<NoteColor, std::vector<Note>>>& found) const {
    // SUS lane edges are integral, so diamond centers lie on half-lanes.
    // Sample the bar on both sides to keep adjacent and overlapping notes separate.
    constexpr int kLaneCount = 12;
    constexpr int kHalfLanes = 2 * kLaneCount;
    std::array<int, kHalfLanes - 1> last_row{};
    for (int y = check_area_.y; y < check_area_.br().y; ++y) {
        const auto line = TrackLineOf(y);
        const double pitch = line.length / double(kLaneCount);
        const int radius = cvRound(pitch * 0.5);
        if (radius < 4 || y < note_entry_y_ - radius * 2) continue;
        const auto* row = frame.img.ptr<cv::Vec3b>(y);
        for (int i = 0; i < kHalfLanes - 1; ++i) {
            const int x = line.pos.x + cvRound((i + 1) * pitch / 2);
            if (x < radius * 2 || x + radius * 2 >= frame.img.cols ||
                y - last_row[i] < radius) continue;
            const auto diamond = FrictionColor(row, x, radius);
            if (!diamond) continue;
            const auto color = *diamond;
            if (color == NoteColor::Red && !HasPinkRim(frame.img, x, y, pitch)) continue;

            const int center_y = y + cvRound(pitch * 0.1);
            if (center_y >= check_area_.br().y) continue;
            const double lane_fraction = (i + 1) / double(kHalfLanes);
            const auto center_line = TrackLineOf(center_y);
            const auto center = center_line.PosOf(lane_fraction);
            Note note{};
            note.color = color;
            note.is_friction = true;
            note.is_slide = color == NoteColor::Red ||
                            (color == NoteColor::Yellow && HasGoldArrow(frame.img, x, y, pitch));
            note.box = {center.x - radius, center_y - radius / 2, radius * 2, radius};
            note.hold = FindHoldType(frame, note);
            note.hit_width = hit_line_.length / kLaneCount;
            note.hit_pos = hit_line_.PosOf(lane_fraction);
            note.hit_time = frame.capture_time + EstimateHitTimeFromTrackRow(center_y - track_area_.y);
            found[static_cast<int>(color)].second.push_back(note);
            last_row[i] = y;
        }
    }
}


cv::Mat NoteFinder::GetTrackImg(const cv::Mat &img) const { 
	cv::Mat track_img;
	img(track_area_).copyTo(track_img, track_mask_);
	return track_img;
}

HoldType NoteFinder::FindHoldType(const Frame& frame, const Note& note) const {
    if (note.color == NoteColor::Blue) return HoldType::None;

    const auto center = CenterOf(note.box);
    const auto line = TrackLineOf(center.y);
    const double pitch = line.length / 12.0;
    const double fraction = double(center.x - line.pos.x) / line.length;

    // Follow the lane perspective outside the note's glow. Sample across the
    // lane so a sloping ribbon need not pass through the exact center.
    const auto coverage = [&](int direction, double offset = 0.0) {
        int hits = 0;
        for (double distance : {0.55, 0.70, 0.85}) {
            const int y = center.y + direction * cvRound((distance + offset) * pitch);
            if (y < track_top_.pos.y || y >= track_bottom_.pos.y ||
                y < 0 || y >= frame.img.rows) continue;
            const auto section = TrackLineOf(y);
            const auto* pixels = frame.img.ptr<cv::Vec3b>(y);
            for (int i = -4; i <= 4; ++i) {
                const int x = section.PosOf(fraction + i / 96.0).x;
                if (x < 0 || x >= frame.img.cols) continue;
                const auto& pixel = pixels[x];
                const int b = pixel[0], g = pixel[1], r = pixel[2];
                // Translucent paths retain their tint over different backgrounds.
                const bool green = g >= 165 && b >= 145 && g - r >= 24 && b - r >= 10;
                const bool gold = r >= 170 && g >= 165 && g < 246 && b >= 120 &&
                                  r - b >= 15 && g - b >= 12 && std::abs(r - g) < 40;
                // Critical flicks can end a green ribbon. A plain gold note
                // over a green ribbon, however, is often an independent tap.
                const bool overlap = g >= 240 && b >= 155 && g - r >= 25 && g - b >= 15;
                if ((green && (note.color != NoteColor::Yellow || note.is_slide)) ||
                    (gold && note.color == NoteColor::Yellow) ||
                    (note.is_friction && note.is_slide && overlap)) ++hits;
            }
        }
        return hits;
    };

    const int below = coverage(1);
    if (note.is_slide) {
        // A flick diamond may sit on an unrelated continuous ribbon. Check
        // both near and beyond the arrow, which can obscure either band.
        if (note.is_friction) {
            if (below < 12 || coverage(-1) >= 6 || coverage(-1, 1.0) >= 6)
                return HoldType::None;
            return HoldType::HoldEnd;
        }
        return below >= 8 ? HoldType::HoldEnd : HoldType::None;
    }
    const int above = coverage(-1);
    if (below >= 12 && below > above) return HoldType::HoldEnd;
    if (above >= 12 && above > below) return HoldType::HoldBegin;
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

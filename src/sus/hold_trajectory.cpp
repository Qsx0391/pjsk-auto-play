#include "sus/hold_trajectory.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iterator>
#include <utility>

#include "player/auto_play_constant.h"

namespace psh {
namespace {

using namespace std::chrono_literals;
namespace MMW = MikuMikuWorld;

constexpr auto kHoldSmoothingSigma = 20ms;
constexpr auto kFixedNodeGap = 25ms;
constexpr auto kFixedWindowPadding = 100ms;
constexpr auto kFixedEndpointSnapGap = 50ms;
constexpr auto kPlanningInterval = 5ms;
constexpr float kLaneCount = 12.0f;

struct FixedTouchWindow {
    Milliseconds begin;
    Milliseconds end;
};

std::pair<float, float> LaneBounds(float center, float half_width) {
    return {std::clamp(center - half_width, 0.0f, kLaneCount),
            std::clamp(center + half_width, 0.0f, kLaneCount)};
}

std::pair<float, float> JudgmentBounds(const HoldPathPoint& point) {
    return LaneBounds(point.judgment_lane.value_or(point.note.lane), point.note.half_width);
}

float lerp(float start, float end, float percentage) {
    return start + percentage * (end - start);
}

float easeIn(float start, float end, float ratio) {
    return lerp(start, end, ratio * ratio);
}

float easeOut(float start, float end, float ratio) {
    return lerp(start, end, 1 - (1 - ratio) * (1 - ratio));
}

std::function<float(float, float, float)> getEaseFunction(MMW::EaseType ease) {
    switch (ease) {
        case MMW::EaseType::EaseIn: return easeIn;
        case MMW::EaseType::EaseOut: return easeOut;
        default: break;
    }
    return lerp;
}

NoteTouch TouchAt(Milliseconds time, float lane) {
    return {time, -1, lane, false, MMW::FlickType::None};
}

// Keep interpolation on the original curve, but restrict the smoothing kernel
// to one moving interval. Synthetic handoff positions stay on the curve.
HoldTouch SmoothMovingPart(const HoldPath& path, Milliseconds begin, Milliseconds end) {
    HoldPathPoint start = path.front();
    HoldPathPoint finish = path.back();
    if (begin != start.note.offset) {
        start = {TouchAt(begin, HoldLaneAt(path, begin)), MMW::EaseType::Linear};
    }
    if (end != finish.note.offset) {
        finish = {TouchAt(end, HoldLaneAt(path, end)), MMW::EaseType::Linear};
    }
    HoldTouch hold{start.note, finish.note, {}};
    if (end <= begin) return hold;

    std::vector<const HoldPathPoint*> anchors{&start};
    for (const auto& point : path) {
        if ((point.note.friction || point.is_judgment) &&
            point.note.offset > begin && point.note.offset < end) {
            anchors.push_back(&point);
        }
    }
    anchors.push_back(&finish);
    std::vector<Milliseconds> sample_times;
    for (const auto* anchor : anchors) {
        sample_times.push_back(anchor->note.offset);
    }
    for (auto time = begin + kTouchSampleInterval; time < end; time += kTouchSampleInterval) {
        sample_times.push_back(time);
    }
    std::sort(sample_times.begin(), sample_times.end());
    sample_times.erase(std::unique(sample_times.begin(), sample_times.end()), sample_times.end());
    std::vector<HoldStepTouch> samples;
    samples.reserve(sample_times.size());
    for (const auto time : sample_times) {
        const auto lane = time == begin ? start.note.lane : HoldLaneAt(path, time);
        samples.push_back({time, lane});
    }

    hold.steps.reserve(samples.size() - 1);
    auto window_start = samples.begin();
    auto next_anchor = anchors.begin();
    for (auto sample = samples.begin(); sample != samples.end(); ++sample) {
        const auto time = sample->offset;
        constexpr auto radius = 3 * kHoldSmoothingSigma;
        while ((*next_anchor)->note.offset < time) {
            ++next_anchor;
        }
        while (window_start->offset < time - radius) {
            ++window_start;
        }

        float weighted_lane = 0.0f;
        float total_weight = 0.0f;
        for (auto point = window_start;
             point != samples.end() && point->offset <= time + radius;
             ++point) {
            const auto delta = point->offset - time;
            if (delta < -radius) {
                continue;
            }
            const float normalized = static_cast<float>(delta.count()) / kHoldSmoothingSigma.count();
            const float weight = std::exp(-0.5f * normalized * normalized);
            weighted_lane += point->lane * weight;
            total_weight += weight;
        }

        float lane = weighted_lane / total_weight;
        if ((*next_anchor)->note.offset == time) {
            const auto [lower, upper] = JudgmentBounds(**next_anchor);
            lane = std::clamp(lane, lower, upper);
        }
        if (time == begin) {
            hold.start.lane = lane;
        } else {
            hold.steps.push_back({time, lane});
        }
    }
    hold.end.lane = hold.steps.back().lane;
    return hold;
}

std::vector<FixedTouchWindow> BuildFixedWindows(const HoldPath& path,
                                               std::vector<HoldTouch>& contacts) {
    std::vector<FixedTouchWindow> fast_segments;
    std::vector<const HoldPathPoint*> nodes;
    for (const auto& point : path) {
        if (!point.is_control_point) {
            continue;
        }
        if (!nodes.empty() && point.note.offset == nodes.back()->note.offset) {
            // Match HoldLaneAt, which takes the last point at a shared timestamp.
            nodes.back() = &point;
        } else {
            nodes.push_back(&point);
        }
    }
    for (std::size_t i = 1; i < nodes.size(); ++i) {
        const auto previous = nodes[i - 1]->note.offset;
        const auto time = nodes[i]->note.offset;
        const auto [previous_left, previous_right] = JudgmentBounds(*nodes[i - 1]);
        const auto [left, right] = JudgmentBounds(*nodes[i]);
        if (time - previous <= kFixedNodeGap && (previous_right < left || right < previous_left)) {
            fast_segments.push_back({previous, time});
        }
    }
    if (fast_segments.empty()) {
        return {};
    }

    std::vector<Milliseconds> times;
    for (const auto& point : path) {
        times.push_back(point.note.offset);
    }
    for (const auto& segment : fast_segments) {
        for (auto time = segment.begin + kPlanningInterval; time < segment.end; time += kPlanningInterval) {
            times.push_back(time);
        }
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());

    constexpr float width = kFixedContactWidth;
    constexpr int tile_count = static_cast<int>(kLaneCount / width);
    const auto hold_begin = path.front().note.offset;
    const auto hold_end = path.back().note.offset;
    const auto first_contact = contacts.size();
    std::vector<FixedTouchWindow> windows;
    for (const auto& window : fast_segments) {
        std::array<FixedTouchWindow, tile_count> occupied;
        occupied.fill({window.end, window.begin});
        const auto extend = [&](int tile, Milliseconds down, Milliseconds up) {
            if (down < up) {
                occupied[tile].begin = std::min(occupied[tile].begin, down);
                occupied[tile].end = std::max(occupied[tile].end, up);
            }
        };
        for (auto time = std::lower_bound(times.begin(), times.end(), window.begin);
             *time < window.end; ++time) {
            const auto start = *time;
            const auto end = *std::next(time);
            const float from = HoldLaneAt(path, start);
            const float to = HoldLaneAt(path, end);
            if (from == to) {
                const auto tile = std::clamp(static_cast<int>(from / width), 0, tile_count - 1);
                extend(tile, start, end);
                continue;
            }
            for (int tile = 0; tile < tile_count; ++tile) {
                const float left = tile * width;
                const float right = left + width;
                if (std::max(from, to) < left || std::min(from, to) >= right) {
                    continue;
                }
                const auto elapsed = (end - start).count();
                const auto first = std::clamp((left - from) / (to - from), 0.0f, 1.0f);
                const auto last = std::clamp((right - from) / (to - from), 0.0f, 1.0f);
                // Avoid rounding an integral crossing a millisecond outward due to float error.
                constexpr float epsilon_ms = 0.0001f;
                const auto down = start + Milliseconds{static_cast<long long>(
                    std::floor(std::min(first, last) * elapsed + epsilon_ms))};
                const auto up = start + Milliseconds{static_cast<long long>(
                    std::ceil(std::max(first, last) * elapsed - epsilon_ms))};
                extend(tile, down, up);
            }
        }
        // Only the fast segment chooses tiles. Padding must not introduce new ones.
        FixedTouchWindow span{window.end, window.begin};
        for (int tile = 0; tile < tile_count; ++tile) {
            const auto [enter, leave] = occupied[tile];
            if (enter >= leave) continue;
            const auto down = std::max(hold_begin, enter - kFixedWindowPadding);
            const auto up = std::min(hold_end, leave + kFixedWindowPadding);
            const float lane = (tile + 0.5f) * width;
            contacts.push_back({TouchAt(down, lane), TouchAt(up, lane), {}, true});
            span.begin = std::min(span.begin, down);
            span.end = std::max(span.end, up);
        }
        // Moving parts are cut only on this path. Same-tile contacts merge globally later.
        if (span.begin >= span.end) continue;
        if (!windows.empty() && windows.back().end >= span.begin) {
            windows.back().end = std::max(windows.back().end, span.end);
        } else {
            windows.push_back(span);
        }
    }
    if (windows.empty()) return windows;
    const auto first = windows.front().begin;
    const auto last = windows.back().end;
    if (first - hold_begin < kFixedEndpointSnapGap) windows.front().begin = hold_begin;
    if (hold_end - last < kFixedEndpointSnapGap) windows.back().end = hold_end;
    for (auto i = first_contact; i < contacts.size(); ++i) {
        auto& contact = contacts[i];
        if (contact.start.offset == first) contact.start.offset = windows.front().begin;
        if (contact.end.offset == last) contact.end.offset = windows.back().end;
    }
    return windows;
}

void AssignEndpoint(std::vector<HoldTouch>& contacts, const HoldPathPoint& point, bool is_start,
                    std::vector<HoldTouch>& holds, std::vector<NoteTouch>& notes) {
    auto note = point.note;
    if (note.end_without_judgment || note.start_without_judgment) {
        return;
    }
    const auto [lower, upper] = JudgmentBounds(point);
    // Sustain requirements are resolved against all final contacts, including
    // adjacent moving parts, using the tolerance of the chart judgment.
    if (note.friction && note.flick == MMW::FlickType::None) return;
    if (!is_start || note.flick == MMW::FlickType::None) {
        for (auto& contact : contacts) {
            auto& endpoint = is_start ? contact.start : contact.end;
            if (endpoint.offset == note.offset && endpoint.lane >= lower && endpoint.lane <= upper &&
                endpoint.flick == MMW::FlickType::None &&
                (endpoint.tick == -1 || (!is_start && note.flick == MMW::FlickType::None))) {
                note.lane = endpoint.lane;
                endpoint = note;
                if (!is_start && note.flick == MMW::FlickType::None && note.judgment_id) {
                    contact.release_judgments.push_back(*note.judgment_id);
                }
                return;
            }
        }
    }
    note.friction = false;
    if (is_start || note.flick != MMW::FlickType::None) {
        notes.push_back(note);
    } else {
        holds.push_back({TouchAt(note.offset - kTapDuration, note.lane), note, {}, false, true});
    }
}

void EmitHold(const HoldPath& path, const std::vector<FixedTouchWindow>& windows, std::vector<HoldTouch>& contacts,
              std::vector<HoldTouch>& holds, std::vector<NoteTouch>& notes) {
    const auto begin = path.front().note.offset;
    const auto end = path.back().note.offset;
    auto resume = begin;
    for (auto& window : windows) {
        if (window.end <= resume || window.begin >= end) {
            continue;
        }
        if (begin >= window.begin) {
            AssignEndpoint(contacts, path.front(), true, holds, notes);
        } else if (resume < window.begin) {
            holds.push_back(SmoothMovingPart(path, resume, window.begin));
        }
        if (end <= window.end) {
            AssignEndpoint(contacts, path.back(), false, holds, notes);
            return;
        }
        resume = window.end;
    }
    holds.push_back(SmoothMovingPart(path, resume, end));
}

} // namespace

HoldCrossSection HoldCrossSectionAt(const HoldPath& path, Milliseconds offset) {
    const auto next = std::upper_bound(
        path.begin(), path.end(), offset,
        [](Milliseconds time, const HoldPathPoint& point) { return time < point.note.offset; });
    if (next == path.begin()) {
        return {path.front().note.lane, path.front().note.half_width};
    }
    const auto& prev = *(next - 1);
    if (next == path.end()) {
        return {prev.note.lane, prev.note.half_width};
    }
    const auto elapsed = offset - prev.note.offset;
    const auto duration = next->note.offset - prev.note.offset;
    const auto ratio = static_cast<float>(elapsed.count()) / duration.count();
    const auto ease = getEaseFunction(prev.ease);
    return {ease(prev.note.lane, next->note.lane, ratio),
            ease(prev.note.half_width, next->note.half_width, ratio)};
}

void BuildHoldTrajectories(const std::vector<HoldPath>& paths,
                           std::vector<HoldTouch>& holds, std::vector<NoteTouch>& notes) {
    const auto first = holds.size();
    std::vector<HoldTouch> contacts;
    std::vector<std::vector<FixedTouchWindow>> windows;
    windows.reserve(paths.size());
    for (const auto& path : paths) {
        windows.push_back(BuildFixedWindows(path, contacts));
    }
    std::sort(contacts.begin(), contacts.end(), [](const HoldTouch& a, const HoldTouch& b) {
        if (a.start.lane != b.start.lane) {
            return a.start.lane < b.start.lane;
        }
        return a.start.offset < b.start.offset;
    });
    std::vector<HoldTouch> merged;
    for (auto& contact : contacts) {
        if (!merged.empty() && merged.back().start.lane == contact.start.lane &&
            merged.back().end.offset >= contact.start.offset) {
            merged.back().end.offset = std::max(merged.back().end.offset, contact.end.offset);
        } else {
            merged.push_back(std::move(contact));
        }
    }
    for (std::size_t i = 0; i < paths.size(); ++i) {
        EmitHold(paths[i], windows[i], merged, holds, notes);
    }
    std::stable_sort(merged.begin(), merged.end(), [](const HoldTouch& a, const HoldTouch& b) {
        return a.start.offset < b.start.offset;
    });
    holds.insert(holds.end(), std::make_move_iterator(merged.begin()),
                 std::make_move_iterator(merged.end()));
    for (auto i = first; i < holds.size(); ++i) {
        auto& hold = holds[i];
        const auto& end = hold.end;
        if (hold.release_judgments.empty() && end.judgment_id && !end.end_without_judgment &&
            !end.friction && end.flick == MMW::FlickType::None) {
            hold.release_judgments.push_back(*end.judgment_id);
        }
    }
}

} // namespace psh

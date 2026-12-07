#include "sus/hold_trajectory.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "player/auto_play_constant.h"

namespace psh {
namespace {

using namespace std::chrono_literals;
namespace MMW = MikuMikuWorld;

constexpr auto kHoldSmoothingSigma = 20ms;
constexpr auto kHoldSmoothingRadius = 3 * kHoldSmoothingSigma;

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

std::vector<HoldStepTouch> SmoothHoldPath(const HoldPath& path) {
    const auto begin = path.front().note.offset;
    const auto end = path.back().note.offset;
    if (end <= begin) {
        return {};
    }

    std::vector<HoldStepTouch> samples{{begin, path.front().note.lane}};
    for (auto time = begin + kHoldSampleInterval; time < end; time += kHoldSampleInterval) {
        samples.push_back({time, HoldLaneAt(path, time)});
    }
    samples.push_back({end, path.back().note.lane});

    std::vector<HoldStepTouch> steps;
    steps.reserve(samples.size() - 1);
    auto window_start = samples.begin();
    for (auto sample = samples.begin() + 1; sample != samples.end() - 1; ++sample) {
        const auto time = sample->offset;
        while (window_start->offset < time - kHoldSmoothingRadius) {
            ++window_start;
        }

        float weighted_lane = 0.0f;
        float total_weight = 0.0f;
        for (auto point = window_start;
             point != samples.end() && point->offset <= time + kHoldSmoothingRadius;
             ++point) {
            const float distance =
                static_cast<float>((point->offset - time).count()) / kHoldSmoothingSigma.count();
            const float weight = std::exp(-0.5f * distance * distance);
            weighted_lane += point->lane * weight;
            total_weight += weight;
        }

        // Fade in and out near the endpoints to preserve the authored head and tail lanes.
        const auto edge_distance = std::min({time - begin, end - time, kHoldSmoothingRadius});
        const float blend = static_cast<float>(edge_distance.count()) / kHoldSmoothingRadius.count();
        steps.push_back({time, lerp(sample->lane, weighted_lane / total_weight, blend)});
    }
    steps.push_back(samples.back());
    return steps;
}

constexpr auto kPlanningInterval = 5ms;
constexpr float kCoverageRadius = 1.5f;
constexpr float kLaneCount = 12.0f;

struct TouchSample {
    Milliseconds time;
    float target;
    float lower;
    float upper;
};

struct TouchStroke {
    std::size_t original_path;
    HoldTouch hold;
    std::vector<std::size_t> samples;
};

struct SampleFrame {
    std::size_t begin;
    std::size_t end;
};

struct ProjectionBlock {
    std::size_t begin, end;
    float sum, lower, upper, lane;
};

// Keep the left-to-right order. Fixed endpoints may require adjacent strokes to meet.
bool ProjectFrame(const std::vector<TouchSample>& samples, SampleFrame frame,
                  std::vector<float>& lanes, std::vector<ProjectionBlock>& blocks) {
    blocks.clear();
    for (auto i = frame.begin; i < frame.end; ++i) {
        const float value = lanes[i];
        const float lower = samples[i].lower;
        const float upper = samples[i].upper;
        blocks.push_back({i, i + 1, value, lower, upper, std::clamp(value, lower, upper)});
        while (blocks.size() > 1 && blocks[blocks.size() - 2].lane > blocks.back().lane) {
            const auto right = blocks.back();
            blocks.pop_back();
            auto& left = blocks.back();
            left.end = right.end;
            left.sum += right.sum;
            left.lower = std::max(left.lower, right.lower);
            left.upper = std::min(left.upper, right.upper);
            if (left.lower > left.upper) {
                return false;
            }
            left.lane = std::clamp(left.sum / (left.end - left.begin), left.lower, left.upper);
        }
    }
    for (const auto& block : blocks) {
        for (auto i = block.begin; i < block.end; ++i) {
            lanes[i] = block.lane;
        }
    }
    return true;
}

bool OptimizeTouchLanes(const std::vector<TouchSample>& samples,
                        const std::vector<SampleFrame>& frames,
                        const std::vector<TouchStroke>& strokes,
                        std::vector<float>& lanes) {
    for (const auto& sample : samples) {
        lanes.push_back(sample.target);
    }
    std::vector<ProjectionBlock> blocks;
    for (const auto frame : frames) {
        if (!ProjectFrame(samples, frame, lanes, blocks)) {
            return false;
        }
    }

    std::vector<float> current = lanes;
    std::vector<float> next(lanes.size());
    std::vector<float> gradient(lanes.size());
    float momentum = 1.0f;
    for (int iteration = 0; iteration < 600; ++iteration) {
        for (std::size_t i = 0; i < samples.size(); ++i) {
            gradient[i] = 0.15f * (lanes[i] - samples[i].target);
        }
        for (const auto frame : frames) {
            for (auto i = frame.begin + 1; i < frame.end; ++i) {
                const auto shortage = 12.0f * std::max(0.0f, kPreferredHoldSpacing - (lanes[i] - lanes[i - 1]));
                gradient[i - 1] += shortage;
                gradient[i] -= shortage;
            }
        }
        for (const auto& stroke : strokes) {
            const auto& points = stroke.samples;
            for (std::size_t i = 1; i < points.size(); ++i) {
                const auto previous = points[i - 1];
                const auto point = points[i];
                const auto speed = lanes[point] - lanes[previous];
                gradient[previous] -= speed;
                gradient[point] += speed;
                if (i >= 2) {
                    const auto before = points[i - 2];
                    const auto acceleration = 15.0f * (speed - (lanes[previous] - lanes[before]));
                    gradient[before] += acceleration;
                    gradient[previous] -= 2.0f * acceleration;
                    gradient[point] += acceleration;
                }
            }
        }
        for (std::size_t i = 0; i < lanes.size(); ++i) {
            next[i] = lanes[i] - gradient[i] / 300.0f;
        }
        for (const auto frame : frames) {
            if (!ProjectFrame(samples, frame, next, blocks)) {
                return false;
            }
        }
        const float next_momentum = (1.0f + std::sqrt(1.0f + 4.0f * momentum * momentum)) / 2.0f;
        const float extrapolation = (momentum - 1.0f) / next_momentum;
        for (std::size_t i = 0; i < lanes.size(); ++i) {
            lanes[i] = next[i] + extrapolation * (next[i] - current[i]);
        }
        current.swap(next);
        momentum = next_momentum;
    }
    lanes.swap(current);
    return true;
}

bool PlanTouchGroup(const std::vector<HoldPath>& paths,
                    const std::vector<std::size_t>& order, std::size_t begin,
                    std::size_t end, Milliseconds group_end, std::vector<HoldTouch>& holds) {
    std::vector<Milliseconds> times;
    const auto group_start = paths[order[begin]].front().note.offset;
    for (auto time = group_start; time < group_end; time += kPlanningInterval) {
        times.push_back(time);
    }
    for (auto i = begin; i < end; ++i) {
        const auto& path = paths[order[i]];
        const auto& head = path.front().note;
        const auto& tail = path.back().note;
        if (head.offset >= tail.offset || head.friction || head.flick != MMW::FlickType::None) {
            return false;
        }
        for (const auto& point : path) {
            times.push_back(point.note.offset);
        }
        if (tail.flick != MMW::FlickType::None) {
            const auto flick_start = tail.offset + kHoldEndSlideDelay;
            if (flick_start <= head.offset) {
                return false;
            }
            times.push_back(flick_start);
        }
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());

    std::vector<TouchSample> samples;
    std::vector<SampleFrame> frames;
    std::vector<TouchStroke> strokes;
    std::vector<std::size_t> active, active_strokes;
    std::vector<std::size_t> flick_slots(paths.size(), paths.size());
    auto next_path = begin;
    bool exchanged = false;
    for (const auto time : times) {
        while (next_path < end && paths[order[next_path]].front().note.offset == time) {
            active.push_back(order[next_path++]);
        }
        const auto lane = [&](std::size_t i) {
            const auto& path = paths[i];
            const auto& tail = path.back().note;
            return tail.flick != MMW::FlickType::None && time >= tail.offset + kHoldEndSlideDelay
                ? tail.lane : HoldLaneAt(path, time);
        };
        std::sort(active.begin(), active.end(), [&](auto a, auto b) {
            const float left = lane(a);
            const float right = lane(b);
            return left == right ? a < b : left < right;
        });

        const auto first_sample = samples.size();
        // The targets can exchange ranks, while live strokes keep their relative order.
        for (std::size_t rank = 0; rank < active.size(); ++rank) {
            const auto index = active[rank];
            const auto& head = paths[index].front().note;
            const auto& tail = paths[index].back().note;
            const bool is_head = head.offset == time;
            const bool is_tail = tail.offset == time;
            const bool flicking = tail.flick != MMW::FlickType::None &&
                                  time >= tail.offset + kHoldEndSlideDelay;
            if (is_head) {
                active_strokes.insert(active_strokes.begin() + rank, strokes.size());
                strokes.push_back({index, {head, tail, {}}, {}});
            }
            const auto slot = active_strokes[rank];
            auto& stroke = strokes[slot];
            exchanged |= stroke.original_path != index;
            if (flicking) {
                // Playback keeps the horizontal coordinate fixed during the tail gesture.
                if (std::abs(tail.lane - HoldLaneAt(paths[index], time)) > kCoverageRadius) {
                    return false;
                }
                if (flick_slots[index] == paths.size()) {
                    flick_slots[index] = slot;
                } else if (flick_slots[index] != slot) {
                    return false;
                }
            }
            const float target = lane(index);
            const bool fixed = is_head || is_tail || flicking;
            const float lower = fixed ? target : std::max(0.0f, target - kCoverageRadius);
            const float upper = fixed ? target : std::min(kLaneCount, target + kCoverageRadius);
            if (lower > upper) {
                return false;
            }
            stroke.samples.push_back(samples.size());
            samples.push_back({time, target, lower, upper});
            if (is_tail) {
                stroke.hold.end = tail;
            }
        }
        if (!active.empty()) {
            frames.push_back({first_sample, samples.size()});
        }
        for (std::size_t rank = active.size(); rank > 0; --rank) {
            const auto i = rank - 1;
            if (paths[active[i]].back().note.offset == time) {
                active.erase(active.begin() + i);
                active_strokes.erase(active_strokes.begin() + i);
            }
        }
    }

    std::vector<float> lanes;
    if (!exchanged || !OptimizeTouchLanes(samples, frames, strokes, lanes)) {
        return false;
    }
    for (auto& stroke : strokes) {
        for (std::size_t i = 1; i < stroke.samples.size(); ++i) {
            const auto index = stroke.samples[i];
            stroke.hold.steps.push_back({samples[index].time, lanes[index]});
        }
        holds.push_back(std::move(stroke.hold));
    }
    return true;
}

} // namespace

float HoldLaneAt(const HoldPath& path, Milliseconds offset) {
    const auto next = std::upper_bound(
        path.begin(), path.end(), offset,
        [](Milliseconds time, const HoldPathPoint& point) { return time < point.note.offset; });
    if (next == path.begin()) {
        return path.front().note.lane;
    }
    const auto& prev = *(next - 1);
    if (next == path.end()) {
        return prev.note.lane;
    }
    const auto elapsed = offset - prev.note.offset;
    const auto duration = next->note.offset - prev.note.offset;
    const auto ratio = static_cast<float>(elapsed.count()) / duration.count();
    return getEaseFunction(prev.ease)(prev.note.lane, next->note.lane, ratio);
}

HoldTouch SampleAuthoredHold(const HoldPath& path) {
    HoldTouch hold{path.front().note, path.back().note, {}};
    for (std::size_t i = 1; i < path.size(); ++i) {
        const auto end = path[i].note.offset;
        for (auto time = path[i - 1].note.offset + kHoldSampleInterval;
             time < end; time += kHoldSampleInterval) {
            hold.steps.push_back({time, HoldLaneAt(path, time)});
        }
        hold.steps.push_back({end, path[i].note.lane});
    }
    return hold;
}

void BuildOrdinaryHolds(const std::vector<HoldPath>& paths,
                        std::vector<HoldTouch>& holds) {
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        order.push_back(i);
    }
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
        return paths[a].front().note.offset < paths[b].front().note.offset;
    });
    for (std::size_t begin = 0; begin < order.size();) {
        auto end = begin + 1;
        auto group_end = paths[order[begin]].back().note.offset;
        while (end < order.size() && paths[order[end]].front().note.offset < group_end) {
            group_end = std::max(group_end, paths[order[end]].back().note.offset);
            ++end;
        }
        if (end - begin < 2 || !PlanTouchGroup(paths, order, begin, end, group_end, holds)) {
            for (auto i = begin; i < end; ++i) {
                const auto& path = paths[order[i]];
                holds.push_back({path.front().note, path.back().note, SmoothHoldPath(path)});
            }
        }
        begin = end;
    }
}

} // namespace psh

#include "score_touch.h"

#include "sus/hold_trajectory.h"
#include "player/auto_play_constant.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_set>

#include <MikuMikuWorld/ScoreConverter.h>
#include <MikuMikuWorld/Tempo.h>

namespace MMW = MikuMikuWorld;

namespace {
using namespace psh;
using namespace std::chrono_literals;

constexpr auto kMaxGuideFrictionGap = 500ms;
constexpr auto kMaxFrictionGap = 100ms;
constexpr auto kFrictionTolerance = 10ms;
constexpr auto kOverlappingHoldJoinGap = 10ms;
constexpr auto kConflictLookahead = 150ms;
constexpr auto kSlideDelay = 0ms;
constexpr float kMaxGuideWidthDifference = 1.0f; // full width in lanes
constexpr float kMaxLaneSpeed = 0.2f; // lane / ms

JudgmentRequirement Requirement(const NoteTouch& note, JudgmentAction action) {
    const auto tolerance = note.friction ? kFrictionTolerance : 0ms;
    return {*note.judgment_id, note.tick, note.offset, note.lane, note.half_width,
            action, tolerance, note.flick, note.friction};
}

template<class Note>
bool IsWithinNote(float lane, const Note& note) {
    return std::abs(lane - note.lane) <= note.half_width;
}

bool CanReachFriction(const NoteTouch& previous, const NoteTouch& next) {
    const auto delay = next.offset - previous.offset;
    return delay > 0ms && delay <= kMaxFrictionGap &&
           std::abs(next.lane - previous.lane) <= kMaxLaneSpeed * delay.count();
}

void JoinContinuousHolds(std::vector<HoldPath>& paths) {
    std::vector<std::size_t> order(paths.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
        return paths[a].front().note.offset < paths[b].front().note.offset;
    });
    std::multimap<Milliseconds, std::size_t> tails;
    for (auto index : order) {
        auto& path = paths[index];
        const auto& head = path.front();
        if (head.note.offset >= path.back().note.offset) {
            continue;
        }
        tails.erase(tails.begin(), tails.lower_bound(head.note.offset - kMaxFrictionGap));
        if (head.note.flick == MMW::FlickType::None &&
            (head.note.start_without_judgment || head.note.friction)) {
            const float head_lane = head.judgment_lane.value_or(head.note.lane);
            auto candidate = std::make_reverse_iterator(tails.upper_bound(head.note.offset));
            for (; candidate != tails.rend(); ++candidate) {
                const auto it = std::prev(candidate.base());
                const auto& tail = paths[it->second].back();
                const float tail_lane = tail.judgment_lane.value_or(tail.note.lane);
                const float lower = std::max(head_lane - head.note.half_width,
                                             tail_lane - tail.note.half_width);
                const float upper = std::min(head_lane + head.note.half_width,
                                             tail_lane + tail.note.half_width);
                const auto delay = head.note.offset - tail.note.offset;
                const bool collapse = delay < kOverlappingHoldJoinGap && lower < upper;
                if (!collapse && !CanReachFriction(tail.note, head.note)) {
                    continue;
                }
                auto& previous = paths[it->second];
                auto join = head;
                join.note.friction = true; // Keep the connection point within its key range.
                join.note.start_without_judgment = false;
                if (collapse) {
                    join.note.lane = (lower + upper) / 2.0f;
                    join.note.half_width = (upper - lower) / 2.0f;
                    join.judgment_lane.reset();
                    previous.back() = join;
                } else {
                    previous.push_back(join);
                }
                previous.insert(previous.end(), std::make_move_iterator(path.begin() + 1),
                                std::make_move_iterator(path.end()));
                path.clear();
                index = it->second;
                tails.erase(it);
                break;
            }
        }
        const auto& tail = paths[index].back().note;
        if (tail.flick == MMW::FlickType::None &&
            (tail.end_without_judgment || tail.friction)) {
            tails.emplace(tail.offset, index);
        }
    }
    paths.erase(std::remove_if(paths.begin(), paths.end(),
                              [](const HoldPath& path) { return path.empty(); }), paths.end());
}

void DeduplicateNotes(std::vector<NoteTouch>& notes) {
    std::set<std::tuple<int, float, float, MMW::FlickType, bool, bool, bool, bool>> seen;
    notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const NoteTouch& note) {
        return !seen.emplace(note.tick, note.lane, note.half_width, note.flick,
                             note.friction, note.end_without_judgment,
                             note.start_without_judgment, note.critical).second;
    }), notes.end());
}

template<class Note>
bool InConflictRange(float lane, const Note& note) {
    return std::abs(lane - note.lane) <= note.half_width + 1.5f;
}

template<class Note>
bool ConflictsWithUp(const Note& release, Milliseconds time, float lane) {
    return release.offset >= time && InConflictRange(lane, release) &&
           (release.offset != time || !IsWithinNote(lane, release));
}

template<class Note>
const Note* FindActionConflict(const std::vector<Note>& judgments,
                                    Milliseconds time, float lane) {
    auto it = std::upper_bound(judgments.begin(), judgments.end(), time,
        [](Milliseconds offset, const auto& note) { return offset < note.offset; });
    for (; it != judgments.end() && it->offset <= time + kConflictLookahead; ++it) {
        if (InConflictRange(lane, *it)) {
            return &*it;
        }
    }
    return nullptr;
}

// A nearby tap supplies the required Down before the hidden head can join a previous tail.
void MergeHiddenHeadsWithTaps(std::vector<HoldPath>& paths, std::vector<NoteTouch>& notes) {
    std::vector<HoldPathPoint*> heads;
    for (auto& path : paths) {
        auto& head = path.front();
        if (head.note.start_without_judgment && head.note.flick == MMW::FlickType::None) {
            heads.push_back(&head);
        }
    }
    std::stable_sort(heads.begin(), heads.end(), [](const auto* a, const auto* b) {
        return a->note.tick < b->note.tick;
    });
    std::unordered_set<int> used;
    for (auto* head : heads) {
        auto& start = head->note;
        auto it = std::upper_bound(notes.begin(), notes.end(), start.tick,
            [](int tick, const NoteTouch& note) { return tick < note.tick; });
        while (it != notes.begin()) {
            const auto& tap = *--it;
            if (start.offset - tap.offset >= kOverlappingHoldJoinGap) {
                break;
            }
            if (tap.friction || tap.flick != MMW::FlickType::None ||
                !tap.judgment_id || used.count(*tap.judgment_id)) {
                continue;
            }
            const float left = std::max(start.lane - start.half_width, tap.lane - tap.half_width);
            const float right = std::min(start.lane + start.half_width, tap.lane + tap.half_width);
            if (left >= right) {
                continue;
            }
            used.insert(*tap.judgment_id);
            start = tap;
            start.lane = (left + right) / 2.0f;
            start.half_width = (right - left) / 2.0f;
            break;
        }
    }
    notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const NoteTouch& note) {
        return note.judgment_id && used.count(*note.judgment_id);
    }), notes.end());
}

bool CoversSustain(const std::vector<PlannedTouchEvent>& events, const JudgmentRequirement& note) {
    const auto tolerance = note.tolerance;
    const auto begin = std::max(events.front().offset, note.offset - tolerance);
    const auto end = std::min(events.back().offset, note.offset + tolerance);
    if (begin > end) {
        return false;
    }
    if (end == events.back().offset && IsWithinNote(events.back().lane, note)) {
        return true;
    }
    // Clip each motion segment to the judgment window without extending the contact.
    auto to = std::upper_bound(events.begin(), events.end(), begin,
        [](Milliseconds offset, const PlannedTouchEvent& event) { return offset < event.offset; });
    for (; to != events.end(); ++to) {
        const auto& from = *std::prev(to);
        if (from.offset > end) break;
        if (from.offset == to->offset) continue;
        // Intersect the time window with the part of this segment inside the key.
        double lo = (std::max(begin, from.offset) - from.offset).count();
        double hi = (std::min(end, to->offset) - from.offset).count();
        const double speed = (to->lane - from.lane) / double((to->offset - from.offset).count());
        if (speed == 0) {
            if (!IsWithinNote(from.lane, note)) continue;
        } else {
            const double left = (note.lane - note.half_width - from.lane) / speed;
            const double right = (note.lane + note.half_width - from.lane) / speed;
            lo = std::max(lo, std::min(left, right));
            hi = std::min(hi, std::max(left, right));
            if (lo > hi + 1e-9) continue;
        }
        return true;
    }
    return false;
}

void AppendFlick(std::vector<PlannedTouchEvent>& events, Milliseconds start) {
    const auto lane = events.back().lane;
    const auto height = events.back().slide_height;
    for (auto elapsed = 0ms; elapsed < kSlideDuration; elapsed += kTouchSampleInterval) {
        const float progress = static_cast<float>(elapsed.count()) / kSlideDuration.count();
        events.push_back({start + elapsed, lane, height + progress, PlannedAction::Move});
    }
    events.push_back({start + kSlideDuration, lane, height + 1.0f, PlannedAction::Move});
}

std::vector<PlannedTouchEvent> BuildEvents(const NoteTouch& note) {
    const bool flick = note.flick != MMW::FlickType::None;
    const auto start = note.offset + (flick ? kSlideDelay : 0ms);
    std::vector<PlannedTouchEvent> events{{start, note.lane, 0, PlannedAction::Down}};
    if (flick) {
        AppendFlick(events, start);
    }
    const auto& last = events.back();
    const auto up = start + (flick ? kSlideDuration : kTapDuration);
    events.push_back({up, last.lane, last.slide_height, PlannedAction::Up});
    return events;
}

std::vector<PlannedTouchEvent> BuildEvents(const HoldTouch& hold) {
    const bool head_flick = hold.start.flick != MMW::FlickType::None;
    const bool tail_flick = hold.end.flick != MMW::FlickType::None;
    const auto head_time = hold.start.offset + (head_flick ? kSlideDelay : 0ms);
    std::vector<PlannedTouchEvent> events{
        {head_time, hold.start.lane, head_flick ? -1.0f : 0.0f, PlannedAction::Down}};
    if (head_flick) {
        AppendFlick(events, head_time);
    }
    const auto motion_start = events.back().offset;
    const auto tail_time = std::max(motion_start, hold.end.offset + (tail_flick ? kSlideDelay : 0ms));
    for (const auto& step : hold.steps) {
        if (step.offset >= motion_start && step.offset <= tail_time) {
            events.push_back({step.offset, step.lane, 0, PlannedAction::Move});
        }
    }
    if (tail_flick) {
        AppendFlick(events, tail_time);
    }
    const auto& last = events.back();
    const auto up = tail_time + (tail_flick ? kSlideDuration : 0ms);
    events.push_back({std::max(up, last.offset), last.lane, last.slide_height, PlannedAction::Up});
    return events;
}

// Only planning needs to know which boundary actions are already occupied.
bool MatchesHorizontalSlide(MMW::FlickType flick, float delta, Milliseconds duration) {
    constexpr float min_speed = 0.02f; // lane / ms
    if (duration <= 0ms || std::abs(delta) <= min_speed * duration.count() + 1e-6f) return false;
    return (flick != MMW::FlickType::Left || delta < 0) &&
           (flick != MMW::FlickType::Right || delta > 0);
}

struct PlanningContact {
    std::vector<PlannedTouchEvent> events;
    std::optional<int> press;
    std::vector<int> releases;
    struct Slide {
        int id;
        std::optional<SlideSegment> segment{};
    };
    std::vector<Slide> slides;
    std::optional<NoteTouch> extendable_tail;
    bool release_only{};

    explicit PlanningContact(const NoteTouch& n) : events(BuildEvents(n)), press(n.press_judgment_id) {
        if (n.flick != MMW::FlickType::None) slides.push_back({*n.judgment_id});
    }

    explicit PlanningContact(const HoldTouch& h)
        : events(BuildEvents(h)), press(h.start.press_judgment_id),
          releases(h.release_judgments), release_only(h.release_only) {
        for (const auto* endpoint : {&h.start, &h.end}) {
            if (endpoint->flick != MMW::FlickType::None) slides.push_back({*endpoint->judgment_id});
        }
    }

    explicit PlanningContact(const HoldPath& chain) {
        const auto& head = chain.front().note;
        events.push_back({head.offset + kSlideDelay, head.lane, 0, PlannedAction::Down});
        events.push_back({head.offset + kSlideDelay, head.lane, 0, PlannedAction::Move});
        // Each judgment owns the start of its outgoing leg. Guide samples
        // contribute geometry but never start a new gesture.
        for (auto it = chain.begin(); it != chain.end();) {
            const auto next = std::find_if(std::next(it), chain.end(),
                [](const auto& point) { return point.note.judgment_id.has_value(); });
            const auto& note = it->note;
            const auto end = next == chain.end() ? note.offset + kSlideDuration : next->note.offset;
            const auto duration = std::min(kSlideDuration, end - note.offset);
            const auto finish = note.offset + duration;
            const auto horizontal = MatchesHorizontalSlide(note.flick,
                HoldLaneAt(chain, finish) - note.lane, duration);
            const float height = events.back().slide_height;
            const float target = horizontal ? height : 1.0f - height;
            const auto first = events.size() - 1;
            auto point = std::next(it);
            for (auto t = note.offset; t < end;) {
                while (point != next && point->note.offset <= t) ++point;
                t = std::min(t + kTouchSampleInterval, t < finish ? finish : end);
                if (point != next) t = std::min(t, point->note.offset);
                const float progress = static_cast<float>((std::min(t, finish) - note.offset).count()) /
                                       duration.count();
                events.push_back({t + kSlideDelay, HoldLaneAt(chain, t),
                                  height + (target - height) * progress, PlannedAction::Move});
                if (t == finish) {
                    slides.push_back({*note.judgment_id, SlideSegment{first, events.size() - 1}});
                }
            }
            it = next;
        }
        const auto& last = events.back();
        events.push_back({last.offset, last.lane, last.slide_height, PlannedAction::Up});
    }

    void Extend(const NoteTouch& next) {
        const auto previous = *extendable_tail;
        events.pop_back(); // Replace the possibly delayed Up, preserving every earlier sample.
        if (events.back().offset < previous.offset) {
            events.push_back({previous.offset, previous.lane, 0, PlannedAction::Move});
        }
        for (auto t = previous.offset + kTouchSampleInterval; t < next.offset; t += kTouchSampleInterval) {
            const float ratio = static_cast<float>((t - previous.offset).count()) /
                                (next.offset - previous.offset).count();
            events.push_back({t, previous.lane + (next.lane - previous.lane) * ratio, 0, PlannedAction::Move});
        }
        events.push_back({next.offset, next.lane, 0, PlannedAction::Move});
        events.push_back({next.offset, next.lane, 0, PlannedAction::Up});
        extendable_tail = next;
    }
};

class ActionResolver {
public:
    ActionResolver(const std::vector<NoteTouch>& presses, const std::vector<NoteTouch>& releases)
        : presses_(presses), releases_(releases) {}

    void Resolve(PlanningContact& contact) {
        if (!contact.press) ResolveDown(contact.press, contact.events.front());
        if (contact.releases.empty()) ResolveUp(contact.events.back());
    }

    // Only standalone taps in this batch can be consumed. Their IDs survive
    // vector compaction, and removing a tap from the pool reserves it immediately.
    void ResolveBatch(std::vector<PlanningContact>& contacts, std::size_t first,
                      std::vector<NoteTouch>& candidates) {
        for (const auto& note : candidates) {
            if (note.press_judgment_id && note.flick == MMW::FlickType::None) {
                taps_.emplace(note.offset, &note);
            }
        }
        for (auto i = first; i < contacts.size(); ++i) Resolve(contacts[i]);
        taps_.clear();
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const auto& note) {
            return note.judgment_id && absorbed_.count(*note.judgment_id);
        }), candidates.end());
        absorbed_.clear();
    }

    void ResolveUp(PlannedTouchEvent& up) const {
        auto time = up.offset;
        // Each delay opens a new lookahead window. A margin-only hit must
        // pass that judgment, while a real hit can share the same timestamp.
        for (auto it = AtRelease(time); it != releases_.end() && it->offset <= time + kConflictLookahead; ++it) {
            if (!ConflictsWithUp(*it, time, up.lane)) continue;
            time = it->offset + (IsWithinNote(up.lane, *it) ? 0ms : 1ms);
        }
        up.offset = time;
    }

    std::vector<NoteTouch>::const_iterator AtRelease(Milliseconds time) const {
        return std::lower_bound(releases_.begin(), releases_.end(), time,
            [](const NoteTouch& note, Milliseconds t) { return note.offset < t; });
    }

private:
    void ResolveDown(std::optional<int>& press, PlannedTouchEvent& down) {
        auto time = down.offset;
        while (true) {
            const auto* conflict = FindActionConflict(presses_, time, down.lane);
            const auto earlier = conflict ? conflict->offset - kConflictLookahead - 1ms : time;
            const auto limit = conflict ? earlier - kConflictLookahead : time;
            auto it = taps_.upper_bound(time);
            while (it != taps_.begin()) {
                --it;
                if (it->first < limit) break;
                if (!IsWithinNote(down.lane, *it->second)) continue;
                down.offset = it->first;
                press = it->second->press_judgment_id;
                absorbed_.insert(*press);
                taps_.erase(it);
                return;
            }
            if (!conflict) break;
            time = earlier;
        }
        down.offset = time;
    }

    const std::vector<NoteTouch>& presses_;
    const std::vector<NoteTouch>& releases_;
    std::multimap<Milliseconds, const NoteTouch*> taps_;
    std::unordered_set<int> absorbed_;
};

void AddPaths(const std::vector<HoldPath>& paths, std::vector<PlanningContact>& contacts) {
    std::vector<HoldTouch> holds;
    std::vector<NoteTouch> fallbacks;
    BuildHoldTrajectories(paths, holds, fallbacks);
    for (const auto& hold : holds) {
        auto& contact = contacts.emplace_back(hold);
        const auto& tail = hold.end;
        const bool fixed_tail = hold.fixed_contact && tail.tick == -1 &&
            std::any_of(paths.begin(), paths.end(), [&](const HoldPath& path) {
                const auto& end = path.back().note;
                return end.end_without_judgment && end.offset == tail.offset && IsWithinNote(tail.lane, end);
            });
        if ((tail.end_without_judgment || fixed_tail) && tail.flick == MMW::FlickType::None) {
            contact.extendable_tail = tail;
        }
    }
    for (const auto& n : fallbacks) contacts.emplace_back(n);
}

std::chrono::duration<float, std::milli> TicksToDuration(int ticks, int beat_ticks, float bpm) {
    return std::chrono::duration<float, std::milli>{
        static_cast<int64_t>(ticks) * 60 * 1000 / bpm / beat_ticks};
}

Milliseconds AccumulateTicks(int tick, int beat_ticks, const std::vector<MMW::Tempo>& bpms) {
    std::chrono::duration<float, std::milli> total{};
    int acc_ticks = 0;
    int last_bpm = 0;
    for (int i = 0; i < bpms.size() - 1; ++i) {
        last_bpm = i;
        int ticks = bpms[i + 1].tick - bpms[i].tick;
        if (acc_ticks + ticks >= tick) break;

        acc_ticks += ticks;
        total +=
            TicksToDuration(bpms[i + 1].tick - bpms[i].tick, beat_ticks, bpms[i].bpm);
        last_bpm = i + 1;
    }
    total +=
        TicksToDuration(tick - bpms[last_bpm].tick, beat_ticks, bpms[last_bpm].bpm);
    return std::chrono::duration_cast<Milliseconds>(total);
}

NoteTouch NoteToTouch(const MMW::Note &note, int id, const MMW::Score &score) {
    NoteTouch ret;
    ret.offset = SusTickOffset(score, note.tick);
    ret.tick = note.tick;
    ret.lane = note.lane + note.width / 2.0;
    ret.friction = note.friction;
    ret.critical = note.critical;
    ret.flick = note.flick;
    ret.half_width = note.width / 2.0f;
    ret.judgment_id = id;
    return ret;
}

void AppendGuideHold(const HoldPath& guide,
                     const std::vector<NoteTouch>& notes,
                     const std::vector<int>& matched,
                     std::unordered_set<int>& used_note_indices,
                     std::vector<HoldPath>& paths) {
    if (matched.size() < 2) {
        return;
    }

    const auto& start = notes[matched.front()];
    const auto& end = notes[matched.back()];
    std::vector<Milliseconds> sample_times;
    auto prev_offset = start.offset;
    for (std::size_t i = 1; i < matched.size(); ++i) {
        const auto offset = notes[matched[i]].offset;
        for (auto time = prev_offset + kTouchSampleInterval; time < offset;
             time += kTouchSampleInterval) {
            sample_times.push_back(time);
        }
        sample_times.push_back(offset);
        prev_offset = offset;
    }
    for (const auto& point : guide) {
        if (point.note.offset > start.offset && point.note.offset < end.offset) {
            sample_times.push_back(point.note.offset);
        }
    }
    std::sort(sample_times.begin(), sample_times.end());
    sample_times.erase(std::unique(sample_times.begin(), sample_times.end()), sample_times.end());
    HoldPath path{{start, MMW::EaseType::Linear}};
    auto next_match = matched.begin() + 1;
    for (const auto time : sample_times) {
        NoteTouch point{};
        std::optional<float> judgment_lane;
        if (next_match != matched.end() && time == notes[*next_match].offset) {
            point = notes[*next_match++];
            judgment_lane = point.lane;
        }
        point.offset = time;
        point.lane = HoldLaneAt(guide, time);
        const auto guide_point = std::lower_bound(guide.begin(), guide.end(), time,
            [](const HoldPathPoint& entry, Milliseconds offset) { return entry.note.offset < offset; });
        const bool is_control_point = judgment_lane.has_value() ||
            (guide_point != guide.end() && guide_point->note.offset == time);
        path.push_back({point, MMW::EaseType::Linear, judgment_lane, is_control_point});
    }
    paths.push_back(std::move(path));
    used_note_indices.insert(matched.begin(), matched.end());
}

void MergeGuideFriction(const HoldPath& guide,
                        const std::vector<NoteTouch>& notes,
                        std::unordered_set<int>& used_note_indices,
                        std::vector<HoldPath>& paths) {
    const int first_tick = guide.front().note.tick;
    const int last_tick = guide.back().note.tick;
    const auto first = std::lower_bound(
        notes.begin(), notes.end(), first_tick,
        [](const NoteTouch& note, int tick) { return note.tick < tick; });
    std::vector<int> ordinary, sliding;
    for (auto it = first; it != notes.end() && it->tick <= last_tick; ++it) {
        const int index = static_cast<int>(it - notes.begin());
        const auto& note = *it;
        const bool flick = note.flick != MMW::FlickType::None;
        auto& matched = flick ? sliding : ordinary;
        if (used_note_indices.count(index) || (flick && !note.friction) ||
            (!note.friction && note.tick != first_tick) ||
            (!matched.empty() && note.offset <= notes[matched.back()].offset)) {
            continue;
        }
        const auto section = HoldCrossSectionAt(guide, note.offset);
        if (!IsWithinNote(section.lane, note) ||
            2.0f * std::abs(section.half_width - note.half_width) > kMaxGuideWidthDifference) {
            continue;
        }
        if (!matched.empty() &&
            note.offset - notes[matched.back()].offset > kMaxGuideFrictionGap) {
            AppendGuideHold(guide, notes, matched, used_note_indices, paths);
            matched.clear();
        }
        matched.push_back(index);
    }
    AppendGuideHold(guide, notes, ordinary, used_note_indices, paths);
    AppendGuideHold(guide, notes, sliding, used_note_indices, paths);
}

} // namespace

namespace psh {

Milliseconds SusTickOffset(const MMW::Score& score, int tick) {
    return AccumulateTicks(tick, 480, score.tempoChanges);
}

MMW::Score ConvertSusToScore(const MMW::SUS& sus) {
    // MikuMikuWorld advances global note and skill IDs during conversion.
    static std::mutex conversion_mutex;
    const std::lock_guard<std::mutex> lock(conversion_mutex);
    return MMW::ScoreConverter::susToScore(sus);
}

std::chrono::duration<double, std::milli> EstimateSusHitDelay(
    const MMW::Score& score, int note_tick, Milliseconds nominal_delay) {
    using FractionalMilliseconds = std::chrono::duration<double, std::milli>;
    const auto& changes = score.hiSpeedChanges;
    if (nominal_delay <= Milliseconds::zero() || changes.empty()) {
        return nominal_delay;
    }

    // A change at the judgment tick has no effect on the preceding travel.
    auto change = std::lower_bound(
        changes.begin(), changes.end(), note_tick,
        [](const MMW::HiSpeedChange& entry, int tick) { return entry.tick < tick; });
    FractionalMilliseconds remaining = nominal_delay;
    FractionalMilliseconds elapsed{};
    double end_ms = MMW::accumulateDuration(note_tick, 480, score.tempoChanges) * 1000.0;
    while (change != changes.begin()) {
        --change;
        const double speed = change->speed;
        if (!std::isfinite(speed) || speed < 0.0) {
            return nominal_delay;
        }
        const double start_ms =
            MMW::accumulateDuration(change->tick, 480, score.tempoChanges) * 1000.0;
        const FractionalMilliseconds segment{end_ms - start_ms};
        if (speed > 0.0 && (remaining <= segment * speed || change->tick == 0)) {
            return elapsed + remaining / speed;
        }
        if (change->tick == 0) {
            return nominal_delay;
        }
        remaining -= segment * speed;
        elapsed += segment;
        end_ms = start_ms;
    }
    // Extend the opening speed into the lead-in for a note at tick zero.
    if (note_tick == 0 && changes.front().tick == 0 &&
        std::isfinite(changes.front().speed) && changes.front().speed > 0.0f) {
        return remaining / changes.front().speed;
    }
    return elapsed + remaining;
}

ScoreTouch ScoreToTouch(const MMW::Score &score) {
    if (score.tempoChanges.empty() || std::any_of(score.tempoChanges.begin(), score.tempoChanges.end(),
            [](const auto& t) { return !std::isfinite(t.bpm) || t.bpm <= 0; })) {
        throw std::invalid_argument("Cannot plan touches without valid tempo changes");
    }
    ScoreTouch ret;
    std::vector<NoteTouch> presses;
    std::vector<NoteTouch> releases;
    std::unordered_set<int> hold_note_ids;
    std::vector<HoldPath> guides;
    std::vector<HoldPath> ordinary_paths;
    std::vector<JudgmentRequirement> hold_checkpoints;
    // IDs belong to the source chart, not the semantic key. Compare complete
    // ordered paths before collecting any judgments or merging their heads.
    using NodeKey = std::tuple<int, int, int, bool, bool, MMW::FlickType,
                               MMW::HoldStepType, MMW::EaseType>;
    std::set<std::tuple<MMW::HoldNoteType, MMW::HoldNoteType, std::vector<NodeKey>>> seen_paths;
    for (const auto &[id, hold] : score.holdNotes) {
        const bool is_guide = hold.isGuide();
        std::vector<NodeKey> key;
        const auto add_node = [&](int node, MMW::HoldStepType type, MMW::EaseType ease) {
            hold_note_ids.insert(node);
            const auto& n = score.notes.at(node);
            key.emplace_back(n.tick, n.lane, n.width, n.critical, n.friction, n.flick, type, ease);
        };
        add_node(hold.start.ID, hold.start.type, hold.start.ease);
        for (const auto& step : hold.steps) add_node(step.ID, step.type, step.ease);
        add_node(hold.end, MMW::HoldStepType::Normal, MMW::EaseType::Linear);
        if (!seen_paths.emplace(hold.startType, hold.endType, std::move(key)).second) continue;
        HoldPath path;
        path.reserve(hold.steps.size() + 2);
        auto head = NoteToTouch(score.notes.at(hold.start.ID), hold.start.ID, score);
        head.start_without_judgment = hold.startType == MMW::HoldNoteType::Hidden;
        if (!is_guide && !head.start_without_judgment && !head.friction) {
            head.press_judgment_id = head.judgment_id;
            presses.push_back(head);
        }
        if (!is_guide && !head.start_without_judgment && head.flick != MMW::FlickType::None) {
            ret.requirements.push_back(Requirement(head, JudgmentAction::Slide));
        }
        if (!is_guide && !head.start_without_judgment && head.friction && head.flick == MMW::FlickType::None) {
            hold_checkpoints.push_back(Requirement(head, JudgmentAction::Sustain));
        }
        if (head.start_without_judgment) {
            head.friction = false;
            head.flick = MMW::FlickType::None;
        }
        path.push_back({head, hold.start.ease});
        for (const auto& step : hold.steps) {
            if (step.type != MMW::HoldStepType::Skip) {
                auto note = NoteToTouch(score.notes.at(step.ID), step.ID, score);
                const bool checkpoint = !is_guide && step.type == MMW::HoldStepType::Normal;
                path.push_back({note, step.ease, {}, true, checkpoint});
                if (checkpoint) {
                    note.friction = false; // Explicit hold steps are exact checkpoints.
                    hold_checkpoints.push_back(Requirement(note, JudgmentAction::Sustain));
                }
            }
        }
        auto tail = NoteToTouch(score.notes.at(hold.end), hold.end, score);
        tail.end_without_judgment = hold.endType == MMW::HoldNoteType::Hidden;
        if (!is_guide && !tail.end_without_judgment && !tail.friction &&
            tail.flick == MMW::FlickType::None) {
            releases.push_back(tail);
        }
        if (!is_guide && !tail.end_without_judgment && tail.flick != MMW::FlickType::None) {
            ret.requirements.push_back(Requirement(tail, JudgmentAction::Slide));
        }
        if (!is_guide && !tail.end_without_judgment && tail.friction && tail.flick == MMW::FlickType::None) {
            hold_checkpoints.push_back(Requirement(tail, JudgmentAction::Sustain));
        }
        if (tail.end_without_judgment) {
            tail.friction = false;
            tail.flick = MMW::FlickType::None;
        }
        path.push_back({tail, MMW::EaseType::Linear});
        if (is_guide) {
            guides.push_back(std::move(path));
            continue;
        }

        ordinary_paths.push_back(std::move(path));
    }
    std::vector<psh::NoteTouch> notes;
    for (const auto &[id, note] : score.notes) {
        if (hold_note_ids.find(id) == hold_note_ids.end()) {
            notes.push_back(NoteToTouch(note, id, score));
        }
    }

    std::stable_sort(notes.begin(), notes.end(),
              [](const NoteTouch &a, const NoteTouch &b) {
                  return a.tick < b.tick;
              });
    DeduplicateNotes(notes);
    std::vector<JudgmentRequirement> sustain_friction;
    for (auto& note : notes) {
        if (note.flick != MMW::FlickType::None) {
            ret.requirements.push_back(Requirement(note, JudgmentAction::Slide));
        }
        if (!note.friction) {
            note.press_judgment_id = note.judgment_id;
            presses.push_back(note);
        } else if (note.flick == MMW::FlickType::None) {
            sustain_friction.push_back(Requirement(note, JudgmentAction::Sustain));
        }
    }
    const auto by_time = [](const NoteTouch& a, const NoteTouch& b) { return a.offset < b.offset; };
    std::stable_sort(presses.begin(), presses.end(), by_time);
    std::stable_sort(releases.begin(), releases.end(), by_time);
    for (const auto& n : presses) ret.requirements.push_back(Requirement(n, JudgmentAction::Press));
    for (const auto& n : releases) ret.requirements.push_back(Requirement(n, JudgmentAction::Release));
    ret.requirements.insert(ret.requirements.end(), hold_checkpoints.begin(), hold_checkpoints.end());
    ret.requirements.insert(ret.requirements.end(), sustain_friction.begin(), sustain_friction.end());
    ActionResolver resolver(presses, releases);

    MergeHiddenHeadsWithTaps(ordinary_paths, notes);
    JoinContinuousHolds(ordinary_paths);
    std::vector<PlanningContact> planned;
    AddPaths(ordinary_paths, planned);
    resolver.ResolveBatch(planned, 0, notes);

    // Generate each tap once. Reserve contacts used for coverage before building chains.
    std::map<int, PlanningContact> taps;
    for (const auto& n : notes) {
        if (n.friction) continue;
        auto& tap = taps.try_emplace(*n.judgment_id, n).first->second;
        resolver.Resolve(tap);
    }
    std::unordered_set<int> covered;
    for (const auto& req : sustain_friction) {
        const auto matches = [&](const PlanningContact& c) { return CoversSustain(c.events, req); };
        if (!std::any_of(planned.begin(), planned.end(), matches)) {
            const auto tap = std::find_if(taps.begin(), taps.end(),
                [&](const auto& entry) { return matches(entry.second); });
            if (tap == taps.end()) continue;
            planned.push_back(std::move(tap->second));
            covered.insert(tap->first);
            taps.erase(tap);
        }
        covered.insert(req.note_id);
    }
    notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const auto& n) {
        return covered.count(*n.judgment_id);
    }), notes.end());

    const auto authored_count = planned.size();
    std::unordered_set<int> used_note_indices;
    std::vector<HoldPath> new_paths;
    for (const auto& guide : guides) {
        MergeGuideFriction(guide, notes, used_note_indices, new_paths);
    }

    struct MergeTarget {
        std::size_t index;
        bool existing_hold;
    };
    const auto guide_count = new_paths.size();
    std::vector<int> standalone_starts;
    std::multimap<Milliseconds, MergeTarget> merge_targets;
    for (std::size_t i = 0; i < guide_count; ++i) {
        merge_targets.emplace(new_paths[i].back().note.offset, MergeTarget{i, false});
    }
    for (std::size_t i = 0; i < planned.size(); ++i) {
        if (const auto& tail = planned[i].extendable_tail) {
            merge_targets.emplace(tail->offset, MergeTarget{i, true});
        }
    }

    for (int i = 0; i < notes.size(); ++i) {
        if (used_note_indices.count(i)) {
            continue;
        }
        const auto& note = notes[i];
        merge_targets.erase(merge_targets.begin(),
                            merge_targets.lower_bound(note.offset - kMaxFrictionGap));
        const bool sliding = note.flick != MMW::FlickType::None;
        if (note.friction) {
            const auto candidate = std::find_if(
                std::make_reverse_iterator(merge_targets.lower_bound(note.offset)),
                merge_targets.rend(), [&](const auto& entry) {
                    const auto [index, existing_hold] = entry.second;
                    const auto& previous = existing_hold ? *planned[index].extendable_tail
                                                         : new_paths[index].back().note;
                    return (previous.flick != MMW::FlickType::None) == sliding &&
                           CanReachFriction(previous, note);
                });
            if (candidate != merge_targets.rend()) {
                const auto target = std::prev(candidate.base());
                const auto [index, existing_hold] = target->second;
                if (existing_hold) {
                    planned[index].Extend(note);
                    resolver.ResolveUp(planned[index].events.back());
                } else {
                    if (index >= guide_count) {
                        used_note_indices.insert(standalone_starts[index - guide_count]);
                    }
                    new_paths[index].push_back({note, MMW::EaseType::Linear});
                }
                used_note_indices.insert(i);
                const auto next_target = target->second;
                merge_targets.erase(target);
                merge_targets.emplace(note.offset, next_target);
                continue;
            }
        }
        if (note.friction || !sliding) {
            merge_targets.emplace(note.offset, MergeTarget{new_paths.size(), false});
            new_paths.push_back({{note, MMW::EaseType::Linear}});
            standalone_starts.push_back(i);
        }
    }

    new_paths.erase(std::remove_if(new_paths.begin() + guide_count, new_paths.end(),
        [](const HoldPath& path) { return path.size() == 1; }), new_paths.end());
    new_paths.erase(std::remove_if(new_paths.begin(), new_paths.end(), [&](const HoldPath& path) {
        if (path.front().note.flick == MMW::FlickType::None) return false;
        planned.emplace_back(path);
        return true;
    }), new_paths.end());
    AddPaths(new_paths, planned);
    std::vector<NoteTouch> available;
    for (int i = 0; i < notes.size(); ++i) {
        if (used_note_indices.count(i)) continue;
        const auto& n = notes[i];
        if (!n.friction) available.push_back(n);
        else planned.emplace_back(n);
    }
    resolver.ResolveBatch(planned, authored_count, available);
    for (const auto& n : available) planned.push_back(std::move(taps.at(*n.judgment_id)));

    const auto visit_releases = [&](const PlannedTouchEvent& up, auto visit) {
        for (auto it = resolver.AtRelease(up.offset); it != releases.end() && it->offset == up.offset; ++it) {
            if (IsWithinNote(up.lane, *it)) visit(*it->judgment_id);
        }
    };
    std::unordered_set<int> shared;
    for (const auto& c : planned) {
        if (!c.release_only) visit_releases(c.events.back(), [&](int id) { shared.insert(id); });
    }
    planned.erase(std::remove_if(planned.begin(), planned.end(), [&](const PlanningContact& c) {
        return c.release_only && !c.press && !c.releases.empty() && shared.count(c.releases.front());
    }), planned.end());

    // Commit event streams once. IDs remain stable when contacts are sorted by Down.
    std::unordered_set<int> assigned_releases;
    const auto commit = [&](PlanningContact& c) {
        const auto id = ret.contacts.size();
        const auto assign = [&](int note, JudgmentAction action, std::optional<SlideSegment> segment = {}) {
            ret.assignments.push_back({note, score.notes.at(note).tick, action, id, segment});
        };
        if (c.press) assign(*c.press, JudgmentAction::Press);
        for (const auto& slide : c.slides) assign(slide.id, JudgmentAction::Slide, slide.segment);
        for (int release : c.releases) {
            if (assigned_releases.insert(release).second) assign(release, JudgmentAction::Release);
        }
        ret.contacts.push_back({id, std::move(c.events)});
        return id;
    };
    for (auto& c : planned) commit(c);

    std::stable_sort(hold_checkpoints.begin(), hold_checkpoints.end(),
        [](const auto& a, const auto& b) { return a.offset < b.offset; });
    for (const auto* pending : {&hold_checkpoints, &sustain_friction}) {
        for (const auto& req : *pending) {
            const auto owner = std::find_if(ret.contacts.begin(), ret.contacts.end(),
                [&](const auto& c) { return CoversSustain(c.events, req); });
            std::size_t id;
            if (owner == ret.contacts.end()) {
                NoteTouch fallback{req.offset, req.tick, req.lane, true, MMW::FlickType::None, req.half_width};
                fallback.judgment_id = req.note_id;
                PlanningContact extra(fallback);
                resolver.Resolve(extra);
                id = commit(extra);
            } else {
                id = owner->id;
            }
            ret.assignments.push_back({req.note_id, req.tick, req.action, id});
        }
    }
    for (const auto& c : ret.contacts) {
        visit_releases(c.events.back(), [&](int note) {
            if (assigned_releases.insert(note).second)
                ret.assignments.push_back({note, score.notes.at(note).tick, JudgmentAction::Release, c.id});
        });
    }
    std::stable_sort(ret.contacts.begin(), ret.contacts.end(), [](const auto& a, const auto& b) {
        return a.events.front().offset < b.events.front().offset;
    });
    return ret;
}

} // namespace psh

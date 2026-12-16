#include "player/note_sample.h"

#include <algorithm>
#include <cmath>

namespace psh {

namespace {
using namespace std::chrono_literals;
constexpr Milliseconds kCvSlideDelay{-20};
constexpr Milliseconds kCvHoldEndDelay{-60};
constexpr Milliseconds kMaxExtension{200};

bool NeedsRelease(const Note& note) {
    return !note.is_friction && note.IsHoldEnd();
}
} // namespace

Milliseconds CvTouchPlanner::PressLead(Milliseconds hit_delay) {
    return std::max(Milliseconds{0}, -hit_delay - kCvSlideDelay - kCvHoldEndDelay);
}

std::vector<CvTouch> CvTouchPlanner::Update(const std::vector<Note>& notes,
                                            Milliseconds hit_delay, TimePoint now,
                                            Milliseconds poll_interval) {
    const auto elapsed = now - base_time_;
    for (const auto& note : notes) {
        // Persistent contacts already cover passive friction notes.
        if (note.is_friction && !note.is_slide) continue;
        const auto hit = note.hit_time - base_time_ + hit_delay;
        const auto action = hit + kCvSlideDelay;
        CvTouch touch{action, action, note.hit_pos, note.is_slide};
        if (NeedsRelease(note)) {
            touch.down = (note.is_slide ? hit : action) + kCvHoldEndDelay;
        } else if (!note.is_slide) {
            touch.finish += kTapDuration;
        }
        pending_.push_back({note, touch});
    }

    // Gold arrows can resolve later than a following note. Keep uncommitted
    // contacts across frames, reserving the normal tail preparation time
    // (80 ms) or two polling intervals for a slow capture loop.
    const auto cutoff = elapsed + std::max(PressLead(Milliseconds{0}), 2 * poll_interval);
    std::stable_sort(pending_.begin(), pending_.end(), [](const Pending& a, const Pending& b) {
        return a.note.hit_time < b.note.hit_time;
    });
    std::vector<CvTouch> ready;
    std::vector<bool> used(pending_.size());
    for (size_t i = 0; i < pending_.size(); ++i) {
        const auto& tail = pending_[i];
        if (!NeedsRelease(tail.note)) continue;
        for (size_t j = i; j > 0;) {
            const auto& prev = pending_[--j];
            const auto gap = tail.note.hit_time - prev.note.hit_time;
            if (gap > kMaxExtension) break;
            const auto down = std::max(elapsed, prev.touch.down);
            if (used[j] || prev.note.IsHoldEnd() || prev.note.is_slide ||
                gap < kTapDuration || tail.touch.finish - down < kTapDuration)
                continue;

            // Use a stationary contact inside both bars. A narrow intersection
            // at a lane edge is unreliable under perspective/rounding errors.
            const int left = std::max(prev.touch.pos.x - prev.note.hit_width / 2,
                                      tail.touch.pos.x - tail.note.hit_width / 2);
            const int right = std::min(prev.touch.pos.x + prev.note.hit_width / 2,
                                       tail.touch.pos.x + tail.note.hit_width / 2);
            if (right - left < NoteFinder::kMinNoteWidth / 2) continue;
            if (std::min(prev.touch.down, tail.touch.down) > cutoff) break;
            ready.push_back({down, tail.touch.finish,
                             {(left + right) / 2, tail.touch.pos.y}, tail.touch.slide});
            used[j] = used[i] = true;
            break;
        }
    }

    size_t kept = 0;
    for (size_t i = 0; i < pending_.size(); ++i) {
        if (used[i]) continue;
        auto touch = pending_[i].touch;
        const bool standalone_flick = touch.slide && !NeedsRelease(pending_[i].note);
        if (!standalone_flick && touch.down > cutoff) {
            pending_[kept++] = pending_[i];
            continue;
        }
        // Preserve the original standalone gesture when no contact can reach
        // the tail, including the minimum duration for a late tap.
        if (touch.down < elapsed) {
            touch.finish = touch.slide ? std::max(elapsed, touch.finish)
                                       : touch.finish + (elapsed - touch.down);
            touch.down = elapsed;
        }
        ready.push_back(touch);
    }
    pending_.resize(kept);
    return ready;
}

std::vector<Note> NoteTracker::Update(
    TimePoint frame_time,
    const std::vector<std::pair<NoteColor, std::vector<Note>>>& observations,
    Milliseconds poll_interval, Milliseconds press_lead) {
    constexpr Milliseconds kMaxHitTimeDifference{52};
    constexpr int kMaxPositionDifference = 32;
    constexpr Milliseconds kOcclusionTime{130};

    struct Match {
        size_t track;
        size_t detection;
        int64_t cost;
    };

    std::vector<const Note*> detections;
    for (const auto& group : observations) {
        for (const auto& note : group.second) {
            detections.push_back(&note);
        }
    }

    std::vector<Match> matches;
    for (size_t i = 0; i < tracks_.size(); ++i) {
        const auto& track = tracks_[i];
        if (frame_time - track.last_seen > kOcclusionTime) continue;
        for (size_t j = 0; j < detections.size(); ++j) {
            const auto& note = *detections[j];
            const auto dt = std::chrono::abs(track.note.hit_time - note.hit_time);
            const int dx = std::abs(track.note.hit_pos.x - note.hit_pos.x);
            const int descent = note.box.y - track.note.box.y;
            const auto gap = frame_time - track.last_seen;
            const bool clear_descent = dx <= 14 && descent >= 6 && Milliseconds{4 * descent} >= gap;
            // A clear continuation can survive an outlier in predicted hit time.
            const auto time_limit = clear_descent ? Milliseconds{85} : kMaxHitTimeDifference;
            if (track.note.is_friction != note.is_friction ||
                track.note.color != note.color || dt > time_limit ||
                dx > kMaxPositionDifference || descent < -5) {
                continue;
            }
            matches.push_back({i, j, 2 * dt.count() + dx});
        }
    }
    std::stable_sort(matches.begin(), matches.end(),
                     [](const Match& a, const Match& b) { return a.cost < b.cost; });

    std::vector<bool> seen(tracks_.size());
    std::vector<bool> assigned(detections.size());
    for (const auto& match : matches) {
        if (seen[match.track] || assigned[match.detection]) continue;
        auto& track = tracks_[match.track];
        const auto& note = *detections[match.detection];
        if (note.box.y > track.note.box.y + 1) {
            track.note.hit_time +=
                (note.hit_time - track.note.hit_time) / (track.count + 1);
            track.note.hit_pos.x += (note.hit_pos.x - track.note.hit_pos.x) / (track.count + 1);
            track.note.box = note.box;
            ++track.count;
        }
        track.note.is_slide |= note.is_slide;
        track.note.hit_width = std::max(track.note.hit_width, note.hit_width);
        if (note.IsHoldEnd() || (note.IsHoldBegin() && !track.note.is_slide)) {
            track.note.hold = note.hold;
        } else if (track.note.is_slide && track.note.IsHoldBegin()) {
            // The arrow may become visible only after the first observation.
            track.note.hold = HoldType::None;
        }
        track.last_seen = frame_time;
        seen[match.track] = true;
        assigned[match.detection] = true;
    }

    for (size_t i = 0; i < detections.size(); ++i) {
        if (assigned[i]) continue;
        const auto& note = *detections[i];
        // Small friction diamonds may only resolve below the normal entry band.
        const int entry_limit = entry_lower_y_ + (note.is_friction ? 2 * note.box.width : 0);
        if (note.box.y + note.box.height / 2 >= entry_limit) continue;
        const bool fragment = std::any_of(tracks_.begin(), tracks_.end(),
                                          [&](const Track& track) {
            // A wide note can break into several narrower contours later in
            // its descent. Keep later, independently timed notes eligible.
            return track.submitted && track.note.is_friction == note.is_friction &&
                   std::chrono::abs(track.note.hit_time - note.hit_time) <= Milliseconds{28} &&
                   note.box.y + 5 >= track.note.box.y &&
                   4 * note.hit_width <= 3 * track.note.hit_width &&
                   2 * std::abs(track.note.hit_pos.x - note.hit_pos.x) +
                           note.hit_width <= track.note.hit_width + 24 &&
                   (track.note.color == note.color ||
                    frame_time >= track.note.hit_time);
        });
        if (!fragment) tracks_.push_back({note, frame_time});
    }

    std::vector<Note> ready;
    for (auto& track : tracks_) {
        if (track.submitted) continue;
        // A single bright diamond can be a transient particle.
        if (track.note.is_friction && track.count < 2) continue;
        const auto deadline = track.note.hit_time;
        // Gold arrows fade in. Reserve time for the early press on a normal hold end.
        const bool can_wait = deadline > frame_time + press_lead + poll_interval &&
                              frame_time == track.last_seen;
        const bool waiting_for_arrow = track.note.color == NoteColor::Yellow &&
            !track.note.is_slide && (track.note.is_friction || can_wait);
        if ((track.count >= 2 && !waiting_for_arrow) || deadline <= frame_time + poll_interval ||
            frame_time - track.last_seen >= kOcclusionTime) {
            // A regular green bar is always a hold endpoint. If the ribbon
            // stayed obscured, prefer a normal press over an early release.
            if (!track.note.IsHold() && track.note.color == NoteColor::Green &&
                !track.note.is_friction) {
                track.note.hold = HoldType::HoldBegin;
            }
            ready.push_back(track.note);
            track.submitted = true;
        }
    }
    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                                 [frame_time](const Track& track) {
        return frame_time - track.last_seen > kOcclusionTime;
    }), tracks_.end());
    return ready;
}

} // namespace psh

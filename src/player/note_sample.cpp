#include "player/note_sample.h"

#include <algorithm>
#include <cmath>

namespace psh {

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

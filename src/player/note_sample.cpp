#include "player/note_sample.h"

#include <algorithm>
#include <cmath>

namespace psh {

std::vector<Note> NoteTracker::Update(
    int64_t frame_time_ms,
    const std::vector<std::pair<NoteColor, std::vector<Note>>>& observations,
    int hit_delay_ms, int poll_interval_ms) {
    constexpr int kMaxHitTimeDifferenceMs = 52;
    constexpr int kMaxPositionDifference = 32;
    constexpr int kOcclusionTimeMs = 130;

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
        if (frame_time_ms - track.last_seen_ms > kOcclusionTimeMs) continue;
        for (size_t j = 0; j < detections.size(); ++j) {
            const auto& note = *detections[j];
            const auto dt = std::abs(track.note.hit_time_ms - note.hit_time_ms);
            const int dx = std::abs(track.note.hit_pos.x - note.hit_pos.x);
            const int descent = note.box.y - track.note.box.y;
            const auto gap = frame_time_ms - track.last_seen_ms;
            const bool clear_descent = dx <= 14 && descent >= 6 && 4 * descent >= gap;
            // A clear continuation can survive an outlier in predicted hit time.
            const int time_limit = clear_descent ? 85 : kMaxHitTimeDifferenceMs;
            if (track.note.color != note.color || dt > time_limit ||
                dx > kMaxPositionDifference || descent < -5) {
                continue;
            }
            matches.push_back({i, j, 2 * dt + dx});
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
            track.note.hit_time_ms +=
                (note.hit_time_ms - track.note.hit_time_ms) / (track.count + 1);
            track.note.hit_pos.x += (note.hit_pos.x - track.note.hit_pos.x) / (track.count + 1);
            track.note.box = note.box;
            ++track.count;
        }
        track.note.hit_width = std::max(track.note.hit_width, note.hit_width);
        if (note.hold != HoldType::None) track.note.hold = note.hold;
        track.last_seen_ms = frame_time_ms;
        seen[match.track] = true;
        assigned[match.detection] = true;
    }

    for (size_t i = 0; i < detections.size(); ++i) {
        if (assigned[i]) continue;
        const auto& note = *detections[i];
        // Lower detections can extend a track, but hit effects there must not
        // open a new track.
        if (note.box.y + note.box.height / 2 >= entry_lower_y_) continue;
        const bool fragment = std::any_of(tracks_.begin(), tracks_.end(),
                                          [&](const Track& track) {
            // A wide note can break into several narrower contours later in
            // its descent. Keep later, independently timed notes eligible.
            return track.submitted &&
                   std::abs(track.note.hit_time_ms - note.hit_time_ms) <= 28 &&
                   note.box.y + 5 >= track.note.box.y &&
                   4 * note.hit_width <= 3 * track.note.hit_width &&
                   2 * std::abs(track.note.hit_pos.x - note.hit_pos.x) +
                           note.hit_width <= track.note.hit_width + 24 &&
                   (track.note.color == note.color ||
                    frame_time_ms >= track.note.hit_time_ms + hit_delay_ms);
        });
        if (!fragment) tracks_.push_back({note, frame_time_ms});
    }

    std::vector<Note> ready;
    for (auto& track : tracks_) {
        if (track.submitted) continue;
        const int early_ms = track.note.IsHoldEnd() || track.note.color == NoteColor::Green ||
                             track.note.color == NoteColor::Yellow
                                 ? kHoldDelayMs : 0;
        const auto deadline = track.note.hit_time_ms + hit_delay_ms + early_ms;
        if (track.count >= 2 || deadline <= frame_time_ms + poll_interval_ms ||
            frame_time_ms - track.last_seen_ms >= kOcclusionTimeMs) {
            ready.push_back(track.note);
            track.submitted = true;
        }
    }
    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                                 [frame_time_ms](const Track& track) {
        return frame_time_ms - track.last_seen_ms > kOcclusionTimeMs;
    }), tracks_.end());
    return ready;
}

} // namespace psh

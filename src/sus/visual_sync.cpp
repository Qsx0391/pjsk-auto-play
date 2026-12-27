#include "sus/visual_sync.h"

#include <algorithm>
#include <cmath>

namespace psh {
namespace {
namespace MMW = MikuMikuWorld;
using namespace std::chrono_literals;

constexpr auto kMatchWindow = 60ms;
constexpr auto kFrameAgreement = 35ms;
constexpr auto kStep = 3ms;
constexpr auto kDeadZone = 5ms;
constexpr size_t kWindow = 5;
constexpr auto kSlipWindow = 500ms;
constexpr auto kSlipAgreement = 20ms;
constexpr size_t kSightings = 8;
constexpr int kSlipVotes = 5;
constexpr int kSlipLead = 2;
} // namespace

SusVisualSync::SusVisualSync(const MMW::Score& score, HorizontalSegment hit_line)
    : score_(score), line_(hit_line) {
    for (const auto& speed : score.hiSpeedChanges)
        speeds_.push_back({SusTickOffset(score, speed.tick), speed.speed});

    for (const auto& [id, note] : score.notes) {
        if (note.tick < 0 || note.getType() == MMW::NoteType::HoldMid) continue;
        // A hidden start still has a ribbon. Its leading edge belongs to its
        // own tick, not to the first later sustain/release requirement.
        if (edge_tick_ < 0 || note.tick < edge_tick_) edge_tick_ = note.tick;
        const bool tap = note.getType() == MMW::NoteType::Tap;
        if (!tap) {
            const bool head = note.getType() == MMW::NoteType::Hold;
            const auto& hold = score.holdNotes.at(head ? id : note.parentID);
            if (hold.isGuide() ||
                (head ? hold.startType : hold.endType) != MMW::HoldNoteType::Normal)
                continue;
        }
        const auto color = note.critical ? NoteColor::Yellow
                         : note.isFlick() ? NoteColor::Red
                         : !tap || note.friction ? NoteColor::Green : NoteColor::Blue;
        anchors_.push_back({note.tick, SusTickOffset(score, note.tick),
                            note.lane + note.width * 0.5, note.width, color,
                            note.friction, note.isFlick(), std::nullopt});
    }
    if (edge_tick_ >= 0) edge_offset_ = SusTickOffset(score, edge_tick_);
    std::stable_sort(anchors_.begin(), anchors_.end(), [](const Anchor& a, const Anchor& b) {
        return a.tick < b.tick;
    });
}

bool SusVisualSync::TryTrackStart(TimePoint capture, Milliseconds nominal,
                                  Milliseconds first_press, Milliseconds dispatch_lead) {
    if (origin_ || edge_tick_ < 0) return false;
    // A guide can start long before the first key. Keep its timing as a
    // backup, giving real note detections priority until dispatch is due.
    if (fallback_origin_) {
        if (*fallback_origin_ + first_press > capture + dispatch_lead) return false;
        origin_ = fallback_origin_;
        return true;
    }
    if (nominal <= 0ms) return false;
    const auto delay = std::chrono::round<Milliseconds>(
        EstimateSusHitDelay(score_, edge_tick_, nominal));
    const auto prediction = capture + delay;
    // Scene transitions can change a few pixels right at the judgment line.
    // Require an approach observed from higher up, not just a flash there.
    const bool moving = edge_prediction_ && edge_nominal_ >= 40ms && nominal < edge_nominal_ &&
                        std::chrono::abs(prediction - *edge_prediction_) <= kFrameAgreement;
    edge_prediction_ = prediction;
    edge_nominal_ = nominal;
    if (!moving || delay > std::max(80ms, dispatch_lead + edge_offset_ - first_press))
        return false;
    fallback_origin_ = prediction - edge_offset_;
    if (*fallback_origin_ + first_press > capture + dispatch_lead) return false;
    origin_ = fallback_origin_;
    return true;
}

bool SusVisualSync::Follow(const Note& note, std::vector<TimePoint> origins) {
    const int row = note.box.y + note.box.height / 2;
    const auto seen = std::find_if(sightings_.begin(), sightings_.end(), [&](const Sighting& s) {
        return s.color == note.color && std::abs(s.x - note.hit_pos.x) <= line_.length / 24 &&
               std::chrono::abs(s.arrival - note.hit_time) <= kFrameAgreement;
    });
    if (seen == sightings_.end()) {
        if (sightings_.size() == kSightings) sightings_.pop_front();
        sightings_.push_back({note.color, note.hit_pos.x, note.hit_time, row, false, std::move(origins)});
        return false;
    }
    if (row <= seen->row) return false;
    const bool first = !seen->confirmed;
    *seen = {note.color, note.hit_pos.x, note.hit_time, row, true, std::move(origins)};
    return first;
}

// When the game stalls, every later note arrives late by the same amount. Look for
// the one origin that explains the recent notes when the current one no longer does.
std::optional<TimePoint> SusVisualSync::FindSlippedOrigin() const {
    const auto votes = [&](TimePoint origin) {
        return std::count_if(sightings_.begin(), sightings_.end(), [&](const Sighting& s) {
            return s.confirmed && std::any_of(s.origins.begin(), s.origins.end(), [&](TimePoint o) {
                return std::chrono::abs(o - origin) <= kSlipAgreement;
            });
        });
    };
    std::vector<TimePoint> candidates;
    for (const auto& s : sightings_)
        candidates.insert(candidates.end(), s.origins.begin(), s.origins.end());

    const auto best = *std::max_element(candidates.begin(), candidates.end(),
        [&](TimePoint a, TimePoint b) { return votes(a) < votes(b); });
    // The drift filter handles anything smaller.
    if (votes(best) < kSlipVotes ||
        std::chrono::abs(best - *origin_ - correction_) <= kFrameAgreement)
        return std::nullopt;
    // A repeating pattern fits several origins. Wait until one stands out.
    candidates.push_back(*origin_ + correction_);
    const bool ambiguous = std::any_of(candidates.begin(), candidates.end(), [&](TimePoint o) {
        return std::chrono::abs(o - best) > kFrameAgreement && votes(o) > votes(best) - kSlipLead;
    });
    return ambiguous ? std::nullopt : std::optional{best};
}

std::optional<SusVisualSync::Sample> SusVisualSync::Observe(
    TimePoint capture, const Observations& found) {
    if (anchors_.empty()) return std::nullopt;
    const auto elapsed = origin_ ? capture - *origin_ - correction_ : 0ms;
    // Seek only near the predicted arrival. At stops, reversals and extreme
    // scroll jumps the image cannot uniquely identify time: coast on SUS.
    auto next_speed = std::upper_bound(speeds_.begin(), speeds_.end(), elapsed,
        [](Milliseconds t, const Speed& s) { return t < s.offset; });
    const auto unsafe = [](const Speed& s) {
        return !std::isfinite(s.rate) || s.rate < 0.1 || s.rate > 8;
    };
    const auto rate = next_speed == speeds_.begin() ? 1.0 : std::prev(next_speed)->rate;
    if (origin_ && next_speed != speeds_.begin() && unsafe(*std::prev(next_speed)))
        return std::nullopt;
    const auto discontinuity = std::find_if(next_speed, speeds_.end(), unsafe);

    struct Match {
        Anchor* anchor;
        const Note* note;
        TimePoint origin;
        double cost;
    };
    std::vector<Match> matches;
    bool confirmed = false;
    for (const auto& group : found) {
        for (const auto& note : group.second) {
            const auto nominal = note.hit_time - capture;
            if (nominal <= 0ms) continue;
            auto first = anchors_.begin(), last = anchors_.end();
            if (origin_) {
                const auto expected = elapsed + nominal / rate;
                const bool constant = next_speed == speeds_.end() ||
                    expected + kSlipWindow < next_speed->offset;
                const auto low = constant ? expected - kSlipWindow : elapsed - kSlipWindow;
                const auto high = constant ? expected + kSlipWindow : elapsed + 4s;
                first = std::lower_bound(first, last, low,
                    [](const Anchor& a, auto t) { return a.offset < t; });
                last = std::upper_bound(first, last, high,
                    [](auto t, const Anchor& a) { return t < a.offset; });
            }
            const double lane = (note.hit_pos.x - line_.pos.x) * 12.0 / line_.length;
            const double width = note.hit_width * 12.0 / line_.length;
            std::vector<TimePoint> origins;
            for (auto it = first; it != last; ++it) {
                if (!origin_ && it->tick != anchors_.front().tick) break;
                if (origin_ && discontinuity != speeds_.end() && it->offset > discontinuity->offset)
                    break;
                if (it->color != note.color ||
                    it->friction != note.is_friction || (note.is_slide && !it->flick)) continue;
                const double dx = std::abs(it->lane - lane);
                const double dw = note.is_friction ? 0.0 : std::abs(it->width - width);
                if (dx > 0.5 || dw > 1.0) continue;
                // Correct each raw observation before combining different rows.
                const auto delay = std::chrono::round<Milliseconds>(
                    EstimateSusHitDelay(score_, it->tick, nominal));
                const auto estimate = capture + delay - it->offset;
                const auto error = origin_ ? std::chrono::abs(estimate - *origin_ - correction_) : 0ms;
                if (origin_ && error <= kSlipWindow) origins.push_back(estimate);
                if (error > kMatchWindow) continue;
                // Gold arrows may not be visible in the first frame.
                const auto penalty = note.is_slide == it->flick ? 0 : 12;
                matches.push_back({&*it, &note, estimate,
                    error.count() + 40 * dx + 12 * dw + penalty - (!origin_ ? note.box.y * 0.1 : 0)});
            }
            if (!origins.empty()) confirmed |= Follow(note, std::move(origins));
        }
    }
    if (confirmed) {
        if (const auto origin = FindSlippedOrigin()) {
            correction_ = *origin - *origin_;
            filtered_ms_ = static_cast<double>(correction_.count());
            history_.clear();
            last_tick_ = -1;
            return std::nullopt;
        }
    }

    std::sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) {
        return a.cost < b.cost;
    });
    std::vector<const Note*> seen;
    std::vector<Anchor*> assigned;
    int tick = -1;
    std::vector<TimePoint> estimates;
    for (const auto& m : matches) {
        auto& a = *m.anchor;
        if (std::find(seen.begin(), seen.end(), m.note) != seen.end() ||
            std::find(assigned.begin(), assigned.end(), &a) != assigned.end()) continue;
        seen.push_back(m.note);
        assigned.push_back(&a);
        // Keep already consumed notes in the competition so they don't
        // become a second vote for a nearby repeated key in the same lane.
        if (a.tick <= last_tick_) continue;
        const int row = m.note->box.y + m.note->box.height / 2;
        if (a.previous && std::chrono::abs(m.origin - *a.previous) <= kFrameAgreement) {
            if (row <= a.row) continue;
            if (tick < 0 || a.tick < tick) {
                tick = a.tick;
                estimates.clear();
            }
            if (a.tick == tick) estimates.push_back(*a.previous + (m.origin - *a.previous) / 2);
        }
        a.previous = m.origin;
        a.row = row;
    }
    if (estimates.empty()) return std::nullopt;
    // One vote per tick, even for chords and notes visible in many frames.
    std::sort(estimates.begin(), estimates.end());
    const auto estimate = estimates[estimates.size() / 2];
    last_tick_ = tick;
    if (!origin_) {
        origin_ = estimate;
        return Sample{tick, estimate, 0ms};
    }
    if (capture - last_sample_ > 2s) {
        history_.clear();
        filtered_ms_ = static_cast<double>(correction_.count());
    }
    last_sample_ = capture;
    const auto residual = estimate - *origin_;
    history_.push_back(residual);
    if (history_.size() > kWindow) history_.pop_front();
    if (history_.size() == kWindow) {
        auto sorted = history_;
        std::sort(sorted.begin(), sorted.end());
        // Frame quantization can bias several consecutive notes in one direction.
        // Smooth the median before applying the dead zone, not the touch timestamps.
        filtered_ms_ += 0.25 * (sorted[kWindow / 2].count() - filtered_ms_);
        const double drift = filtered_ms_ - correction_.count();
        if (std::abs(drift) > kDeadZone.count())
            correction_ += drift > 0 ? kStep : -kStep;
    }
    return Sample{tick, estimate, residual};
}

} // namespace psh

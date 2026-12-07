#include "score_touch.h"

#include "sus/hold_trajectory.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_set>

#include <MikuMikuWorld/ScoreConverter.h>
#include <MikuMikuWorld/Tempo.h>

namespace MMW = MikuMikuWorld;

namespace {
using namespace psh;
using namespace std::chrono_literals;

constexpr auto kMaxGuideFrictionGap = 1000ms;
constexpr auto kHoldStep = 300ms;

constexpr float kMaxLaneSpeed = 0.1f; // lane / ms

constexpr float kLaneCoverThreshold = 0.5f;

float lerp(float start, float end, float percentage) {
    return start + percentage * (end - start);
}

std::chrono::duration<float, std::milli> TicksToDuration(int ticks, int beat_ticks, float bpm) {
    return std::chrono::duration<float, std::milli>{
        static_cast<int64_t>(ticks) * 60 * 1000 / bpm / beat_ticks};
}

Milliseconds AccumulateTicks(int tick, int beat_ticks, std::vector<MMW::Tempo> bpms) {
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

NoteTouch NoteToTouch(const MMW::Note &note, const MMW::Score &score) {
    NoteTouch ret;
    ret.offset = AccumulateTicks(note.tick, 480, score.tempoChanges);
    ret.tick = note.tick;
    ret.lane = note.lane + note.width / 2.0;
    ret.friction = note.friction;
    ret.flick = note.flick;
    ret.half_width = note.width / 2.0f;
    return ret;
}

void AppendGuideHold(const HoldPath& guide,
                     const std::vector<NoteTouch>& notes,
                     const std::vector<int>& matched,
                     std::unordered_set<int>& used_note_indices,
                     std::vector<HoldTouch>& holds) {
    if (matched.size() < 2) {
        return;
    }

    HoldTouch hold;
    hold.start = notes[matched.front()];
    hold.end = notes[matched.back()];
    std::vector<Milliseconds> sample_times;
    auto prev_offset = hold.start.offset;
    for (std::size_t i = 1; i < matched.size(); ++i) {
        const auto offset = notes[matched[i]].offset;
        for (auto time = prev_offset + kHoldSampleInterval; time < offset;
             time += kHoldSampleInterval) {
            sample_times.push_back(time);
        }
        sample_times.push_back(offset);
        prev_offset = offset;
    }
    for (const auto& point : guide) {
        if (point.note.offset > hold.start.offset && point.note.offset < hold.end.offset) {
            sample_times.push_back(point.note.offset);
        }
    }
    std::sort(sample_times.begin(), sample_times.end());
    sample_times.erase(std::unique(sample_times.begin(), sample_times.end()), sample_times.end());
    for (const auto time : sample_times) {
        hold.steps.push_back({time, HoldLaneAt(guide, time)});
    }
    hold.end.lane = hold.steps.back().lane;
    hold.end.offset += 50ms;
    holds.push_back(std::move(hold));
    used_note_indices.insert(matched.begin(), matched.end());
}

void MergeGuideFriction(const HoldPath& guide,
                        const std::vector<NoteTouch>& notes,
                        std::unordered_set<int>& used_note_indices,
                        std::vector<HoldTouch>& holds) {
    const int first_tick = guide.front().note.tick;
    const int last_tick = guide.back().note.tick;
    const auto first = std::lower_bound(
        notes.begin(), notes.end(), first_tick,
        [](const NoteTouch& note, int tick) { return note.tick < tick; });
    std::vector<int> matched;
    for (auto it = first; it != notes.end() && it->tick <= last_tick; ++it) {
        const int index = static_cast<int>(it - notes.begin());
        const auto& note = *it;
        if (used_note_indices.count(index) || note.flick != MMW::FlickType::None ||
            (!note.friction && note.tick != first_tick) ||
            (!matched.empty() && note.offset <= notes[matched.back()].offset) ||
            std::abs(note.lane - HoldLaneAt(guide, note.offset)) > note.half_width) {
            continue;
        }
        if (!matched.empty() &&
            note.offset - notes[matched.back()].offset > kMaxGuideFrictionGap) {
            AppendGuideHold(guide, notes, matched, used_note_indices, holds);
            matched.clear();
        }
        matched.push_back(index);
    }
    AppendGuideHold(guide, notes, matched, used_note_indices, holds);
}

} // namespace

namespace psh {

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

ScoreTouch ScoreToTouch(const MMW::Score &score, std::vector<HoldTouch>* authored_holds) {
    ScoreTouch ret;
    std::unordered_set<int> hold_note_ids;
    std::vector<HoldPath> guides;
    std::vector<HoldPath> ordinary_paths;
    for (const auto &[id, hold] : score.holdNotes) {
        hold_note_ids.insert(hold.start.ID);
        hold_note_ids.insert(hold.end);
        for (const auto &step : hold.steps) {
            hold_note_ids.insert(step.ID);
        }
        HoldPath path;
        path.reserve(hold.steps.size() + 2);
        path.push_back({NoteToTouch(score.notes.at(hold.start.ID), score), hold.start.ease});
        for (const auto& step : hold.steps) {
            if (step.type != MMW::HoldStepType::Skip) {
                path.push_back({NoteToTouch(score.notes.at(step.ID), score), step.ease});
            }
        }
        path.push_back({NoteToTouch(score.notes.at(hold.end), score), MMW::EaseType::Linear});
        if (hold.isGuide()) {
            guides.push_back(std::move(path));
            continue;
        }

        ordinary_paths.push_back(std::move(path));
    }
    if (authored_holds) {
        authored_holds->clear();
        authored_holds->reserve(ordinary_paths.size());
        for (const auto& path : ordinary_paths) {
            authored_holds->push_back(SampleAuthoredHold(path));
        }
    }
    BuildOrdinaryHolds(ordinary_paths, ret.holds);

    std::vector<psh::NoteTouch> notes;
    for (const auto &[id, note] : score.notes) {
        if (hold_note_ids.find(id) == hold_note_ids.end()) {
            notes.push_back(NoteToTouch(note, score));
        }
    }

    std::stable_sort(notes.begin(), notes.end(),
              [](const NoteTouch &a, const NoteTouch &b) {
                  return a.tick < b.tick;
              });

    std::vector<psh::NoteTouch> filtered_notes;
    filtered_notes.reserve(notes.size());

    for (const auto &n : notes) {
        bool is_covered = false;

        if (n.friction && n.flick == MMW::FlickType::None) {
            for (const auto &h : ret.holds) {

                if (n.offset < h.start.offset ||
                    n.offset > h.end.offset) {
                    continue;
                }

                float hold_lane_at_t = -999.0f;
                const auto t = n.offset;

                auto prev_t = h.start.offset;
                float prev_l = h.start.lane;
                bool found_segment = false;

                for (const auto &step : h.steps) {
                    if (t <= step.offset) {
                        float duration = static_cast<float>((step.offset - prev_t).count());
                        if (duration > 0) {
                            float ratio = static_cast<float>((t - prev_t).count()) / duration;
                            hold_lane_at_t =
                                prev_l + ratio * (step.lane - prev_l);
                        } else {
                            hold_lane_at_t = step.lane;
                        }
                        found_segment = true;
                        break;
                    }
                    prev_t = step.offset;
                    prev_l = step.lane;
                }

                if (!found_segment) {
                    float duration = static_cast<float>((h.end.offset - prev_t).count());
                    if (duration > 0) {
                        float ratio = static_cast<float>((t - prev_t).count()) / duration;
                        hold_lane_at_t = prev_l + ratio * (h.end.lane - prev_l);
                    } else {
                        hold_lane_at_t = h.end.lane;
                    }
                }

                if (std::abs(n.lane - hold_lane_at_t) <= kLaneCoverThreshold) {
                    is_covered = true;
                    break;
                }
            }
        }

        if (!is_covered) {
            filtered_notes.push_back(n);
        }
    }
    notes = std::move(filtered_notes);

    std::unordered_set<int> used_note_indices;
    for (const auto& guide : guides) {
        MergeGuideFriction(guide, notes, used_note_indices, ret.holds);
    }

    for (int i = 0; i < notes.size(); ++i) {
        if (used_note_indices.find(i) != used_note_indices.end()) {
            continue;
        }

        NoteTouch &n = notes[i];
        if (n.flick != MMW::FlickType::None) {
            ret.notes.push_back(n);
            used_note_indices.insert(i);
            continue;
        }

        HoldTouch ht;
        ht.start = n;
        used_note_indices.insert(i);

        NoteTouch *prev = &n;
        bool chain_found = false;

        for (int j = i + 1; j < notes.size(); ++j) {
            if (used_note_indices.count(j)) {
                continue;
            }

            NoteTouch &curr = notes[j];
            if (curr.friction) {
                const auto delay = curr.offset - prev->offset;
                if (delay > kHoldStep) {
                    break;
                }

                if (delay > 0ms &&
                    std::abs(curr.lane - prev->lane) / static_cast<float>(delay.count()) <=
                        kMaxLaneSpeed) {
                    for (auto t = kHoldSampleInterval; t < delay; t += kHoldSampleInterval) {
                        float ratio = t.count() / static_cast<float>(delay.count());
                        float interpolated_lane =
                            lerp(prev->lane, curr.lane, ratio);
                        ht.steps.push_back(
                            {prev->offset + t, interpolated_lane});
                    }

                    ht.steps.push_back({curr.offset, curr.lane});

                    prev = &curr;
                    used_note_indices.insert(j);
                    chain_found = true;

                    if (curr.flick != MMW::FlickType::None) {
                        break;
                    }
                }
            }
        }

        if (chain_found) {
            ht.end = *prev;
            ht.end.offset += 50ms;
            ret.holds.push_back(std::move(ht));
        } else {
            ret.notes.push_back(n);
        }
    }

    return ret;
}

} // namespace psh

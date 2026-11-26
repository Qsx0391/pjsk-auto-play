#include "score_touch.h"

#include <functional>
#include <unordered_set>
#include <algorithm>

#include "player/auto_play_constant.h"

namespace MMW = MikuMikuWorld;

namespace {
using namespace psh;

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

float TicksToMs(int ticks, int beat_ticks, float bpm) {
    return static_cast<int64_t>(ticks) * 60 * 1000 / bpm / beat_ticks;
}

int AccumulateTicks(int tick, int beat_ticks, std::vector<MMW::Tempo> bpms) {
    float total = 0;
    int acc_ticks = 0;
    int last_bpm = 0;
    for (int i = 0; i < bpms.size() - 1; ++i) {
        last_bpm = i;
        int ticks = bpms[i + 1].tick - bpms[i].tick;
        if (acc_ticks + ticks >= tick) break;

        acc_ticks += ticks;
        total +=
            TicksToMs(bpms[i + 1].tick - bpms[i].tick, beat_ticks, bpms[i].bpm);
        last_bpm = i + 1;
    }
    total +=
        TicksToMs(tick - bpms[last_bpm].tick, beat_ticks, bpms[last_bpm].bpm);
    return static_cast<int>(total);
}

NoteTouch NoteToTouch(const MMW::Note &note, const MMW::Score &score) {
    NoteTouch ret;
    ret.delay_ms = AccumulateTicks(note.tick, 480, score.tempoChanges);
    ret.lane = note.lane + note.width / 2.0;
    ret.friction = note.friction;
    ret.flick = note.flick;
    return ret;
}

void InterpolateHoldStep(std::vector<HoldStepTouch> &hold_steps, int begin_ms,
                         int begin_lane, int end_ms, int end_lane,
                         MMW::EaseType ease_type) {
    auto ease_func = getEaseFunction(ease_type);
    int duration = end_ms - begin_ms;
    for (int i = 0; i <= duration; i += 10) {
        if (hold_steps.empty() ||
            hold_steps.back().delay_ms < begin_ms + i - 10) {
            hold_steps.push_back(HoldStepTouch{
                begin_ms + i,
                ease_func(begin_lane, end_lane, i / (float)duration)});
        }
    }
}

} // namespace

namespace psh {

ScoreTouch ScoreToTouch(const MMW::Score &score) {
    ScoreTouch ret;
    std::unordered_set<int> hold_note_ids;
    for (const auto &[id, hold] : score.holdNotes) {
        HoldTouch ht;
        ht.start = NoteToTouch(score.notes.at(hold.start.ID), score);
        ht.end = NoteToTouch(score.notes.at(hold.end), score);
        hold_note_ids.insert(hold.start.ID);
        hold_note_ids.insert(hold.end);

        int prev_ms = ht.start.delay_ms;
        float prev_lane = ht.start.lane;
        MMW::EaseType prev_ease = hold.start.ease;
        for (const auto &step : hold.steps) {
            hold_note_ids.insert(step.ID);
            const auto &note = score.notes.at(step.ID);
            int curr_ms = AccumulateTicks(note.tick, 480, score.tempoChanges);
            float curr_lane = note.lane + note.width / 2.0;

            if (step.type != MMW::HoldStepType::Skip) {
                InterpolateHoldStep(ht.steps, prev_ms, prev_lane, curr_ms,
                                    curr_lane, prev_ease);
                prev_ms = curr_ms;
                prev_lane = curr_lane;
                prev_ease = step.ease;
            }
        }
        InterpolateHoldStep(ht.steps, prev_ms, prev_lane, ht.end.delay_ms,
                            ht.end.lane, prev_ease);
        ret.holds.push_back(std::move(ht));
    }

    std::vector<psh::NoteTouch> notes;
    for (const auto &[id, note] : score.notes) {
        if (hold_note_ids.find(id) == hold_note_ids.end()) {
            notes.push_back(NoteToTouch(note, score));
        }
    }

    std::sort(notes.begin(), notes.end(),
              [](const NoteTouch &a, const NoteTouch &b) {
                  return a.delay_ms < b.delay_ms;
              });

    std::vector<psh::NoteTouch> filtered_notes;
    filtered_notes.reserve(notes.size());

    for (const auto &n : notes) {
        bool is_covered = false;

        if (n.friction && n.flick == MMW::FlickType::None) {
            for (const auto &h : ret.holds) {

                if (n.delay_ms < h.start.delay_ms ||
                    n.delay_ms > h.end.delay_ms) {
                    continue;
                }

                float hold_lane_at_t = -999.0f;
                int t = n.delay_ms;

                int prev_t = h.start.delay_ms;
                float prev_l = h.start.lane;
                bool found_segment = false;

                for (const auto &step : h.steps) {
                    if (t <= step.delay_ms) {
                        float duration = (float)(step.delay_ms - prev_t);
                        if (duration > 0) {
                            float ratio = (float)(t - prev_t) / duration;
                            hold_lane_at_t =
                                prev_l + ratio * (step.lane - prev_l);
                        } else {
                            hold_lane_at_t = step.lane;
                        }
                        found_segment = true;
                        break;
                    }
                    prev_t = step.delay_ms;
                    prev_l = step.lane;
                }

                if (!found_segment) {
                    float duration = (float)(h.end.delay_ms - prev_t);
                    if (duration > 0) {
                        float ratio = (float)(t - prev_t) / duration;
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
                int delay_ms = curr.delay_ms - prev->delay_ms;
                if (delay_ms > kHoldStepMs) {
                    break;
                }

                if (delay_ms > 0 &&
                    std::abs(curr.lane - prev->lane) / (float)delay_ms <=
                        kMaxLaneSpeed) {
                    for (int t = 10; t < delay_ms; t += 10) {
                        float ratio = t / (float)delay_ms;
                        float interpolated_lane =
                            lerp(prev->lane, curr.lane, ratio);
                        ht.steps.push_back(
                            {prev->delay_ms + t, interpolated_lane});
                    }

                    ht.steps.push_back({curr.delay_ms, curr.lane});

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
            ht.end.delay_ms += 50;
            ret.holds.push_back(std::move(ht));
        } else {
            ret.notes.push_back(n);
        }
    }

    return ret;
}

} // namespace psh
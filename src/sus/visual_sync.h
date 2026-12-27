#pragma once

#include "player/note_finder.h"
#include "sus/score_touch.h"

#include <deque>
#include <optional>
#include <vector>

namespace psh {

// Estimates the chart clock, independently of the device's input latency.
class SusVisualSync {
public:
    using Observations = std::vector<std::pair<NoteColor, std::vector<Note>>>;
    struct Sample {
        int tick;
        TimePoint origin;
        Milliseconds residual;
    };

    SusVisualSync(const MikuMikuWorld::Score& score, HorizontalSegment hit_line);
    std::optional<Sample> Observe(TimePoint capture, const Observations& found);
    // Call after Observe while waiting for the first press. Zero means no edge.
    bool TryTrackStart(TimePoint capture, Milliseconds nominal, Milliseconds first_press,
                       Milliseconds dispatch_lead);
    std::optional<TimePoint> Origin() const { return origin_; }
    Milliseconds Correction() const { return correction_; }

private:
    struct Anchor {
        int tick;
        Milliseconds offset;
        double lane;
        int width;
        NoteColor color;
        bool friction;
        bool flick;
        std::optional<TimePoint> previous;
        int row = 0;
    };
    struct Speed {
        Milliseconds offset;
        double rate;
    };
    // A note followed down the track, with every chart origin that would explain it.
    struct Sighting {
        NoteColor color;
        int x;
        TimePoint arrival;
        int row;
        bool confirmed;
        std::vector<TimePoint> origins;
    };
    bool Follow(const Note& note, std::vector<TimePoint> origins);
    std::optional<TimePoint> FindSlippedOrigin() const;
    const MikuMikuWorld::Score& score_;
    HorizontalSegment line_;
    std::vector<Anchor> anchors_;
    std::vector<Speed> speeds_;
    int edge_tick_ = -1;
    Milliseconds edge_offset_{};
    std::optional<TimePoint> edge_prediction_;
    std::optional<TimePoint> fallback_origin_;
    Milliseconds edge_nominal_{};
    int last_tick_ = -1;
    std::optional<TimePoint> origin_;
    Milliseconds correction_{};
    std::deque<Milliseconds> history_;
    double filtered_ms_ = 0;
    TimePoint last_sample_{};
    std::deque<Sighting> sightings_;
};

} // namespace psh

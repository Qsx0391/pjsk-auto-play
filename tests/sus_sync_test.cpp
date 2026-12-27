#include "sus/visual_sync.h"

#include <iostream>
#include <stdexcept>

namespace {
using namespace psh;
using namespace std::chrono_literals;
namespace MMW = MikuMikuWorld;

const HorizontalSegment line{{0, 570}, 1200};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

MMW::Score Chart() {
    MMW::Score score;
    score.tempoChanges = {{0, 120}};
    score.notes.emplace(1, MMW::Note(MMW::NoteType::Tap, 480, 2, 2));
    return score;
}

void AddRibbon(MMW::Score& score, MMW::HoldNoteType type) {
    score.notes.emplace(2, MMW::Note(MMW::NoteType::Hold, 0, 2, 2));
    score.notes.emplace(3, MMW::Note(MMW::NoteType::HoldEnd, 960, 2, 2));
    score.notes.at(3).parentID = 2;
    auto& hold = score.holdNotes[2];
    hold.start.ID = 2;
    hold.end = 3;
    hold.startType = hold.endType = type;
}

auto FrameAt(SusVisualSync& sync, Milliseconds capture, Milliseconds nominal,
             int row, int x = 300, NoteColor color = NoteColor::Blue) {
    Note n{};
    n.hit_time = TimePoint{capture + nominal};
    n.hit_pos = {x, 570};
    n.hit_width = 185;
    n.color = color;
    n.box = {0, row, 25, 6};
    return sync.Observe(TimePoint{capture}, {{color, {n}}});
}

void TestOpening() {
    auto score = Chart();
    AddRibbon(score, MMW::HoldNoteType::Guide);
    SusVisualSync sync(score, line);
    Check(!sync.TryTrackStart(TimePoint{0ms}, 10ms, 500ms, 114ms), "flash");
    Check(!sync.TryTrackStart(TimePoint{16ms}, 5ms, 500ms, 114ms), "near-line flash");
    Check(!sync.TryTrackStart(TimePoint{900ms}, 100ms, 500ms, 114ms), "guide onset");
    Check(!sync.TryTrackStart(TimePoint{930ms}, 70ms, 500ms, 114ms), "guide before tap");
    FrameAt(sync, 950ms, 50ms, 100, 300, NoteColor::Green);
    FrameAt(sync, 970ms, 30ms, 110, 300, NoteColor::Green);
    FrameAt(sync, 1100ms, 200ms, 100, 700);
    FrameAt(sync, 1120ms, 180ms, 110, 700);
    Check(!sync.Origin(), "guide and wrong lane must not lock");
    FrameAt(sync, 1210ms, 300ms, 100);
    FrameAt(sync, 1220ms, 290ms, 100);
    Check(!sync.Origin(), "duplicate row");
    FrameAt(sync, 1230ms, 280ms, 110);
    Check(sync.Origin() == TimePoint{1010ms}, "tap takes precedence over guide");
}

void TestHiddenStart() {
    auto score = Chart();
    AddRibbon(score, MMW::HoldNoteType::Hidden);
    SusVisualSync sync(score, line);
    Check(!sync.TryTrackStart(TimePoint{870ms}, 130ms, 0ms, 114ms), "early edge");
    Check(sync.TryTrackStart(TimePoint{890ms}, 110ms, 0ms, 114ms), "hidden edge");
    Check(sync.Origin() == TimePoint{1000ms}, "hidden head uses its own tick");
}

void TestSpeed() {
    auto score = Chart();
    // The last 100 ms before the note is at double speed.
    score.hiSpeedChanges = {{0, 1}, {384, 2}};
    SusVisualSync sync(score, line);
    FrameAt(sync, 1200ms, 400ms, 100);
    FrameAt(sync, 1220ms, 380ms, 120);
    Check(sync.Origin() == TimePoint{1000ms}, "speed change during descent");
}

void TestDrift(int direction) {
    auto score = Chart();
    for (int i = 2; i <= 20; ++i)
        score.notes.emplace(i, MMW::Note(MMW::NoteType::Tap, i * 480, 2, 2));
    score.hiSpeedChanges = {{18 * 480, 0}, {20 * 480, 1}};
    SusVisualSync sync(score, line);
    FrameAt(sync, 1200ms, 300ms, 100);
    FrameAt(sync, 1220ms, 280ms, 110);
    for (int i = 2; i <= 19; ++i) {
        const auto capture = 700ms + i * 500ms + direction * 30ms;
        FrameAt(sync, capture, 300ms, 100);
        const auto sample = FrameAt(sync, capture + 20ms, 280ms, 110);
        Check(sample.has_value() == (i < 19), "stop must suppress observations");
        Check(!FrameAt(sync, capture + 40ms, 260ms, 120), "one vote per tick");
        if (i < 6) Check(sync.Correction() == 0ms, "incomplete window");
        if (i == 6) Check(sync.Correction() == direction * 3ms, "bounded step");
    }
    Check(sync.Correction() == direction * 27ms, "drift correction and dead zone");
}

void TestSlip(Milliseconds slip, bool repeating) {
    auto score = Chart();
    const auto lane = [&](int i) { return repeating ? 2 : i * i % 11; };
    for (int i = 2; i <= 20; ++i)
        score.notes.emplace(i, MMW::Note(MMW::NoteType::Tap, 240 + i * 240, lane(i), 2));
    SusVisualSync sync(score, line);
    FrameAt(sync, 1200ms, 300ms, 100);
    FrameAt(sync, 1220ms, 280ms, 110);
    for (int i = 2; i <= 20; ++i) {
        const auto capture = 950ms + i * 250ms + (i > 8 ? slip : 0ms);
        const int x = (lane(i) + 1) * 100;
        FrameAt(sync, capture, 300ms, 100, x);
        FrameAt(sync, capture + 20ms, 280ms, 110, x);
        if (i == 8) Check(sync.Correction() == 0ms, "no slip yet");
    }
    Check(sync.Correction() == (repeating ? 0ms : slip), "slip recovery");
}
} // namespace

int main() {
    try {
        TestOpening();
        TestHiddenStart();
        TestSpeed();
        TestDrift(1);
        TestDrift(-1);
        TestSlip(150ms, false);
        TestSlip(-150ms, false);
        TestSlip(125ms, true);
        std::cout << "SUS visual sync checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

#pragma once

#ifndef PSH_PLAYER_NOTE_SAMPLE_H_
#define PSH_PLAYER_NOTE_SAMPLE_H_

#include "player/note_finder.h"

#include <vector>

namespace psh {

class NoteTracker {
public:
    explicit NoteTracker(int entry_lower_y) : entry_lower_y_(entry_lower_y) {}

    std::vector<Note> Update(
        TimePoint frame_time,
        const std::vector<std::pair<NoteColor, std::vector<Note>>>& observations,
        Milliseconds poll_interval, Milliseconds press_lead);

private:
    struct Track {
        Note note;
        TimePoint last_seen;
        int count = 1;
        bool submitted = false;
    };

    int entry_lower_y_;
    std::vector<Track> tracks_;
};

} // namespace psh

#endif // !PSH_PLAYER_NOTE_SAMPLE_H_

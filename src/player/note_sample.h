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
        int64_t frame_time_ms,
        const std::vector<std::pair<NoteColor, std::vector<Note>>>& observations,
        int hit_delay_ms, int poll_interval_ms);

private:
    struct Track {
        Note note;
        int64_t last_seen_ms;
        int count = 1;
        bool submitted = false;
    };

    int entry_lower_y_;
    std::vector<Track> tracks_;
};

} // namespace psh

#endif // !PSH_PLAYER_NOTE_SAMPLE_H_

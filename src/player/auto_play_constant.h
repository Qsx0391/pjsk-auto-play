#pragma once

#ifndef PSH_PLAYER_AUTO_PLAY_CONSTANT_H_
#define PSH_PLAYER_AUTO_PLAY_CONSTANT_H_

#include "common/time_utils.h"

#include <array>
#include <cstdint>
#include <vector>

#include <qstring.h>
#include <opencv2/opencv.hpp>

namespace psh {

enum class NoteColor { Blue, Green, Red, Yellow, Count };

enum class HoldType { None, HoldBegin, HoldEnd, Count };

enum class SongStatus { kUnplayed, kClear, kFullCombo, kAllPerfect, Count };

enum class SongDifficulty { kEasy, kNormal, kHard, kExpert, kMaster, kAppend, Count };

inline constexpr Milliseconds kTouchSampleInterval{5};
inline constexpr Milliseconds kSlideDuration{30};
inline constexpr Milliseconds kTapDuration{30};
inline constexpr Milliseconds kDisplayDelay{1000 / 60};

inline const QString& DifficultyName(SongDifficulty difficulty) {
    static const std::array<QString, static_cast<int>(SongDifficulty::Count)> names = {
        "easy", "normal", "hard", "expert", "master", "append"
    };
    return names.at(static_cast<std::size_t>(difficulty));
}

} // namespace psh

#endif // !PSH_PLAYER_AUTO_PLAY_CONSTANT_H_

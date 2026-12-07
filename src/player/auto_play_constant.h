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

enum class HoldColor { Green, Yellow, Count };

enum class HoldType { None, HoldBegin, HoldEnd, Count };

enum class SongStatus { kUnplayed, kClear, kFullCombo, kAllPerfect, Count };

enum class SongDifficulty { kEasy, kNormal, kHard, kExpert, kMaster, kAppend, Count };

// clang-format off

constexpr Milliseconds kSlideDelay{-20};
constexpr Milliseconds kHoldEndSlideDelay{-40};
constexpr Milliseconds kHoldDelay{-60};

constexpr Milliseconds kDisplayDelay{1000 / 60};

inline const std::array<QString, static_cast<int>(SongDifficulty::Count)> kDifficultyStrs = {
	"easy", "normal", "hard", "expert", "master", "append"
};

inline const std::string kWindowName = "Screen Show";

// clang-format on

} // namespace psh

#endif // !PSH_PLAYER_AUTO_PLAY_CONSTANT_H_

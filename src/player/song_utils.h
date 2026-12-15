#pragma once

#ifndef PSH_PLAYER_SONG_UTILS_H_
#define PSH_PLAYER_SONG_UTILS_H_

#include <array>
#include <vector>
#include <optional>

#include <QHash>
#include <QString>
#include <opencv2/opencv.hpp>

#include "common/song_level.h"
#include "player/auto_play_constant.h"
#include "scene/scenes.h"

namespace psh {

cv::Mat GetSongNameImg(const cv::Mat& img, const Scene::Area& area);

std::vector<SongStatus> FindMultiSongStatus(const cv::Mat& img);

using MultiSongLevels = std::array<std::optional<SongLevel>, static_cast<int>(SongDifficulty::Count)>;
// Indexed by SongDifficulty. Missing or unreadable levels are nullopt.
MultiSongLevels ReadMultiSongLevels(const cv::Mat& img);
// Keyed by kDifficultyStrs.
MultiSongLevels LevelsFromMap(const QHash<QString, SongLevel>& levels);

inline constexpr std::array kMultiDifficultyButtons{
    SceneItem::Easy, SceneItem::Normal, SceneItem::Hard,
    SceneItem::Expert, SceneItem::Master,
};

std::optional<SongDifficulty> SelectMultiDifficultyByLevel(
    const MultiSongLevels& levels, int max_level);

SongDifficulty SelectMultiDifficulty(const cv::Mat& img,
                                     SongDifficulty max_diff);

std::optional<SongDifficulty> FindSoloDifficulty(const cv::Mat& img);

} // namespace psh

#endif // !PSH_PLAYER_SONG_UTILS_H_

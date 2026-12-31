#pragma once

#ifndef PSH_PLAYER_SONG_UTILS_H_
#define PSH_PLAYER_SONG_UTILS_H_

#include <optional>

#include <QHash>
#include <QString>
#include <opencv2/opencv.hpp>

#include "player/difficulty_selection.h"
#include "scene/scenes.h"

namespace psh {

cv::Mat GetSongNameImg(const cv::Mat& img, const Scene::Area& area);
cv::Mat GetJacketImg(const cv::Mat& img, const Scene::Area& area);

MultiSongLevels ReadMultiSongLevels(const cv::Mat& img, const Scene& scene);
MultiSongLevels LevelsFromMap(const QHash<QString, SongLevel>& levels);

MultiDifficulty SelectMultiDifficulty(const DifficultySelection& selection,
                                      const cv::Mat& image, const Scene& scene,
                                      const MultiSongLevels& levels);

std::optional<SongDifficulty> FindSoloDifficulty(const cv::Mat& img);

} // namespace psh

#endif // !PSH_PLAYER_SONG_UTILS_H_

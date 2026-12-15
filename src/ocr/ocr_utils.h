#pragma once

#ifndef PSH_OCR_UTILS_H_
#define PSH_OCR_UTILS_H_

#include <optional>
#include <vector>

#include <opencv2/opencv.hpp>
#include <QString>

#include "common/song_level.h"

namespace psh {

cv::Mat PreprocessWhiteTextForOCR(const cv::Mat& image);
QString RecognizeJapaneseTextLine(const cv::Mat& image);

QString ExtractSongNameFromImage(const cv::Mat& image);
std::vector<std::optional<SongLevel>> ExtractSongLevelsFromImages(const std::vector<cv::Mat>& images);

} // namespace psh

#endif // !PSH_OCR_UTILS_H_

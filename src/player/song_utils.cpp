#include "player/song_utils.h"

#include <algorithm>
#include <array>
#include <type_traits>
#include <vector>

#include <spdlog/spdlog.h>

#include "scene/scenes.h"
#include "common/cv_utils.h"
#include "ocr/ocr_utils.h"

namespace psh {
namespace {

constexpr double kSongNameScale = 2.0;

const std::array<cv::Vec3b, static_cast<int>(SongDifficulty::Count)> kDifficultyColors = {
	cv::Vec3b{119, 221,  17}, // Easy
	cv::Vec3b{255, 204,  51}, // Normal
	cv::Vec3b{  0, 204, 255}, // Hard
	cv::Vec3b{119,  68, 255}, // Expert
	cv::Vec3b{255,  51, 204}, // Master
	cv::Vec3b{247, 130, 235}  // Append
};

const std::array<cv::Vec3b, static_cast<int>(SongStatus::Count)> kSongStatusColors = {
	cv::Vec3b{102,  68,  68}, // Unplayed
	cv::Vec3b{113, 226, 254}, // Clear
	cv::Vec3b{251, 170, 255}, // Full Combo
	cv::Vec3b{206, 204,  19}  // All Perfect
};

bool HasDifficultyBadge(const cv::Mat& image, cv::Point center, const cv::Vec3b& color) {
    // Sample the upper rim and compare hue so the selected badge can be lighter.
    const cv::Rect rim(center.x - 3, center.y - 36, 7, 11);
    if ((rim & cv::Rect(0, 0, image.cols, image.rows)) != rim) {
        return false;
    }

    cv::Mat hsv, expected_hsv;
    cv::cvtColor(image(rim), hsv, cv::COLOR_BGR2HSV);
    cv::cvtColor(cv::Mat(1, 1, CV_8UC3, cv::Scalar(color[0], color[1], color[2])),
                 expected_hsv, cv::COLOR_BGR2HSV);
    const int expected_hue = expected_hsv.at<cv::Vec3b>(0, 0)[0];
    int matches = 0;
    for (const auto& pixel : cv::Mat_<cv::Vec3b>(hsv)) {
        const int hue_delta = std::abs(pixel[0] - expected_hue);
        if (std::min(hue_delta, 180 - hue_delta) <= 5 && pixel[1] >= 55 && pixel[2] >= 150) {
            ++matches;
        }
    }
    return matches >= 5;
}

cv::Mat PrepareLevelImage(const cv::Mat& image, cv::Point center) {
    // Stay inside the badge rim while leaving room for the level and its suffix.
    const cv::Rect digits(center.x - 24, center.y - 17, 48, 34);
    if ((digits & cv::Rect(0, 0, image.cols, image.rows)) != digits) {
        return {};
    }

    cv::Mat binary;
    cv::cvtColor(image(digits), binary, cv::COLOR_BGR2GRAY);
    cv::threshold(binary, binary, 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);
    // Tesseract expects dark text on a light background.
    const cv::Rect background(12, 0, 24, 3);
    if (cv::countNonZero(binary(background)) < background.area() / 2) {
        cv::bitwise_not(binary, binary);
    }
    cv::resize(binary, binary, cv::Size(), 3, 3, cv::INTER_LINEAR);
    cv::copyMakeBorder(binary, binary, 24, 24, 24, 24, cv::BORDER_CONSTANT, cv::Scalar(255));
    return binary;
}

} // namespace

cv::Mat GetSongNameImg(const cv::Mat& img, const Scene::Area& area) {
    std::vector<cv::Point2f> dstPts = {
        cv::Point2f(0, 0), cv::Point2f(area.width - 1, 0),
        cv::Point2f(area.width - 1, area.height - 1),
        cv::Point2f(0, area.height - 1)};

    cv::Mat Minv;
    cv::invert(area.M, Minv);
    std::vector<cv::Point2f> srcPts;
    cv::perspectiveTransform(dstPts, srcPts, Minv);

    cv::Rect roi =
        cv::boundingRect(srcPts) & cv::Rect(0, 0, img.cols, img.rows);
    cv::Mat crop = img(roi).clone();

    cv::resize(crop, crop, cv::Size(), kSongNameScale, kSongNameScale,
               cv::INTER_CUBIC);

    std::vector<cv::Point2f> srcPts_cropped;
    for (auto& pt : srcPts) {
        srcPts_cropped.push_back((pt - cv::Point2f(roi.x, roi.y)) *
                                 kSongNameScale);
    }

    std::vector<cv::Point2f> dstPts_scaled;
    for (auto& pt : dstPts) {
        dstPts_scaled.push_back(pt * kSongNameScale);
    }

    cv::Mat M_cropped =
        cv::getPerspectiveTransform(srcPts_cropped, dstPts_scaled);

    cv::Mat warped;
    cv::warpPerspective(
        crop, warped, M_cropped,
        cv::Size(area.width * kSongNameScale, area.height * kSongNameScale),
        cv::INTER_LANCZOS4, cv::BORDER_REPLICATE);

    return warped;
}

cv::Mat GetJacketImg(const cv::Mat& img, const Scene::Area& area) {
    cv::Mat jacket;
    cv::warpPerspective(img, jacket, area.M, cv::Size(area.width, area.height));
    return jacket;
}

static MultiSongStatuses FindMultiSongStatus(const cv::Mat& img) {
    MultiSongStatuses res{};
    const auto scene = Scenes::GetScene(SceneId::MultiSongConfirm);
    for (std::size_t i = 0; i < res.size(); ++i) {
        cv::Point pos = scene->GetPoint(kMultiDifficulties[i].status);
        cv::Vec3b color = img.at<cv::Vec3b>(pos);

        auto best = std::min_element(
            kSongStatusColors.begin(), kSongStatusColors.end(),
            [&](const auto& a, const auto& b) {
                return cv::norm(color - a) < cv::norm(color - b);
            });

        res[i] = static_cast<SongStatus>(best - kSongStatusColors.begin());
    }
    return res;
}

MultiSongLevels ReadMultiSongLevels(const cv::Mat& img) {
    MultiSongLevels levels{};
    if (img.empty() || img.type() != CV_8UC3) {
        return levels;
    }
    const auto scene = Scenes::GetScene(SceneId::MultiSongConfirm);
    if (!scene->Check(img)) {
        return levels;
    }

    std::vector<cv::Mat> crops(kMultiDifficulties.size());
    bool has_crop = false;
    for (std::size_t i = 0; i < kMultiDifficulties.size(); ++i) {
        const auto center = scene->GetButton(kMultiDifficulties[i].button);
        if (HasDifficultyBadge(img, center, kDifficultyColors[i])) {
            crops[i] = PrepareLevelImage(img, center);
            has_crop |= !crops[i].empty();
        }
    }
    if (!has_crop) {
        return levels;
    }

    const auto recognized = ExtractSongLevelsFromImages(crops);
    std::copy(recognized.begin(), recognized.end(), levels.begin());
    return levels;
}

MultiSongLevels LevelsFromMap(const QHash<QString, SongLevel>& levels) {
    MultiSongLevels result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto level = levels.value(kMultiDifficulties[i].Name());
        if (level.number > 0) {
            result[i] = level;
        }
    }
    return result;
}

MultiDifficulty SelectMultiDifficulty(const DifficultySelection& selection,
                                      const cv::Mat& image, const MultiSongLevels& levels) {
    return std::visit([&](const auto& policy) -> MultiDifficulty {
        using T = std::decay_t<decltype(policy)>;
        if constexpr (std::is_same_v<T, FixedDifficulty>) {
            return MultiDifficultyFor(policy.difficulty);
        } else if constexpr (std::is_same_v<T, AutoDifficulty>) {
            const auto statuses = FindMultiSongStatus(image);
            QString status_str;
            for (const auto status : statuses)
                status_str += QString::number(static_cast<int>(status)) + " ";
            spdlog::info("Find song status: {}", status_str.toStdString());
            return SelectByStatus(statuses, policy.max_difficulty);
        } else {
            const auto index = SelectByLevel(levels, policy.level);
            if (!index) {
                spdlog::warn("No difficulty at or below level {}; using Hard", policy.level);
                return MultiDifficultyFor(SongDifficulty::kHard);
            }
            const auto& selected = kMultiDifficulties[*index];
            spdlog::info("Selected {} level {} (maximum {})", selected.Name().toStdString(),
                         levels[*index]->ToString().toStdString(), policy.level);
            return selected;
        }
    }, selection);
}

std::optional<SongDifficulty> FindSoloDifficulty(const cv::Mat& img) {
    const auto scene = Scenes::GetScene(SceneId::SoloSongConfirm);
    cv::Point pos = scene->GetPoint(SceneItem::Difficulty);

    cv::Vec3b color = img.at<cv::Vec3b>(pos);
    for (int j = 0; j < kDifficultyColors.size(); ++j) {
        if (ColorSimilar(color, kDifficultyColors[j])) {
            return static_cast<SongDifficulty>(j);
        }
    }
    spdlog::info("Cannot determine song difficulty by color {}, {}, {}",
                 color[0], color[1], color[2]);
    return std::nullopt;
}

} // namespace psh

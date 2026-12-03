#pragma once

#ifndef PSH_SCREEN_SCENES_H_
#define PSH_SCREEN_SCENES_H_

#include <QHash>
#include <QStringList>

#include <opencv2/opencv.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <vector>

#include "scene/scene_definition.h"

namespace psh {

class Scene {
public:
    enum class CheckMethod { Psnr, WhiteText, Ocr, Unknown };

    struct Area {
        std::vector<cv::Point2f> src_pts;  // 4 个原始角点，用于显示/编辑
        cv::Mat M;                          // 透视变换矩阵
        int width = 0;
        int height = 0;
    };

    Scene() = default;

    SceneId id = SceneId::Count;
    QString name;
    std::chrono::milliseconds stable_for{800};
    cv::Mat full_img;     // 完整截图（可能为空）
    cv::Rect check_rect;  // 识别区域
    CheckMethod check_method = CheckMethod::Psnr;
    QString check_text;  // OCR 结果中必须包含的文字

    QHash<QString, std::optional<cv::Point>> points;
    QHash<QString, std::optional<cv::Point>> btns;
    QHash<QString, std::optional<cv::Rect>> rects;
    QHash<QString, std::optional<Area>> areas;

    bool Check(const cv::Mat& img, double min_psnr = 35.0) const;
    cv::Point GetPoint(SceneItem item) const;
    cv::Point GetButton(SceneItem item) const;
    cv::Rect GetRect(SceneItem item) const;
    cv::Mat GetRect(const cv::Mat& img, SceneItem item) const;
    Area GetArea(SceneItem item) const;

    // 序列化到 <dirPath>/scene.json 与 <dirPath>/screen.png
    void SaveToDir(const QString& dirPath) const;

    // 由 4 个角点构造 Area（计算 M / width / height），写入 out
    static void BuildArea(const std::vector<cv::Point2f>& src_pts, Area& out);

private:
    friend class Scenes;

    double min_match_psnr_ = 35.0;
    cv::Mat check_img_;
    bool HasCheck() const;
    void RebuildCheck();
};

class Scenes {
public:
    static std::shared_ptr<const Scene> GetScene(SceneId id);
    static Scene GetSceneCopy(const QString& name);
    static QStringList GetSceneNames();
    static bool IsValidSceneName(const QString& name);
    static std::shared_ptr<const Scene> MatchScene(
        const std::vector<SceneId>& ids, const cv::Mat& img,
        std::optional<double> min_psnr = std::nullopt);
    static void Reload();
    static void SaveScene(const Scene& scene);
    static void DeleteScene(const QString& name);

    static QString GetScenesDir();

private:
    Scenes() { loadScenes(); }

    static Scenes& instance();
    static Scene ParseSceneDir(const QString& dirPath,
                               const QString& name, SceneId id);
    void loadScenes();

    mutable std::shared_mutex mutex_;
    QHash<QString, std::shared_ptr<const Scene>> scenes_;
};

} // namespace psh

#endif // !PSH_SCREEN_SCENES_H_

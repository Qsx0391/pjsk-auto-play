#pragma once

#ifndef PSH_SCREEN_EVENTS_H_
#define PSH_SCREEN_EVENTS_H_

#include <QHash>

#include <opencv2/opencv.hpp>

#include <memory>
#include <shared_mutex>
#include <vector>

#include "screen/scene_definition.h"

namespace psh {

class Event {
public:
    struct Area {
        std::vector<cv::Point2f> src_pts;  // 4 个原始角点，用于显示/编辑
        cv::Mat M;                          // 透视变换矩阵
        int width = 0;
        int height = 0;
    };

    Event() = default;

    SceneId id = SceneId::Count;
    cv::Mat full_img;     // 完整截图（可能为空）
    cv::Rect check_rect;  // 识别区域

    QHash<SceneItem, cv::Point> points;
    QHash<SceneItem, cv::Point> btns;
    QHash<SceneItem, cv::Rect> rects;
    QHash<SceneItem, Area> areas;

    bool Check(const cv::Mat& img, double min_psnr = 35.0) const;
    cv::Point GetPoint(SceneItem item) const;
    cv::Point GetButton(SceneItem item) const;
    cv::Mat GetRect(const cv::Mat& img, SceneItem item) const;
    Area GetArea(SceneItem item) const;

    // 序列化到 <dirPath>/event.json 与 <dirPath>/screen.png
    void SaveToDir(const QString& dirPath) const;

    // 由 4 个角点构造 Area（计算 M / width / height），写入 out
    static void BuildArea(const std::vector<cv::Point2f>& src_pts, Area& out);

private:
    friend class Events;

    cv::Mat check_img_;
    void RebuildCheck();  // 从 full_img + check_rect 派生 check_img_
};

class Events {
public:
    static std::shared_ptr<const Event> GetEvent(SceneId id);
    static Event GetEventCopy(SceneId id);
    static std::shared_ptr<const Event> MatchEvent(
        const std::vector<SceneId>& ids, const cv::Mat& img,
        double min_psnr = 35.0);
    static void Reload();
    static void SaveEvent(const Event& ev);

    static QString GetEventsDir();

private:
    Events() { loadEvents(); }

    static Events& instance();
    static Event ParseEventDir(const QString& dirPath,
                               const SceneDefinition& definition);
    void loadEvents();

    mutable std::shared_mutex mutex_;
    QHash<SceneId, std::shared_ptr<const Event>> events_;
};

} // namespace psh

#endif // !PSH_SCREEN_EVENTS_H_

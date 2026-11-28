#pragma once

#ifndef PSH_SCREEN_ENENTS_H_
#define PSH_SCREEN_ENENTS_H_

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDebug>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QResource>

#include <opencv2/opencv.hpp>

#include <shared_mutex>
#include <vector>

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

    QString name;
    cv::Mat full_img;     // 完整截图（可能为空）
    cv::Rect check_rect;  // 识别区域

    QHash<QString, cv::Point> points;
    QHash<QString, cv::Point> btns;
    QHash<QString, cv::Rect> rects;
    QHash<QString, Area> areas;

    const QString& GetName() const { return name; }
    bool Check(const cv::Mat& img, double min_psnr = 35.0) const;
    cv::Point GetPoint(const QString& name) const;
    cv::Point GetButton(const QString& name) const;
    cv::Mat GetRect(const cv::Mat& img, const QString& name) const;
    Area GetArea(const QString& name) const;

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
    static const Event& GetEvent(const QString& name);
    static Event GetEventCopy(const QString& name);
    static const Event* MatchEventByName(const std::vector<QString>& names,
                                         cv::Mat img, double min_psnr = 35.0);
    static void Reload();
    static void SaveEvent(const Event& ev);

    static QString GetEventsDir();
    static QStringList GetSceneNames();

private:
    Events() { loadEvents(); }

    static Events& instance();
    static Event ParseEventDir(const QString& dirPath, const QString& name);
    void loadEvents();

    mutable std::shared_mutex mutex_;
    QHash<QString, Event> events_;
};

} // namespace psh

#endif // !PSH_SCREEN_ENENTS_H_

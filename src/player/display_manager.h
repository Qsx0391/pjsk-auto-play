#pragma once

#ifndef PSH_PLAYER_DISPLAY_MANAGER_H_
#define PSH_PLAYER_DISPLAY_MANAGER_H_

#include <cstdint>
#include <mutex>

#include <QObject>
#include <QPointer>
#include <QWidget>
#include <QImage>
#include <QEvent>

#include <opencv2/core/mat.hpp>

#include "touch/i_touch.h"

namespace psh {

class DisplayWidget : public QWidget {
    Q_OBJECT
public:
    explicit DisplayWidget(QWidget* parent = nullptr);
    ~DisplayWidget() override = default;

    void updateFrame(
        const QImage& img,
        const std::vector<std::pair<int, cv::Point>>& touch_points);

signals:
    void closing();

protected:
    void paintEvent(QPaintEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    QImage current_image_;
    std::vector<std::pair<int, cv::Point>> current_touch_points_;
    std::vector<QColor> touch_colors_;
};

class DisplayManager : public QObject {
    Q_OBJECT
public:
    ~DisplayManager() = default;

    static void StartDisplay();
    static void StopDisplay();

    static bool UpdateDisplay(const cv::Mat& frame, TouchController& touch);
    static DisplayManager& Instance();

signals:
    void displayOff();

private:
    DisplayManager() = default;
    void PresentLatest();
    void Disable();

    // Only the GUI thread accesses the widget. Never call Qt while holding the frame lock.
    QPointer<DisplayWidget> widget_;
    std::mutex frame_mutex_;
    bool enabled_ = false;
    std::uint64_t generation_ = 0;
    QImage latest_image_;
    std::vector<std::pair<int, cv::Point>> latest_points_;
    bool update_queued_ = false;
};

} // namespace psh

#endif // !PSH_PLAYER_DISPLAY_MANAGER_H_

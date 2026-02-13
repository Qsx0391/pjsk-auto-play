#pragma once

#ifndef PSH_PLAYER_DISPLAY_MANAGER_H_
#define PSH_PLAYER_DISPLAY_MANAGER_H_

#include <atomic>
#include <functional>
#include <mutex>

#include <QObject>
#include <QWidget>
#include <QImage>
#include <QEvent>

#include <opencv2/core/mat.hpp>

#include "player/note_finder.h"
#include "touch/i_touch.h"

namespace psh {

class DisplayManager;

class DisplayWidget : public QWidget {
    Q_OBJECT
public:
    explicit DisplayWidget(QWidget* parent = nullptr);
    ~DisplayWidget() override = default;

public slots:
    void updateFrame(
        const QImage& img,
        const std::vector<std::pair<int, cv::Point>>& touch_points);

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

    static bool UpdateDisplay(
        const cv::Mat& frame, TouchController& touch,
        const std::vector<std::pair<NoteColor, std::vector<Note>>>& notes);

    static DisplayManager& Instance();

    void CloseWindow();

signals:
    void displayOff();

    void requestUpdateGui(const QImage& img,
                          const std::vector<std::pair<int, cv::Point>>& points);
    void requestCloseGui();
    void requestShowGui(int width, int height);

private:
    DisplayManager();
    DisplayManager(const DisplayManager&) = delete;
    DisplayManager& operator=(const DisplayManager&) = delete;

    void CreateWidgetIfNeeded();

    std::atomic_bool display_enable_{false};
    bool window_created_ = false;

    DisplayWidget* widget_ = nullptr;
    std::mutex widget_mutex_;
};

} // namespace psh

#endif // !PSH_PLAYER_DISPLAY_MANAGER_H_
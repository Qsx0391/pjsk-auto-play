#include "display_manager.h"

#include <opencv2/opencv.hpp>
#include <spdlog/spdlog.h>
#include <QApplication>
#include <QPainter>
#include <QThread>

#include "player/auto_play_constant.h"

namespace psh {

DisplayWidget::DisplayWidget(QWidget* parent) : QWidget(parent) {
    setWindowTitle("PSH Player Debug");
    touch_colors_ = {
        QColor(255, 0, 0),   
        QColor(0, 255, 0),   
        QColor(0, 0, 255),   
        QColor(0, 255, 255), 
        QColor(255, 0, 255), 
        QColor(255, 255, 0), 
        QColor(255, 128, 0), 
        QColor(128, 0, 128)  
    };
    setAttribute(Qt::WA_DeleteOnClose);
}

void DisplayWidget::updateFrame(
    const QImage& img,
    const std::vector<std::pair<int, cv::Point>>& touch_points) {
    current_image_ = img;
    current_touch_points_ = touch_points;
    update();
}

void DisplayWidget::paintEvent(QPaintEvent* event) {
    QPainter painter(this);

    if (!current_image_.isNull()) {
        painter.drawImage(rect(), current_image_);
    } else {
        painter.fillRect(rect(), Qt::black);
    }

    painter.setRenderHint(QPainter::Antialiasing);
    QFont font = painter.font();
    font.setPixelSize(20);
    font.setBold(true);
    painter.setFont(font);

    for (const auto& [slot_id, pos] : current_touch_points_) {
        float sx = 1.0f;
        float sy = 1.0f;
        if (!current_image_.isNull()) {
            sx = (float)width() / current_image_.width();
            sy = (float)height() / current_image_.height();
        }

        int x = pos.x * sx;
        int y = pos.y * sy;
        int radius = 30 * sx;

        QColor color = touch_colors_[slot_id % touch_colors_.size()];

        painter.setBrush(color);
        painter.setPen(Qt::NoPen);
        painter.drawEllipse(QPoint(x, y), radius, radius);

        painter.setPen(QPen(Qt::white, 2));
        painter.drawText(x - 10, y + 10, QString::number(slot_id));
    }
}

void DisplayWidget::closeEvent(QCloseEvent* event) {
    DisplayManager::Instance().CloseWindow();
    QWidget::closeEvent(event);
}

DisplayManager::DisplayManager() {}

DisplayManager& DisplayManager::Instance() {
    static DisplayManager instance;
    return instance;
}

void DisplayManager::StartDisplay() {
    Instance().display_enable_.store(true, std::memory_order_release);
}

void DisplayManager::StopDisplay() {
    Instance().display_enable_.store(false, std::memory_order_release);
    Instance().CloseWindow();
}

static QImage MatToQImage(const cv::Mat& mat) {
    if (mat.empty()) return QImage();

    cv::Mat rgb;
    cv::cvtColor(mat, rgb, cv::COLOR_BGR2RGB);

    return QImage((const unsigned char*)rgb.data, rgb.cols, rgb.rows, rgb.step,
                  QImage::Format_RGB888)
        .copy();
}

bool DisplayManager::UpdateDisplay(
    const cv::Mat& frame, TouchController& touch,
    const std::vector<std::pair<NoteColor, std::vector<Note>>>& notes) {
    auto& inst = Instance();

    if (!inst.display_enable_.load(std::memory_order_acquire)) {
        if (inst.window_created_) {
            inst.CloseWindow();
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(inst.widget_mutex_);
        if (!inst.widget_) {
            QMetaObject::invokeMethod(
                QApplication::instance(),
                [&inst, &frame]() {
                    if (!inst.widget_) {
                        inst.widget_ = new DisplayWidget();
                        inst.widget_->resize(frame.cols, frame.rows);
                        inst.widget_->show();

                        connect(&inst, &DisplayManager::requestUpdateGui,
                                inst.widget_, &DisplayWidget::updateFrame,
                                Qt::QueuedConnection);

                        connect(inst.widget_, &QObject::destroyed, &inst,
                                [&inst]() {
                                    std::lock_guard<std::mutex> lk(
                                        inst.widget_mutex_);
                                    inst.widget_ = nullptr;
                                    inst.window_created_ = false;
                                    inst.displayOff();
                                });
                    }
                },
                Qt::BlockingQueuedConnection);

            inst.window_created_ = true;
            spdlog::info("Screen display (Qt) started");
        }
    }

    auto notes_empty = [&notes]() -> bool {
        for (const auto& each : notes) {
            if (!each.second.empty()) return false;
        }
        return true;
    };
    auto touch_points = touch.GetCurrentTouchPoints();

    QImage qimg = MatToQImage(frame);

    emit inst.requestUpdateGui(qimg, touch_points);

    return inst.window_created_;
}

void DisplayManager::CloseWindow() {
    std::lock_guard<std::mutex> lock(widget_mutex_);
    if (widget_) {
        QMetaObject::invokeMethod(widget_, "close", Qt::QueuedConnection);
    }
    window_created_ = false;
    spdlog::info("Screen display stopped request sent");
}

} // namespace psh
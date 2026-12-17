#include "display_manager.h"

#include <opencv2/opencv.hpp>
#include <QCloseEvent>
#include <QPainter>
#include <QThread>

#include <utility>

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
    QWidget::closeEvent(event);
    if (event->isAccepted()) emit closing();
}

DisplayManager& DisplayManager::Instance() {
    static DisplayManager instance;
    return instance;
}

void DisplayManager::StartDisplay() {
    auto& inst = Instance();
    Q_ASSERT(QThread::currentThread() == inst.thread());
    std::lock_guard lock(inst.frame_mutex_);
    inst.enabled_ = true;
}

void DisplayManager::Disable() {
    std::lock_guard lock(frame_mutex_);
    if (!enabled_) return;
    enabled_ = false;
    ++generation_;
    latest_image_ = {};
    latest_points_.clear();
    // An already queued callback can consume a new frame after a fast reopen.
}

void DisplayManager::StopDisplay() {
    auto& inst = Instance();
    Q_ASSERT(QThread::currentThread() == inst.thread());
    inst.Disable();
    if (inst.widget_) inst.widget_->close();
}

bool DisplayManager::UpdateDisplay(const cv::Mat& frame, TouchController& touch) {
    auto& inst = Instance();
    std::uint64_t generation;
    {
        std::lock_guard lock(inst.frame_mutex_);
        if (!inst.enabled_ || frame.empty()) return false;
        generation = inst.generation_;
    }

    auto points = touch.GetCurrentTouchPoints();
    QImage image(frame.data, frame.cols, frame.rows, frame.step, QImage::Format_BGR888);
    auto snapshot = image.copy();
    {
        std::lock_guard lock(inst.frame_mutex_);
        if (!inst.enabled_ || generation != inst.generation_) return false;
        inst.latest_image_ = std::move(snapshot);
        inst.latest_points_ = std::move(points);
        if (inst.update_queued_) return true;
        inst.update_queued_ = true;
    }
    QMetaObject::invokeMethod(&inst, &DisplayManager::PresentLatest, Qt::QueuedConnection);
    return true;
}

void DisplayManager::PresentLatest() {
    Q_ASSERT(QThread::currentThread() == thread());
    QImage image;
    std::vector<std::pair<int, cv::Point>> points;
    {
        std::lock_guard lock(frame_mutex_);
        update_queued_ = false;
        if (!enabled_ || latest_image_.isNull()) return;
        image = std::move(latest_image_);
        points.swap(latest_points_);
    }

    if (!widget_) {
        auto* widget = new DisplayWidget();
        widget_ = widget;
        connect(widget, &DisplayWidget::closing, this, [this, widget] {
            if (widget_ != widget) return;
            widget_.clear();
            Disable();
            emit displayOff();
        });
        widget->resize(image.size());
        widget->updateFrame(image, points);
        widget->show();
    } else {
        widget_->updateFrame(image, points);
    }
}

} // namespace psh

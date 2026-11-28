#pragma once

#ifndef PSH_SCREEN_SCENE_EDITOR_H_
#define PSH_SCREEN_SCENE_EDITOR_H_

#include <QDialog>
#include <QImage>
#include <QPoint>
#include <QWidget>

#include "screen/events.h"

class QComboBox;
class QLineEdit;
class QListWidget;
class QLabel;
class QPushButton;
class QPaintEvent;
class QMouseEvent;

namespace psh {

class IScreen;

// 显示完整截图 + 覆盖层，并处理鼠标编辑。
class SceneCanvas : public QWidget {
    Q_OBJECT
public:
    enum class Mode { Check, Button, Point, Rect, Area };

    explicit SceneCanvas(QWidget* parent = nullptr);

    void SetEvent(Event* ev);
    void SetMode(Mode mode);
    void SetCurrentName(const QString& name);

signals:
    void changed();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    cv::Point ToImage(const QPointF& pos) const;
    void rebuildImage();

    Event* ev_ = nullptr;
    Mode mode_ = Mode::Check;
    QString current_name_;

    QImage img_;
    double scale_ = 1.0;
    QPointF offset_;

    bool dragging_ = false;
    cv::Point drag_start_;
    cv::Point drag_current_;
    std::vector<cv::Point> area_corners_;
};

class SceneEditorDialog : public QDialog {
    Q_OBJECT
public:
    explicit SceneEditorDialog(IScreen* screen, QWidget* parent = nullptr);

private:
    SceneCanvas::Mode CurrentMode() const;
    void LoadScene(const QString& name);
    void RefreshItems();
    void AddItem();
    void DeleteItem();
    void RenameItem();
    void UploadScreenshot();
    void CaptureFrame();

    Event working_;
    QString current_scene_;
    IScreen* screen_ = nullptr;

    QComboBox* scene_combo_ = nullptr;
    QComboBox* mode_combo_ = nullptr;
    QLineEdit* name_edit_ = nullptr;
    QListWidget* items_list_ = nullptr;
    SceneCanvas* canvas_ = nullptr;
    QLabel* status_label_ = nullptr;
    QPushButton* save_button_ = nullptr;
    QPushButton* upload_button_ = nullptr;
    QPushButton* capture_button_ = nullptr;
    QPushButton* add_button_ = nullptr;
    QPushButton* delete_button_ = nullptr;
    QPushButton* rename_button_ = nullptr;
};

} // namespace psh

#endif // !PSH_SCREEN_SCENE_EDITOR_H_

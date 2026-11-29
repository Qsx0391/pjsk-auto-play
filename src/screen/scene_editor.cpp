#include "screen/scene_editor.h"
#include "screen/i_screen.h"
#include "window/no_wheel_widget.h"

#include <QComboBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include <spdlog/spdlog.h>

namespace psh {

namespace {

QImage MatToQImage(const cv::Mat& mat) {
    if (mat.empty()) {
        return {};
    }
    cv::Mat rgb;
    cv::cvtColor(mat, rgb, cv::COLOR_BGR2RGB);
    return QImage(rgb.data, rgb.cols, rgb.rows, static_cast<int>(rgb.step),
                  QImage::Format_RGB888)
        .copy();
}

} // namespace

// ---------------- SceneCanvas ----------------

SceneCanvas::SceneCanvas(QWidget* parent) : QWidget(parent) {}

void SceneCanvas::SetEvent(Event* ev) {
    ev_ = ev;
    dragging_ = false;
    area_corners_.clear();
    rebuildImage();
    update();
}

void SceneCanvas::SetMode(Mode mode) {
    mode_ = mode;
    dragging_ = false;
    area_corners_.clear();
    update();
}

void SceneCanvas::SetCurrentItem(SceneItem item) {
    current_item_ = item;
    area_corners_.clear();
    update();
}

void SceneCanvas::rebuildImage() {
    img_ = QImage();
    if (!ev_ || ev_->full_img.empty()) {
        return;
    }
    img_ = MatToQImage(ev_->full_img);
}

cv::Point SceneCanvas::ToImage(const QPointF& pos) const {
    int x = static_cast<int>(std::lround((pos.x() - offset_.x()) / scale_));
    int y = static_cast<int>(std::lround((pos.y() - offset_.y()) / scale_));
    if (!img_.isNull()) {
        x = std::clamp(x, 0, img_.width() - 1);
        y = std::clamp(y, 0, img_.height() - 1);
    }
    return {x, y};
}

void SceneCanvas::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(32, 32, 36));

    if (img_.isNull()) {
        p.setPen(QColor(210, 210, 210));
        p.drawText(rect(), Qt::AlignCenter, "请先上传游戏截图");
        return;
    }

    double sw = static_cast<double>(width()) / img_.width();
    double sh = static_cast<double>(height()) / img_.height();
    scale_ = std::min(sw, sh);
    offset_ = QPointF((width() - img_.width() * scale_) / 2.0,
                      (height() - img_.height() * scale_) / 2.0);

    QRectF target(offset_.x(), offset_.y(), img_.width() * scale_,
                  img_.height() * scale_);
    p.drawImage(target, img_);

    auto toWidget = [&](const cv::Point& pt) {
        return QPointF(offset_.x() + pt.x * scale_,
                       offset_.y() + pt.y * scale_);
    };
    auto toWidgetRect = [&](const cv::Rect& r) {
        return QRectF(offset_.x() + r.x * scale_, offset_.y() + r.y * scale_,
                      r.width * scale_, r.height * scale_);
    };

    if (!ev_) {
        return;
    }

    // 识别区域
    if (ev_->check_rect.width > 0 && ev_->check_rect.height > 0) {
        p.setPen(QPen(QColor(80, 255, 120), 2));
        QRectF r = toWidgetRect(ev_->check_rect);
        p.drawRect(r);
        p.drawText(r.topLeft() - QPointF(0, 4), "识别区域");
    }

    // 按钮
    p.setPen(QPen(QColor(90, 190, 255), 2));
    for (auto it = ev_->btns.begin(); it != ev_->btns.end(); ++it) {
        QPointF c = toWidget(it.value());
        p.drawEllipse(c, 4, 4);
        p.drawText(c + QPointF(7, -7), GetSceneItemName(it.key()));
    }

    // 点
    p.setPen(QPen(QColor(255, 175, 70), 2));
    for (auto it = ev_->points.begin(); it != ev_->points.end(); ++it) {
        QPointF c = toWidget(it.value());
        p.drawLine(c + QPointF(-4, -4), c + QPointF(4, 4));
        p.drawLine(c + QPointF(-4, 4), c + QPointF(4, -4));
        p.drawText(c + QPointF(7, -7), GetSceneItemName(it.key()));
    }

    // 矩形
    p.setPen(QPen(QColor(0, 220, 220), 2));
    for (auto it = ev_->rects.begin(); it != ev_->rects.end(); ++it) {
        QRectF r = toWidgetRect(it.value());
        p.drawRect(r);
        p.drawText(r.topLeft() - QPointF(0, 4), GetSceneItemName(it.key()));
    }

    // 区域（四边形）
    p.setPen(QPen(QColor(230, 130, 255), 2));
    for (auto it = ev_->areas.begin(); it != ev_->areas.end(); ++it) {
        QPolygonF poly;
        for (const auto& pt : it.value().src_pts) {
            poly << toWidget(cv::Point(cvRound(pt.x), cvRound(pt.y)));
        }
        p.drawPolygon(poly);
        if (!poly.isEmpty()) {
            p.drawText(poly.first() - QPointF(0, 4), GetSceneItemName(it.key()));
        }
    }

    // 拖拽预览（识别区域 / 矩形）
    if (dragging_ && (mode_ == Mode::Check || mode_ == Mode::Rect)) {
        p.setPen(QPen(QColor(255, 255, 60), 1, Qt::DashLine));
        QRectF r(toWidget(drag_start_), toWidget(drag_current_));
        p.drawRect(r.normalized());
    }

    // 四边形角点预览
    if (mode_ == Mode::Area) {
        p.setPen(QPen(QColor(255, 255, 60), 1, Qt::DashLine));
        QPolygonF poly;
        for (const auto& pt : area_corners_) {
            poly << toWidget(pt);
        }
        if (area_corners_.size() >= 2) {
            p.drawPolyline(poly);
        }
        for (const auto& pt : area_corners_) {
            p.drawEllipse(toWidget(pt), 3, 3);
        }
    }
}

void SceneCanvas::mousePressEvent(QMouseEvent* e) {
    if (img_.isNull() || !ev_ || e->button() != Qt::LeftButton) {
        return;
    }
    cv::Point ip = ToImage(e->position());

    if (mode_ == Mode::Check || mode_ == Mode::Rect) {
        dragging_ = true;
        drag_start_ = ip;
        drag_current_ = ip;
        update();
    } else if (mode_ == Mode::Area) {
        if (current_item_ != SceneItem::Count && area_corners_.size() < 4) {
            area_corners_.push_back(ip);
            if (area_corners_.size() == 4) {
                std::vector<cv::Point2f> pts;
                for (const auto& c : area_corners_) {
                    pts.emplace_back(c.x, c.y);
                }
                Event::Area area;
                Event::BuildArea(pts, area);
                ev_->areas[current_item_] = area;
                area_corners_.clear();
            }
            update();
        }
    }
}

void SceneCanvas::mouseMoveEvent(QMouseEvent* e) {
    if (!dragging_ || img_.isNull()) {
        return;
    }
    drag_current_ = ToImage(e->position());
    update();
}

void SceneCanvas::mouseReleaseEvent(QMouseEvent* e) {
    if (img_.isNull() || !ev_ || e->button() != Qt::LeftButton) {
        return;
    }
    cv::Point ip = ToImage(e->position());

    if (dragging_) {
        dragging_ = false;
        if (mode_ == Mode::Check) {
            cv::Rect r(drag_start_, ip);
            if (r.width < 1) {
                r.width = 1;
            }
            if (r.height < 1) {
                r.height = 1;
            }
            ev_->check_rect = r;
        } else if (mode_ == Mode::Rect && current_item_ != SceneItem::Count) {
            cv::Rect r(drag_start_, ip);
            if (r.width < 1) {
                r.width = 1;
            }
            if (r.height < 1) {
                r.height = 1;
            }
            ev_->rects[current_item_] = r;
        }
    } else if (mode_ == Mode::Button || mode_ == Mode::Point) {
        if (current_item_ != SceneItem::Count) {
            if (mode_ == Mode::Button) {
                ev_->btns[current_item_] = ip;
            } else {
                ev_->points[current_item_] = ip;
            }
        }
    }
    update();
}

// ---------------- SceneEditorDialog ----------------

SceneEditorDialog::SceneEditorDialog(IScreen* screen, QWidget* parent)
    : QDialog(parent), screen_(screen) {
    setWindowTitle("场景识别编辑器");
    resize(1200, 760);

    auto* root = new QVBoxLayout(this);

    auto* top = new QHBoxLayout();
    top->addWidget(new QLabel("场景:"));
    scene_combo_ = new NoWheelWidget<QComboBox>(this);
    top->addWidget(scene_combo_, 1);
    upload_button_ = new QPushButton("上传截图", this);
    top->addWidget(upload_button_);
    capture_button_ = new QPushButton("从游戏截取", this);
    top->addWidget(capture_button_);
    save_button_ = new QPushButton("保存并重载", this);
    top->addWidget(save_button_);
    root->addLayout(top);

    auto* split = new QSplitter(Qt::Horizontal, this);
    canvas_ = new SceneCanvas(this);
    canvas_->setMinimumSize(640, 480);
    split->addWidget(canvas_);

    auto* right = new QWidget();
    auto* rl = new QVBoxLayout(right);
    rl->addWidget(new QLabel("编辑类型:"));
    mode_combo_ = new NoWheelWidget<QComboBox>(this);
    mode_combo_->addItems({"识别区域", "按钮", "点", "矩形", "区域(四边形)"});
    rl->addWidget(mode_combo_);

    rl->addWidget(new QLabel("场景属性"));
    items_list_ = new QListWidget(this);
    rl->addWidget(items_list_, 1);

    delete_button_ = new QPushButton("清除坐标", this);
    rl->addWidget(delete_button_);

    status_label_ = new QLabel("", this);
    status_label_->setWordWrap(true);
    rl->addWidget(status_label_);

    split->addWidget(right);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    root->addWidget(split, 1);

    auto* bottom = new QHBoxLayout();
    bottom->addStretch();
    auto* close_button = new QPushButton("关闭", this);
    bottom->addWidget(close_button);
    root->addLayout(bottom);

    connect(scene_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int index) {
                if (index >= 0) {
                    LoadScene(static_cast<SceneId>(scene_combo_->itemData(index).toInt()));
                }
            });
    connect(mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                canvas_->SetMode(static_cast<SceneCanvas::Mode>(idx));
                RefreshItems();
            });
    connect(items_list_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current) {
                const auto item = current
                    ? static_cast<SceneItem>(current->data(Qt::UserRole).toInt())
                    : SceneItem::Count;
                canvas_->SetCurrentItem(item);
                delete_button_->setEnabled(current != nullptr);
            });
    connect(delete_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::DeleteItem);
    connect(upload_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::UploadScreenshot);
    connect(capture_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::CaptureFrame);
    connect(save_button_, &QPushButton::clicked, this, [this]() {
        if (working_.id == SceneId::Count) {
            return;
        }
        try {
            Events::SaveEvent(working_);
            status_label_->setText("已保存并重新加载");
            QMessageBox::information(this, "提示", "已保存并重新加载");
        } catch (const std::exception& e) {
            QMessageBox::critical(this, "错误",
                                  QString("保存失败: %1").arg(e.what()));
        }
    });
    connect(close_button, &QPushButton::clicked, this, &QDialog::accept);
    {
        const QSignalBlocker blocker(scene_combo_);
        for (const auto& definition : GetSceneDefinitions()) {
            scene_combo_->addItem(definition.name, static_cast<int>(definition.id));
        }
    }
    LoadScene(GetSceneDefinitions().front().id);
}

SceneCanvas::Mode SceneEditorDialog::CurrentMode() const {
    return static_cast<SceneCanvas::Mode>(mode_combo_->currentIndex());
}

void SceneEditorDialog::LoadScene(SceneId id) {
    working_ = Events::GetEventCopy(id);
    canvas_->SetEvent(&working_);
    canvas_->SetMode(CurrentMode());
    RefreshItems();
    status_label_->setText(working_.full_img.empty() ? "该场景暂无截图，请上传"
                                                     : "截图已加载，可开始编辑");
}

void SceneEditorDialog::RefreshItems() {
    const auto& definition = GetSceneDefinition(working_.id);
    const std::vector<SceneItem>* items = nullptr;
    switch (CurrentMode()) {
        case SceneCanvas::Mode::Button: items = &definition.buttons; break;
        case SceneCanvas::Mode::Point: items = &definition.points; break;
        case SceneCanvas::Mode::Rect: items = &definition.rects; break;
        case SceneCanvas::Mode::Area: items = &definition.areas; break;
        case SceneCanvas::Mode::Check: break;
    }

    const auto* current = items_list_->currentItem();
    const QVariant previous = current ? current->data(Qt::UserRole) : QVariant();
    QListWidgetItem* selection = nullptr;
    {
        const QSignalBlocker blocker(items_list_);
        items_list_->clear();
        if (items) {
            for (SceneItem item : *items) {
                auto* row = new QListWidgetItem(GetSceneItemName(item), items_list_);
                row->setData(Qt::UserRole, static_cast<int>(item));
                if (row->data(Qt::UserRole) == previous) {
                    selection = row;
                }
            }
            if (!selection) {
                selection = items_list_->item(0);
            }
        }
    }
    items_list_->setEnabled(selection != nullptr);
    items_list_->setCurrentItem(selection);
    if (!selection) {
        delete_button_->setEnabled(false);
        canvas_->SetCurrentItem(SceneItem::Count);
    }
}

void SceneEditorDialog::DeleteItem() {
    const auto* current = items_list_->currentItem();
    if (!current) {
        return;
    }
    const auto item = static_cast<SceneItem>(current->data(Qt::UserRole).toInt());
    switch (CurrentMode()) {
        case SceneCanvas::Mode::Button: working_.btns.remove(item); break;
        case SceneCanvas::Mode::Point: working_.points.remove(item); break;
        case SceneCanvas::Mode::Rect: working_.rects.remove(item); break;
        case SceneCanvas::Mode::Area: working_.areas.remove(item); break;
        case SceneCanvas::Mode::Check: break;
    }
    canvas_->update();
}

void SceneEditorDialog::UploadScreenshot() {
    QString file = QFileDialog::getOpenFileName(this, "选择游戏截图", "",
                                                "图片 (*.png *.jpg *.jpeg *.bmp)");
    if (file.isEmpty()) {
        return;
    }
    cv::Mat img = cv::imread(file.toLocal8Bit().constData(), cv::IMREAD_COLOR);
    if (img.empty()) {
        QMessageBox::warning(this, "提示", "无法读取图片");
        return;
    }
    working_.full_img = img;
    if (working_.check_rect.width <= 0 || working_.check_rect.height <= 0) {
        working_.check_rect = cv::Rect(0, 0, img.cols, img.rows);
    }
    canvas_->SetEvent(&working_);
    status_label_->setText("截图已上传，可拖拽调整识别区域");
}

void SceneEditorDialog::CaptureFrame() {
    if (!screen_) {
        return;
    }
    try {
        cv::Mat img = screen_->Capture();
        if (img.empty()) {
            QMessageBox::warning(this, "提示", "截取到的画面为空");
            return;
        }
        working_.full_img = img;
        if (working_.check_rect.width <= 0 || working_.check_rect.height <= 0) {
            working_.check_rect = cv::Rect(0, 0, img.cols, img.rows);
        }
        canvas_->SetEvent(&working_);
        status_label_->setText("已从游戏截取画面，可拖拽调整识别区域");
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误",
                              QString("截取失败: %1").arg(e.what()));
    }
}

} // namespace psh

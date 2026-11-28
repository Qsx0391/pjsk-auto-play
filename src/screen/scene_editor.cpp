#include "screen/scene_editor.h"
#include "screen/i_screen.h"

#include <QComboBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPushButton>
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

void SceneCanvas::SetCurrentName(const QString& name) {
    current_name_ = name;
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
        p.drawText(c + QPointF(7, -7), it.key());
    }

    // 点
    p.setPen(QPen(QColor(255, 175, 70), 2));
    for (auto it = ev_->points.begin(); it != ev_->points.end(); ++it) {
        QPointF c = toWidget(it.value());
        p.drawLine(c + QPointF(-4, -4), c + QPointF(4, 4));
        p.drawLine(c + QPointF(-4, 4), c + QPointF(4, -4));
        p.drawText(c + QPointF(7, -7), it.key());
    }

    // 矩形
    p.setPen(QPen(QColor(0, 220, 220), 2));
    for (auto it = ev_->rects.begin(); it != ev_->rects.end(); ++it) {
        QRectF r = toWidgetRect(it.value());
        p.drawRect(r);
        p.drawText(r.topLeft() - QPointF(0, 4), it.key());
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
            p.drawText(poly.first() - QPointF(0, 4), it.key());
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
        if (!current_name_.isEmpty() && area_corners_.size() < 4) {
            area_corners_.push_back(ip);
            if (area_corners_.size() == 4) {
                std::vector<cv::Point2f> pts;
                for (const auto& c : area_corners_) {
                    pts.emplace_back(c.x, c.y);
                }
                Event::Area area;
                Event::BuildArea(pts, area);
                ev_->areas[current_name_] = area;
                area_corners_.clear();
                emit changed();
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
            emit changed();
        } else if (mode_ == Mode::Rect && !current_name_.isEmpty()) {
            cv::Rect r(drag_start_, ip);
            if (r.width < 1) {
                r.width = 1;
            }
            if (r.height < 1) {
                r.height = 1;
            }
            ev_->rects[current_name_] = r;
            emit changed();
        }
    } else if (mode_ == Mode::Button || mode_ == Mode::Point) {
        if (!current_name_.isEmpty()) {
            if (mode_ == Mode::Button) {
                ev_->btns[current_name_] = ip;
            } else {
                ev_->points[current_name_] = ip;
            }
            emit changed();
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
    scene_combo_ = new QComboBox(this);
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
    mode_combo_ = new QComboBox(this);
    mode_combo_->addItems({"识别区域", "按钮", "点", "矩形", "区域(四边形)"});
    rl->addWidget(mode_combo_);

    rl->addWidget(new QLabel("名称:"));
    name_edit_ = new QLineEdit(this);
    rl->addWidget(name_edit_);

    rl->addWidget(new QLabel("现有项:"));
    items_list_ = new QListWidget(this);
    rl->addWidget(items_list_, 1);

    auto* item_btns = new QHBoxLayout();
    add_button_ = new QPushButton("添加", this);
    delete_button_ = new QPushButton("删除", this);
    rename_button_ = new QPushButton("重命名", this);
    item_btns->addWidget(add_button_);
    item_btns->addWidget(delete_button_);
    item_btns->addWidget(rename_button_);
    rl->addLayout(item_btns);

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
            this, [this](int) { LoadScene(scene_combo_->currentText()); });
    connect(mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                canvas_->SetMode(static_cast<SceneCanvas::Mode>(idx));
                RefreshItems();
            });
    connect(items_list_, &QListWidget::currentTextChanged, this,
            [this](const QString& t) {
                name_edit_->setText(t);
                canvas_->SetCurrentName(t);
            });
    connect(add_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::AddItem);
    connect(delete_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::DeleteItem);
    connect(rename_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::RenameItem);
    connect(upload_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::UploadScreenshot);
    connect(capture_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::CaptureFrame);
    connect(save_button_, &QPushButton::clicked, this, [this]() {
        if (working_.name.isEmpty()) {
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
    connect(canvas_, &SceneCanvas::changed, this,
            [this]() { RefreshItems(); });

    auto names = Events::GetSceneNames();
    if (names.isEmpty()) {
        status_label_->setText("没有找到任何场景");
        save_button_->setEnabled(false);
    } else {
        scene_combo_->blockSignals(true);
        scene_combo_->addItems(names);
        scene_combo_->blockSignals(false);
        LoadScene(names.first());
    }
}

SceneCanvas::Mode SceneEditorDialog::CurrentMode() const {
    return static_cast<SceneCanvas::Mode>(mode_combo_->currentIndex());
}

void SceneEditorDialog::LoadScene(const QString& name) {
    if (name.isEmpty()) {
        return;
    }
    try {
        working_ = Events::GetEventCopy(name);
    } catch (const std::exception& e) {
        status_label_->setText(QString("加载失败: %1").arg(e.what()));
        return;
    }
    current_scene_ = name;
    canvas_->SetEvent(&working_);
    canvas_->SetMode(CurrentMode());
    RefreshItems();
    status_label_->setText(working_.full_img.empty() ? "该场景暂无截图，请上传"
                                                     : "截图已加载，可开始编辑");
}

void SceneEditorDialog::RefreshItems() {
    SceneCanvas::Mode mode = CurrentMode();
    bool named = mode != SceneCanvas::Mode::Check;
    name_edit_->setEnabled(named);
    items_list_->setEnabled(named);
    add_button_->setEnabled(named);
    delete_button_->setEnabled(named);
    rename_button_->setEnabled(named);

    QString prev = items_list_->currentItem() ? items_list_->currentItem()->text()
                                              : name_edit_->text();

    QStringList names;
    switch (mode) {
        case SceneCanvas::Mode::Button: names = working_.btns.keys(); break;
        case SceneCanvas::Mode::Point: names = working_.points.keys(); break;
        case SceneCanvas::Mode::Rect: names = working_.rects.keys(); break;
        case SceneCanvas::Mode::Area: names = working_.areas.keys(); break;
        default: break;
    }
    names.sort();

    items_list_->blockSignals(true);
    items_list_->clear();
    items_list_->addItems(names);
    items_list_->blockSignals(false);

    if (!names.isEmpty()) {
        int idx = names.indexOf(prev);
        if (idx < 0) {
            idx = 0;
        }
        items_list_->setCurrentRow(idx);
    } else {
        name_edit_->clear();
        canvas_->SetCurrentName(QString());
    }
}

void SceneEditorDialog::AddItem() {
    SceneCanvas::Mode mode = CurrentMode();
    if (mode == SceneCanvas::Mode::Check) {
        return;
    }
    QString name = name_edit_->text().trimmed();
    if (name.isEmpty()) {
        QMessageBox::warning(this, "提示", "请输入名称");
        return;
    }
    switch (mode) {
        case SceneCanvas::Mode::Button: working_.btns[name] = cv::Point(-1, -1); break;
        case SceneCanvas::Mode::Point: working_.points[name] = cv::Point(-1, -1); break;
        case SceneCanvas::Mode::Rect: working_.rects[name] = cv::Rect(); break;
        case SceneCanvas::Mode::Area: working_.areas[name] = Event::Area(); break;
        default: break;
    }
    RefreshItems();
    auto found = items_list_->findItems(name, Qt::MatchExactly);
    if (!found.isEmpty()) {
        items_list_->setCurrentItem(found.first());
    }
}

void SceneEditorDialog::DeleteItem() {
    SceneCanvas::Mode mode = CurrentMode();
    QString name = items_list_->currentItem() ? items_list_->currentItem()->text()
                                              : QString();
    if (name.isEmpty()) {
        return;
    }
    switch (mode) {
        case SceneCanvas::Mode::Button: working_.btns.remove(name); break;
        case SceneCanvas::Mode::Point: working_.points.remove(name); break;
        case SceneCanvas::Mode::Rect: working_.rects.remove(name); break;
        case SceneCanvas::Mode::Area: working_.areas.remove(name); break;
        default: break;
    }
    RefreshItems();
}

void SceneEditorDialog::RenameItem() {
    SceneCanvas::Mode mode = CurrentMode();
    QString old = items_list_->currentItem() ? items_list_->currentItem()->text()
                                             : QString();
    QString nw = name_edit_->text().trimmed();
    if (old.isEmpty() || nw.isEmpty() || old == nw) {
        return;
    }
    switch (mode) {
        case SceneCanvas::Mode::Button: {
            auto v = working_.btns.take(old);
            working_.btns[nw] = v;
            break;
        }
        case SceneCanvas::Mode::Point: {
            auto v = working_.points.take(old);
            working_.points[nw] = v;
            break;
        }
        case SceneCanvas::Mode::Rect: {
            auto v = working_.rects.take(old);
            working_.rects[nw] = v;
            break;
        }
        case SceneCanvas::Mode::Area: {
            auto v = working_.areas.take(old);
            working_.areas[nw] = v;
            break;
        }
        default: break;
    }
    RefreshItems();
    auto found = items_list_->findItems(nw, Qt::MatchExactly);
    if (!found.isEmpty()) {
        items_list_->setCurrentItem(found.first());
    }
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

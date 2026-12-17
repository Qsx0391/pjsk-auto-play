#include "scene/scene_editor.h"
#include "screen/i_screen.h"
#include "window/no_wheel_widget.h"

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSpinBox>
#include <limits>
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

void SceneCanvas::SetScene(Scene* scene) {
    scene_ = scene;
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

void SceneCanvas::SetCurrentItem(const QString& item) {
    current_item_ = item;
    dragging_ = false;
    area_corners_.clear();
    update();
}

void SceneCanvas::rebuildImage() {
    img_ = QImage();
    if (!scene_ || scene_->full_img.empty()) {
        return;
    }
    img_ = MatToQImage(scene_->full_img);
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

    if (!scene_) {
        return;
    }

    // 识别区域
    if (scene_->check.rect.width > 0 && scene_->check.rect.height > 0) {
        p.setPen(QPen(QColor(80, 255, 120), 2));
        QRectF r = toWidgetRect(scene_->check.rect);
        p.drawRect(r);
        p.drawText(r.topLeft() - QPointF(0, 4), "识别区域");
    }

    // 按钮
    p.setPen(QPen(QColor(90, 190, 255), 2));
    for (auto it = scene_->btns.begin(); it != scene_->btns.end(); ++it) {
        if (!it.value()) {
            continue;
        }
        QPointF c = toWidget(*it.value());
        p.drawEllipse(c, 4, 4);
        p.drawText(c + QPointF(7, -7), it.key());
    }

    // 点
    p.setPen(QPen(QColor(255, 175, 70), 2));
    for (auto it = scene_->points.begin(); it != scene_->points.end(); ++it) {
        if (!it.value()) {
            continue;
        }
        QPointF c = toWidget(*it.value());
        p.drawLine(c + QPointF(-4, -4), c + QPointF(4, 4));
        p.drawLine(c + QPointF(-4, 4), c + QPointF(4, -4));
        p.drawText(c + QPointF(7, -7), it.key());
    }

    // 矩形
    p.setPen(QPen(QColor(0, 220, 220), 2));
    for (auto it = scene_->rects.begin(); it != scene_->rects.end(); ++it) {
        if (!it.value()) {
            continue;
        }
        QRectF r = toWidgetRect(*it.value());
        p.drawRect(r);
        p.drawText(r.topLeft() - QPointF(0, 4), it.key());
    }

    // 区域（四边形）
    p.setPen(QPen(QColor(230, 130, 255), 2));
    for (auto it = scene_->areas.begin(); it != scene_->areas.end(); ++it) {
        if (!it.value()) {
            continue;
        }
        QPolygonF poly;
        for (const auto& pt : it.value()->src_pts) {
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
    if (img_.isNull() || !scene_ || e->button() != Qt::LeftButton) {
        return;
    }
    cv::Point ip = ToImage(e->position());

    if (mode_ == Mode::Check || mode_ == Mode::Rect) {
        dragging_ = true;
        drag_start_ = ip;
        drag_current_ = ip;
        update();
    } else if (mode_ == Mode::Area) {
        if (!current_item_.isEmpty() && area_corners_.size() < 4) {
            area_corners_.push_back(ip);
            if (area_corners_.size() == 4) {
                std::vector<cv::Point2f> pts;
                for (const auto& c : area_corners_) {
                    pts.emplace_back(c.x, c.y);
                }
                Scene::Area area;
                Scene::BuildArea(pts, area);
                scene_->areas[current_item_] = area;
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
    if (img_.isNull() || !scene_ || e->button() != Qt::LeftButton) {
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
            scene_->check.rect = r;
        } else if (mode_ == Mode::Rect && !current_item_.isEmpty()) {
            cv::Rect r(drag_start_, ip);
            if (r.width < 1) {
                r.width = 1;
            }
            if (r.height < 1) {
                r.height = 1;
            }
            scene_->rects[current_item_] = r;
        }
    } else if (mode_ == Mode::Button || mode_ == Mode::Point) {
        if (!current_item_.isEmpty()) {
            if (mode_ == Mode::Button) {
                scene_->btns[current_item_] = ip;
            } else {
                scene_->points[current_item_] = ip;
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
    auto* scene_label = new QLabel(this);
    top->addWidget(scene_label);
    scene_combo_ = new NoWheelWidget<QComboBox>(this);
    scene_combo_->setMaxVisibleItems(20);
    scene_combo_->view()->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scene_label->setBuddy(scene_combo_);
    const auto update_scene_count = [this, scene_label]() {
        scene_label->setText(QStringLiteral("场景（%1）").arg(scene_combo_->count()));
    };
    connect(scene_combo_->model(), &QAbstractItemModel::rowsInserted, this, update_scene_count);
    connect(scene_combo_->model(), &QAbstractItemModel::rowsRemoved, this, update_scene_count);
    update_scene_count();
    top->addWidget(scene_combo_, 1);
    auto* add_scene_button = new QPushButton("新增场景", this);
    top->addWidget(add_scene_button);
    delete_scene_button_ = new QPushButton("删除场景", this);
    top->addWidget(delete_scene_button_);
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

    rl->addWidget(new QLabel("识别策略"));
    check_method_combo_ = new NoWheelWidget<QComboBox>(this);
    using CheckMethod = Scene::CheckMethod;
    check_method_combo_->addItem("截图相似度", static_cast<int>(CheckMethod::Psnr));
    check_method_combo_->addItem("白色字形模板", static_cast<int>(CheckMethod::WhiteText));
    check_method_combo_->addItem("日文 OCR", static_cast<int>(CheckMethod::Ocr));
    rl->addWidget(check_method_combo_);
    check_text_edit_ = new QLineEdit(this);
    check_text_edit_->setPlaceholderText("输入 OCR 必须包含的文字");
    check_text_edit_->setAccessibleName("OCR 匹配文字");
    rl->addWidget(check_text_edit_);
    psnr_spin_ = new NoWheelWidget<QDoubleSpinBox>(this);
    psnr_spin_->setPrefix("PSNR 阈值  ");
    psnr_spin_->setSuffix(" dB");
    psnr_spin_->setRange(0, Scene::SceneCheckConfig::MaxPsnr);
    rl->addWidget(psnr_spin_);
    stable_spin_ = new NoWheelWidget<QSpinBox>(this);
    stable_spin_->setPrefix("稳定时间  ");
    stable_spin_->setSuffix(" ms");
    stable_spin_->setRange(0, std::numeric_limits<int>::max());
    stable_spin_->setSingleStep(50);
    rl->addWidget(stable_spin_);
    test_button_ = new QPushButton("测试当前游戏画面", this);
    rl->addWidget(test_button_);

    rl->addWidget(new QLabel("场景属性"));
    items_list_ = new QListWidget(this);
    rl->addWidget(items_list_, 1);

    add_item_button_ = new QPushButton("新增属性", this);
    rl->addWidget(add_item_button_);
    delete_button_ = new QPushButton("删除属性", this);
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
                    LoadScene(scene_combo_->itemText(index));
                }
            });
    connect(mode_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                canvas_->SetMode(static_cast<SceneCanvas::Mode>(idx));
                RefreshItems();
            });
    connect(items_list_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current) {
                const QString item = current ? current->text() : QString();
                canvas_->SetCurrentItem(item);
                delete_button_->setEnabled(current != nullptr);
            });
    connect(check_method_combo_, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index >= 0) {
            working_.check.method = static_cast<CheckMethod>(
                check_method_combo_->itemData(index).toInt());
        }
        psnr_spin_->setVisible(working_.check.method == CheckMethod::Psnr);
        check_text_edit_->setVisible(working_.check.method == CheckMethod::Ocr);
    });
    connect(psnr_spin_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        working_.check.min_psnr = value;
    });
    connect(stable_spin_, &QSpinBox::valueChanged, this, [this](int value) {
        working_.check.stable_for = std::chrono::milliseconds(value);
    });
    connect(test_button_, &QPushButton::clicked, this, [this] {
        try {
            const auto frame = screen_->Capture();
            if (frame.empty()) {
                status_label_->setText("未截取到游戏画面");
                return;
            }
            status_label_->setText(working_.TestCheck(frame) ? "当前帧匹配" : "当前帧未匹配");
        } catch (const std::exception& e) {
            status_label_->setText(QString("测试失败 %1").arg(e.what()));
        }
    });
    connect(check_text_edit_, &QLineEdit::textEdited, this, [this](const QString& text) {
        working_.check.text = text;
    });
    connect(add_scene_button, &QPushButton::clicked, this, &SceneEditorDialog::AddScene);
    connect(delete_scene_button_, &QPushButton::clicked, this, &SceneEditorDialog::DeleteScene);
    connect(add_item_button_, &QPushButton::clicked, this, &SceneEditorDialog::AddItem);
    connect(delete_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::DeleteItem);
    connect(upload_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::UploadScreenshot);
    connect(capture_button_, &QPushButton::clicked, this,
            &SceneEditorDialog::CaptureFrame);
    connect(save_button_, &QPushButton::clicked, this, [this]() {
        if (working_.name.isEmpty()) {
            return;
        }
        try {
            Scenes::SaveScene(working_);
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
        scene_combo_->addItems(Scenes::GetSceneNames());
    }
    LoadScene(scene_combo_->currentText());
}

SceneCanvas::Mode SceneEditorDialog::CurrentMode() const {
    return static_cast<SceneCanvas::Mode>(mode_combo_->currentIndex());
}

void SceneEditorDialog::LoadScene(const QString& name) {
    if (!working_.name.isEmpty()) {
        const QString previous = working_.name;
        drafts_.insert(previous, std::move(working_));
    }
    if (name.isEmpty()) {
        working_ = {};
    } else if (auto draft = drafts_.find(name); draft != drafts_.end()) {
        working_ = std::move(draft.value());
        drafts_.erase(draft);
    } else {
        working_ = Scenes::GetSceneCopy(name);
    }
    const bool has_scene = !working_.name.isEmpty();
    canvas_->SetScene(has_scene ? &working_ : nullptr);
    canvas_->SetMode(CurrentMode());
    RefreshItems();
    delete_scene_button_->setEnabled(has_scene);
    mode_combo_->setEnabled(has_scene);
    {
        const QSignalBlocker blocker(check_method_combo_);
        check_method_combo_->setCurrentIndex(
            check_method_combo_->findData(static_cast<int>(working_.check.method)));
    }
    check_method_combo_->setEnabled(has_scene);
    check_text_edit_->setText(working_.check.text);
    check_text_edit_->setVisible(has_scene && working_.check.method == Scene::CheckMethod::Ocr);
    {
        const QSignalBlocker psnr_blocker(psnr_spin_);
        const QSignalBlocker stable_blocker(stable_spin_);
        psnr_spin_->setValue(working_.check.min_psnr);
        stable_spin_->setValue(static_cast<int>(working_.check.stable_for.count()));
    }
    psnr_spin_->setVisible(has_scene && working_.check.method == Scene::CheckMethod::Psnr);
    stable_spin_->setEnabled(has_scene);
    test_button_->setEnabled(has_scene && screen_);
    upload_button_->setEnabled(has_scene);
    capture_button_->setEnabled(has_scene && screen_);
    save_button_->setEnabled(has_scene);
    status_label_->setText(!has_scene ? "请新增场景"
        : working_.full_img.empty() ? "该场景暂无截图，请上传" : "截图已加载，可开始编辑");
}

void SceneEditorDialog::AddScene() {
    QStringList suggestions;
    for (const auto& definition : GetSceneDefinitions()) {
        if (scene_combo_->findText(definition.name) < 0) {
            suggestions.append(definition.name);
        }
    }
    bool ok = false;
    const QString name = (suggestions.isEmpty()
        ? QInputDialog::getText(this, "新增场景", "场景名称", QLineEdit::Normal, {}, &ok)
        : QInputDialog::getItem(this, "新增场景", "输入名称或选择预设场景", suggestions, 0, true, &ok))
        .trimmed();
    if (!ok) {
        return;
    }
    if (!Scenes::IsValidSceneName(name)) {
        QMessageBox::warning(this, "提示",
                             "请输入 1 至 80 个字母、数字、下划线或连字符，避免使用系统保留名称");
        return;
    }
    for (int i = 0; i < scene_combo_->count(); ++i) {
        if (scene_combo_->itemText(i).compare(name, Qt::CaseInsensitive) == 0) {
            QMessageBox::warning(this, "提示", "场景名称已存在");
            return;
        }
    }
    if (QDir(Scenes::GetScenesDir()).exists(name)) {
        QMessageBox::warning(this, "提示", "同名场景目录已存在");
        return;
    }

    Scene scene;
    scene.name = name;
    drafts_.insert(name, std::move(scene));
    scene_combo_->addItem(name);
    scene_combo_->setCurrentIndex(scene_combo_->count() - 1);
    mode_combo_->setCurrentIndex(static_cast<int>(SceneCanvas::Mode::Check));
}

void SceneEditorDialog::DeleteScene() {
    const QString name = working_.name;
    if (name.isEmpty()) {
        return;
    }
    if (QMessageBox::question(this, "删除场景",
            QString("永久删除场景“%1”及其文件？此操作无法撤销。").arg(name),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    try {
        Scenes::DeleteScene(name);
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误", QString("删除失败: %1").arg(e.what()));
        return;
    }
    drafts_.remove(name);
    working_ = {};
    {
        const QSignalBlocker blocker(scene_combo_);
        scene_combo_->removeItem(scene_combo_->currentIndex());
    }
    LoadScene(scene_combo_->currentText());
    status_label_->setText(QString("已删除场景“%1”").arg(name));
}

void SceneEditorDialog::AddItem() {
    if (working_.name.isEmpty() || CurrentMode() == SceneCanvas::Mode::Check) {
        return;
    }
    QStringList suggestions;
    const std::vector<SceneItem>* predefined = nullptr;
    const auto& definitions = GetSceneDefinitions();
    const auto definition = std::find_if(definitions.begin(), definitions.end(),
        [this](const SceneDefinition& scene) { return scene.name == working_.name; });
    if (definition != definitions.end()) {
        switch (CurrentMode()) {
            case SceneCanvas::Mode::Button: predefined = &definition->buttons; break;
            case SceneCanvas::Mode::Point: predefined = &definition->points; break;
            case SceneCanvas::Mode::Rect: predefined = &definition->rects; break;
            case SceneCanvas::Mode::Area: predefined = &definition->areas; break;
            case SceneCanvas::Mode::Check: break;
        }
    }
    if (predefined) {
        for (SceneItem item : *predefined) {
            const QString name = GetSceneItemName(item);
            if (items_list_->findItems(name, Qt::MatchExactly | Qt::MatchCaseSensitive).isEmpty()) {
                suggestions.append(name);
            }
        }
    }

    bool ok = false;
    const QString name = (suggestions.isEmpty()
        ? QInputDialog::getText(this, "新增属性", "属性名称", QLineEdit::Normal, {}, &ok)
        : QInputDialog::getItem(this, "新增属性", "输入名称或选择预设属性", suggestions, 0, true, &ok))
        .trimmed();
    if (!ok) {
        return;
    }
    if (name.isEmpty() || !items_list_->findItems(name, Qt::MatchExactly | Qt::MatchCaseSensitive).isEmpty()) {
        QMessageBox::warning(this, "提示", "请输入当前编辑类型下尚未使用的属性名称");
        return;
    }
    switch (CurrentMode()) {
        case SceneCanvas::Mode::Button: working_.btns.insert(name, std::nullopt); break;
        case SceneCanvas::Mode::Point: working_.points.insert(name, std::nullopt); break;
        case SceneCanvas::Mode::Rect: working_.rects.insert(name, std::nullopt); break;
        case SceneCanvas::Mode::Area: working_.areas.insert(name, std::nullopt); break;
        case SceneCanvas::Mode::Check: return;
    }
    RefreshItems();
    items_list_->setCurrentItem(items_list_->findItems(name, Qt::MatchExactly | Qt::MatchCaseSensitive).front());
}

void SceneEditorDialog::RefreshItems() {
    QStringList names;
    switch (CurrentMode()) {
        case SceneCanvas::Mode::Button: names = working_.btns.keys(); break;
        case SceneCanvas::Mode::Point: names = working_.points.keys(); break;
        case SceneCanvas::Mode::Rect: names = working_.rects.keys(); break;
        case SceneCanvas::Mode::Area: names = working_.areas.keys(); break;
        case SceneCanvas::Mode::Check: break;
    }
    names.sort();

    const auto* current = items_list_->currentItem();
    const QString previous = current ? current->text() : QString();
    {
        const QSignalBlocker blocker(items_list_);
        items_list_->clear();
        items_list_->addItems(names);
    }
    const int previousRow = names.indexOf(previous);
    items_list_->setCurrentRow(previousRow >= 0 ? previousRow : 0);
    items_list_->setEnabled(!names.isEmpty());
    const bool has_scene = !working_.name.isEmpty();
    const bool check_mode = CurrentMode() == SceneCanvas::Mode::Check;
    add_item_button_->setEnabled(has_scene && !check_mode);
    delete_button_->setText(check_mode ? "删除识别区域" : "删除属性");
    delete_button_->setEnabled(has_scene && (check_mode || !names.isEmpty()));
    canvas_->SetCurrentItem(items_list_->currentItem() ? items_list_->currentItem()->text() : QString());
}

void SceneEditorDialog::DeleteItem() {
    if (CurrentMode() == SceneCanvas::Mode::Check) {
        working_.check.rect = {};
        canvas_->SetCurrentItem({});
        status_label_->setText("已删除识别区域，保存后生效");
        return;
    }
    const auto* current = items_list_->currentItem();
    if (!current) {
        return;
    }
    const QString item = current->text();
    switch (CurrentMode()) {
        case SceneCanvas::Mode::Button: working_.btns.remove(item); break;
        case SceneCanvas::Mode::Point: working_.points.remove(item); break;
        case SceneCanvas::Mode::Rect: working_.rects.remove(item); break;
        case SceneCanvas::Mode::Area: working_.areas.remove(item); break;
        case SceneCanvas::Mode::Check: break;
    }
    RefreshItems();
    status_label_->setText(QString("已删除属性“%1”，保存后生效").arg(item));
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
    if (working_.check.rect.width <= 0 || working_.check.rect.height <= 0) {
        working_.check.rect = cv::Rect(0, 0, img.cols, img.rows);
    }
    canvas_->SetScene(&working_);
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
        if (working_.check.rect.width <= 0 || working_.check.rect.height <= 0) {
            working_.check.rect = cv::Rect(0, 0, img.cols, img.rows);
        }
        canvas_->SetScene(&working_);
        status_label_->setText("已从游戏截取画面，可拖拽调整识别区域");
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误",
                              QString("截取失败: %1").arg(e.what()));
    }
}

} // namespace psh

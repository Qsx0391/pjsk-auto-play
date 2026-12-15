#include "main_window.h"
#include "no_wheel_widget.h"
#include "qt_log_sink.h"

#include <limits>

#include <QMessageBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QComboBox>
#include <QSettings>
#include <QCloseEvent>
#include <QFile>
#include <QDir>
#include <QTextEdit>
#include <QSplitter>
#include <QStackedWidget>
#include <QGroupBox>
#include <QScrollBar>
#include <QScrollArea>
#include <QApplication>
#include <QStatusBar>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QtConcurrentRun>

#include <spdlog/spdlog.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include "player/display_manager.h"
#include "scene/scene_editor.h"
#include "sus/trajectory_plot.h"

namespace {

constexpr int kMultiMaxLevelModeIndex = 2;
constexpr int kDefaultMultiMaxLevel = 30;

struct TrajectoryExportResult {
    QString error;
    int page_count = 0;
};

QSpinBox* CreateLoopCountSpin(QWidget* parent) {
    auto* spin = new psh::NoWheelWidget<QSpinBox>(parent);
    spin->setRange(0, (std::numeric_limits<int>::max)());
    spin->setSpecialValueText("不限");
    spin->setKeyboardTracking(false);
    return spin;
}

template <typename Tuple, std::size_t... I>
void addLabelAndComboImpl(QBoxLayout* parent, Tuple&& tup,
                          std::index_sequence<I...>) {
    auto addOne = [parent](const QString& text, QComboBox* combo) {
        auto* hlayout = new QHBoxLayout;
        hlayout->setSpacing(0);
        hlayout->setContentsMargins(0, 0, 0, 0);

        auto* label = new QLabel(text);
        hlayout->addWidget(label);
        hlayout->addWidget(combo, 1);

        parent->addLayout(hlayout);
    };

    (addOne(std::get<2 * I>(tup), std::get<2 * I + 1>(tup)), ...);
}

template <typename... Args>
void addLabelAndCombo(QBoxLayout* parent, Args&&... args) {
    static_assert(sizeof...(args) % 2 == 0, "参数必须成对出现: label, combo");
    auto tup = std::make_tuple(std::forward<Args>(args)...);
    constexpr size_t N = sizeof...(args) / 2;
    addLabelAndComboImpl(parent, tup, std::make_index_sequence<N>{});
}

} // namespace

namespace psh {

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    SetupUi();
    CreateConnections();
    LoadSettings();

    // 初始化日志系统
    auto qt_sink = std::make_shared<QtLogSink>(this);
    auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();

    auto logger = std::make_shared<spdlog::logger>(
        "main", spdlog::sinks_init_list{qt_sink, console_sink});
    logger->set_level(spdlog::level::info);
    spdlog::set_default_logger(logger);

    spdlog::info("PJSK Auto Play 已启动");

    // 连接 SusLoader 信号
    QObject::connect(
        &psh::SusLoader::Instance(), &psh::SusLoader::LoadStarted, this,
        [this]() {
            QMetaObject::invokeMethod(
                this, [this]() { sus_title_label_->setText("已加载: -"); },
                Qt::QueuedConnection);
        });
    QObject::connect(
        &psh::SusLoader::Instance(), &psh::SusLoader::SusUpdated, this,
        [this](std::shared_ptr<psh::SusLoader::SusResult> r) {
            QMetaObject::invokeMethod(
                this,
                [this, r]() {
                    sus_title_label_->setText("已加载: " + r->title +
                                              " 难度: " + r->difficulty);
                },
                Qt::QueuedConnection);
        });
    QObject::connect(
        &psh::SusLoader::Instance(), &psh::SusLoader::MatchesUpdated, this,
        [this](const std::vector<std::pair<SusLoader::SongInfo, double>>&
                   matches) {
            QMetaObject::invokeMethod(
                this,
                [this, matches]() {
                    sus_matches_cache_ = matches;

                    // 暂时阻塞信号，避免 clear() 触发 OnSusMatchSongChanged
                    sus_matches_combo_->blockSignals(true);
                    sus_matches_combo_->clear();
                    for (const auto& [song, sim] : matches) {
                        sus_matches_combo_->addItem(song.title);
                    }
                    sus_matches_combo_->blockSignals(false);

                    if (!matches.empty()) {
                        sus_matches_combo_->setCurrentIndex(0);
                        OnSusMatchSongChanged(0);
                    } else {
                        sus_match_diff_combo_->clear();
                    }
                },
                Qt::QueuedConnection);
        });
}

MainWindow::~MainWindow() = default;

void MainWindow::closeEvent(QCloseEvent* event) {
    if (auto_player_) {
        auto_player_->Stop();
    }
    if (story_reader_) {
        story_reader_->Stop();
    }
    SaveSettings();
    event->accept();
}

void MainWindow::LoadSettings() {
    QSettings settings("PJSKAutoPlay");

    mumu_path_edit_->setText(
        settings.value("mumu/path", kDefaultMumuPath).toString());
    mumu_inst_spin_->setValue(
        settings.value("mumu/instance", kDefaultMumuInstance).toInt());

    const auto& pc = PlayConfig{};
    cv_hit_delay_spin_->setValue(
        settings.value("play/cv_hit_delay", static_cast<int>(pc.cv_hit_delay.count())).toInt());
    sus_hit_delay_spin_->setValue(
        settings.value("play/sus_hit_delay", static_cast<int>(pc.sus_hit_delay.count())).toInt());
    sample_freq_spin_->setValue(
        settings.value("play/sample_freq", static_cast<int>(std::chrono::seconds{1} / pc.check_loop_delay))
            .toInt());

    img_show_checkbox_->setChecked(false);
    sus_mode_checkbox_->setChecked(
        settings.value("play/sus_mode", pc.sus_mode).toBool());
    const bool legacy_auto_hit_delay =
        settings.value("play/auto_cv_hit_delay", pc.auto_hit_delay).toBool() ||
        settings.value("play/auto_sus_hit_delay", pc.auto_hit_delay).toBool();
    auto_hit_delay_checkbox_->setChecked(
        settings.value("play/auto_hit_delay", legacy_auto_hit_delay).toBool());
    const int saved_speed_index = speed_factor_combo_->findText(
        settings.value("play/speed_factor").toString());
    speed_factor_combo_->setCurrentIndex(
        saved_speed_index >= 0
            ? saved_speed_index
            : speed_factor_combo_->findData(static_cast<int>(pc.speed_factor)));
    play_mode_combo_->setCurrentIndex(settings.value("play/mode", 0).toInt());
    play_loop_count_spin_->setValue(settings.value("play/loop_count", pc.loop_count).toInt());
    story_loop_count_spin_->setValue(settings.value("story/loop_count", 0).toInt());

    const int song_choice_index = multi_song_choice_combo_->findData(
        settings.value("multi/song_choice", GetSceneItemName(SceneItem::Random)));
    multi_song_choice_combo_->setCurrentIndex(song_choice_index >= 0 ? song_choice_index : 0);
    multi_mode_combo_->setCurrentIndex(settings.value("multi/mode", 0).toInt());
    multi_max_diff_combo_->setCurrentIndex(
        settings.value("multi/max_diff", 4).toInt());
    multi_max_level_spin_->setValue(
        settings.value("multi/max_level", kDefaultMultiMaxLevel).toInt());
}

void MainWindow::SaveSettings() {
    QSettings settings("PJSKAutoPlay");

    settings.setValue("mumu/path", mumu_path_edit_->text());
    settings.setValue("mumu/instance", mumu_inst_spin_->value());

    settings.setValue("play/cv_hit_delay", cv_hit_delay_spin_->value());
    settings.setValue("play/sus_hit_delay", sus_hit_delay_spin_->value());
    settings.setValue("play/sample_freq", sample_freq_spin_->value());
    settings.setValue("play/speed_factor", speed_factor_combo_->currentText());
    settings.setValue("play/sus_mode", sus_mode_checkbox_->isChecked());
    settings.setValue("play/auto_hit_delay", auto_hit_delay_checkbox_->isChecked());
    settings.setValue("play/mode", play_mode_combo_->currentIndex());
    settings.setValue("play/loop_count", play_loop_count_spin_->value());
    settings.setValue("story/loop_count", story_loop_count_spin_->value());

    settings.setValue("multi/song_choice", multi_song_choice_combo_->currentData());
    settings.setValue("multi/mode", multi_mode_combo_->currentIndex());
    settings.setValue("multi/max_diff", multi_max_diff_combo_->currentIndex());
    settings.setValue("multi/max_level", multi_max_level_spin_->value());
}

void MainWindow::SetupUi() {
    central_widget_ = new QWidget(this);
    setCentralWidget(central_widget_);

    main_splitter_ = new QSplitter(Qt::Horizontal, central_widget_);
    auto main_layout = new QHBoxLayout(central_widget_);
    main_layout->setContentsMargins(8, 8, 8, 8);
    main_layout->addWidget(main_splitter_);

    // ================= 左侧 =================
    auto left_scroll = new QScrollArea();
    left_scroll->setWidgetResizable(true);
    auto left_container = new QWidget();
    auto left_layout = new QVBoxLayout(left_container);
    left_layout->setSpacing(12); // group 之间留空隙
    left_scroll->setWidget(left_container);

    // ---- 模拟器设置 ----
    auto mumu_group = new QGroupBox("mumu模拟器设置");
    auto mumu_layout = new QFormLayout(mumu_group);
    mumu_layout->setLabelAlignment(Qt::AlignRight);

    auto mumu_path_layout = new QHBoxLayout();
    mumu_path_edit_ =
        new QLineEdit("E:/Program Files/Netease/MuMu Player 12", this);
    mumu_path_button_ = new QPushButton("浏览...", this);
    mumu_path_layout->addWidget(mumu_path_edit_);
    mumu_path_layout->addWidget(mumu_path_button_);
    mumu_layout->addRow("安装路径：", mumu_path_layout);

    mumu_inst_spin_ = new NoWheelWidget<QSpinBox>(this);
    mumu_inst_spin_->setRange(0, 1024);
    mumu_layout->addRow("实例编号：", mumu_inst_spin_);
    left_layout->addWidget(mumu_group);

    // ---- 自动打歌 ----
    auto config_group = new QGroupBox("自动打歌");
    auto config_layout = new QFormLayout(config_group);
    config_layout->setLabelAlignment(Qt::AlignRight);

    cv_hit_delay_spin_ = new NoWheelWidget<QSpinBox>(this);
    cv_hit_delay_spin_->setRange(-1000, 1000);
    config_layout->addRow("CV 点击延迟(ms)：", cv_hit_delay_spin_);

    sus_hit_delay_spin_ = new NoWheelWidget<QSpinBox>(this);
    sus_hit_delay_spin_->setRange(-1000, 1000);
    config_layout->addRow("SUS 点击延迟(ms)：", sus_hit_delay_spin_);

    sample_freq_spin_ = new NoWheelWidget<QSpinBox>(this);
    sample_freq_spin_->setRange(1, 1000);
    sample_freq_spin_->setValue(50);
    config_layout->addRow("检查频率(Hz)：", sample_freq_spin_);

    speed_factor_combo_ = new NoWheelWidget<QComboBox>(this);
    speed_factor_combo_->addItem("10.00", static_cast<int>(SpeedFactor::kSpeed10x));
    speed_factor_combo_->addItem("11.00", static_cast<int>(SpeedFactor::kSpeed11x));
    speed_factor_combo_->addItem("12.00", static_cast<int>(SpeedFactor::kSpeed12x));
    config_layout->addRow("流速：", speed_factor_combo_);

    play_mode_combo_ = new NoWheelWidget<QComboBox>(this);
    play_mode_combo_->addItems({"单次", "单人模式", "协力模式"});
    config_layout->addRow("游戏模式：", play_mode_combo_);
    play_loop_count_spin_ = CreateLoopCountSpin(this);
    config_layout->addRow("循环次数：", play_loop_count_spin_);
    play_loop_count_spin_->setEnabled(false);
    connect(play_mode_combo_, &QComboBox::currentIndexChanged, this, [this] {
        play_loop_count_spin_->setEnabled(GetCurrentPlayMode() != PlayMode::kOnce);
    });
    connect(play_loop_count_spin_, &QSpinBox::valueChanged, this, [this](int count) {
        if (auto_player_) {
            auto_player_->SetLoopCount(count);
        }
    });

    auto config_checkbox_layout = new QHBoxLayout();
    sus_mode_checkbox_ = new QCheckBox("启用 SUS 模式", this);
    img_show_checkbox_ = new QCheckBox("显示画面", this);
    config_checkbox_layout->addWidget(sus_mode_checkbox_);
    config_checkbox_layout->addWidget(img_show_checkbox_);
    auto_hit_delay_checkbox_ = new QCheckBox("自动调整延迟", this);
    config_checkbox_layout->addWidget(auto_hit_delay_checkbox_);
    config_checkbox_layout->addStretch();
    config_layout->addRow(config_checkbox_layout);

    auto start_stop_layout = new QHBoxLayout();
    start_button_ = new QPushButton("开始", this);
    stop_button_ = new QPushButton("停止", this);
    stop_button_->setEnabled(false);
    start_stop_layout->addWidget(start_button_);
    start_stop_layout->addWidget(stop_button_);
    config_layout->addRow(start_stop_layout);

    left_layout->addWidget(config_group);

    // ---- 协力控制 ----
    auto multi_group = new QGroupBox("协力控制");
    auto* multi_group_layout = new QVBoxLayout(multi_group);
    auto* song_choice_layout = new QHBoxLayout;
    multi_song_choice_combo_ = new NoWheelWidget<QComboBox>(this);
    multi_song_choice_combo_->addItem("随机选取", GetSceneItemName(SceneItem::Random));
    multi_song_choice_combo_->addItem("确定当前歌曲", GetSceneItemName(SceneItem::Choose));
    addLabelAndCombo(song_choice_layout, "歌曲选择：", multi_song_choice_combo_);
    multi_group_layout->addLayout(song_choice_layout);

    auto* multi_layout = new QHBoxLayout;
    multi_group_layout->addLayout(multi_layout);
    multi_mode_combo_ = new NoWheelWidget<QComboBox>(this);
    multi_mode_combo_->addItems({"固定难度", "自动选择", "按最大等级"});
    multi_max_diff_combo_ = new NoWheelWidget<QComboBox>(this);
    multi_max_diff_combo_->addItems(
        {"Easy", "Normal", "Hard", "Expert", "Master", "Append"});
    multi_max_diff_combo_->setCurrentIndex(2);
    multi_max_level_spin_ = new NoWheelWidget<QSpinBox>(this);
    multi_max_level_spin_->setRange(1, 99);
    multi_max_level_spin_->setValue(kDefaultMultiMaxLevel);

    addLabelAndCombo(multi_layout, "难度选择：", multi_mode_combo_);
    auto* limit_label = new QLabel("最大难度：", this);
    auto* limit_inputs = new QStackedWidget(this);
    limit_inputs->addWidget(multi_max_diff_combo_);
    limit_inputs->addWidget(multi_max_level_spin_);
    multi_layout->addWidget(limit_label);
    multi_layout->addWidget(limit_inputs, 1);
    connect(multi_mode_combo_, &QComboBox::currentIndexChanged, this,
            [this, limit_label, limit_inputs](int index) {
                const bool by_level = index == kMultiMaxLevelModeIndex;
                limit_label->setText(by_level ? "最大等级：" : "最大难度：");
                limit_inputs->setCurrentWidget(by_level
                    ? static_cast<QWidget*>(multi_max_level_spin_)
                    : multi_max_diff_combo_);
            });
    left_layout->addWidget(multi_group);

    // ---- 场景识别 ----
    auto scenes_group = new QGroupBox("场景识别");
    auto scenes_layout = new QHBoxLayout(scenes_group);
    scenes_edit_button_ = new QPushButton("场景编辑", this);
    scenes_reload_button_ = new QPushButton("重新加载场景", this);
    scenes_layout->addWidget(scenes_edit_button_);
    scenes_layout->addWidget(scenes_reload_button_);
    left_layout->addWidget(scenes_group);

    // ---- 自动阅读 ----
    auto story_group = new QGroupBox("自动阅读");
    auto story_layout = new QHBoxLayout(story_group);
    story_loop_count_spin_ = CreateLoopCountSpin(this);
    connect(story_loop_count_spin_, &QSpinBox::valueChanged, this, [this](int count) {
        if (story_reader_) {
            story_reader_->SetLoopCount(count);
        }
    });
    story_layout->addWidget(new QLabel("循环次数：", this));
    story_layout->addWidget(story_loop_count_spin_, 1);
    story_start_button_ = new QPushButton("开始", this);
    story_stop_button_ = new QPushButton("停止", this);
    story_stop_button_->setEnabled(false);
    story_layout->addWidget(story_start_button_);
    story_layout->addWidget(story_stop_button_);
    left_layout->addWidget(story_group);

    // ---- SUS 加载 ----
    auto sus_group = new QGroupBox("SUS 加载");
    auto sus_layout = new QVBoxLayout(sus_group);
    sus_title_label_ = new QLabel("已加载: -", this);
    // 手动输入歌名
    auto sus_name_layout = new QHBoxLayout();
    sus_name_edit_ = new QLineEdit(this);
    sus_name_edit_->setPlaceholderText("请输入歌曲名...");
    sus_load_by_name_button_ = new QPushButton("搜索", this);
    sus_name_layout->addWidget(sus_name_edit_, 3);
    sus_name_layout->addWidget(sus_load_by_name_button_, 1);
    sus_layout->addLayout(sus_name_layout);
    sus_matches_combo_ = new NoWheelWidget<QComboBox>(this);
    sus_match_diff_combo_ = new NoWheelWidget<QComboBox>(this);
    sus_reload_button_ = new QPushButton("重新加载", this);
    sus_refresh_songs_button_ = new QPushButton("刷新曲库缓存", this);

    auto sus_controls_layout = new QHBoxLayout();
    sus_controls_layout->addWidget(new QLabel("候选："));
    sus_controls_layout->addWidget(sus_matches_combo_, 3);
    sus_controls_layout->addWidget(new QLabel("难度："));
    sus_controls_layout->addWidget(sus_match_diff_combo_, 1);
    sus_layout->addLayout(sus_controls_layout);

    sus_layout->addWidget(sus_title_label_);

    auto sus_buttons_layout = new QHBoxLayout();
    sus_buttons_layout->addWidget(sus_refresh_songs_button_);
    sus_buttons_layout->addWidget(sus_reload_button_);
    sus_export_trajectory_button_ = new QPushButton("导出轨迹图", this);
    sus_buttons_layout->addWidget(sus_export_trajectory_button_);
    sus_layout->addLayout(sus_buttons_layout);
    connect(sus_export_trajectory_button_, &QPushButton::clicked,
            this, &MainWindow::OnExportSusTrajectoryClicked);

    left_layout->addWidget(sus_group);

    // ---- 状态 ----
    status_label_ = new QLabel("状态: 未开始", this);
    left_layout->addWidget(status_label_);
    left_layout->addStretch();

    // ================= 右侧日志 =================
    auto right_widget = new QWidget();
    auto right_layout = new QVBoxLayout(right_widget);

    auto log_control_layout = new QHBoxLayout();
    log_control_layout->addWidget(new QLabel("日志级别"));
    log_level_combo_ = new NoWheelWidget<QComboBox>(this);
    log_level_combo_->addItems({"Debug", "Info", "Warn", "Error"});
    log_level_combo_->setCurrentText("Info");
    clear_log_button_ = new QPushButton("清除日志", this);
    log_control_layout->addWidget(log_level_combo_);
    log_control_layout->addStretch();
    log_control_layout->addWidget(clear_log_button_);
    right_layout->addLayout(log_control_layout);

    log_display_ = new QPlainTextEdit(this);
    log_display_->setReadOnly(true);
    log_display_->setFont(QFont("Consolas", 9));
    right_layout->addWidget(log_display_, 1);

    // ================= 拼接到主分割器 =================
    main_splitter_->addWidget(left_scroll);
    main_splitter_->addWidget(right_widget);
    main_splitter_->setStretchFactor(0, 0);
    main_splitter_->setStretchFactor(1, 1);
    main_splitter_->setSizes({440, 560});

    setWindowTitle("PJSK Auto Play");
    setMinimumSize(900, 600);
}

void MainWindow::CreateConnections() {
    connect(start_button_, &QPushButton::clicked, this,
            &MainWindow::OnStartButtonClicked);
    connect(stop_button_, &QPushButton::clicked, this,
            &MainWindow::OnStopButtonClicked);
    connect(story_start_button_, &QPushButton::clicked, this,
            &MainWindow::OnStoryStartButtonClicked);
    connect(story_stop_button_, &QPushButton::clicked, this,
            &MainWindow::OnStoryStopButtonClicked);
    connect(mumu_path_button_, &QPushButton::clicked, this,
            &MainWindow::OnMumuPathButtonClicked);
    connect(sus_mode_checkbox_, &QCheckBox::toggled, this,
            [this](bool checked) {});

    connect(img_show_checkbox_, &QCheckBox::toggled, this,
            &MainWindow::OnImgShowChanged);
    connect(&DisplayManager::Instance(), &DisplayManager::displayOff, this,
            [this] { img_show_checkbox_->setChecked(false); }, Qt::QueuedConnection);

    connect(log_level_combo_,
            QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &MainWindow::OnLogLevelChanged);
    connect(clear_log_button_, &QPushButton::clicked, this,
            &MainWindow::OnClearLogClicked);


    connect(sus_reload_button_, &QPushButton::clicked, this, [this]() {
        int idx = sus_matches_combo_->currentIndex();
        if (idx < 0 || idx >= static_cast<int>(sus_matches_cache_.size()))
            return;
        const auto& song = sus_matches_cache_[idx];
        const QString diff = sus_match_diff_combo_->currentText();
        psh::SusLoader::LoadSusByName(song.first.title, diff, false, true);
    });

    connect(sus_refresh_songs_button_, &QPushButton::clicked, this, [this]() {
        status_label_->setText("状态: 正在刷新曲库缓存...");
        psh::SusLoader::RefreshSongsCache();
        QTimer::singleShot(std::chrono::seconds{1}, this,
                           [this]() { status_label_->setText("就绪"); });
    });

    // 手动按歌名加载：按钮点击与回车
    connect(sus_load_by_name_button_, &QPushButton::clicked, this,
            &MainWindow::OnSusLoadByNameClicked);
    connect(sus_name_edit_, &QLineEdit::returnPressed, this,
            &MainWindow::OnSusLoadByNameClicked);

    connect(sus_matches_combo_,
            QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &MainWindow::OnSusMatchSongChanged);

    connect(scenes_reload_button_, &QPushButton::clicked, this,
            &MainWindow::OnScenesReloadClicked);
    connect(scenes_edit_button_, &QPushButton::clicked, this,
            &MainWindow::OnSceneEditorClicked);
}

void MainWindow::OnMumuPathButtonClicked() {
    QString dir = QFileDialog::getExistingDirectory(
        this, "选择模拟器目录", mumu_path_edit_->text(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);

    if (!dir.isEmpty()) {
        mumu_path_edit_->setText(dir);
    }
}

void MainWindow::OnImgShowChanged(bool checked) {
    if (auto_player_) {
        if (checked) {
            DisplayManager::StartDisplay();
        } else {
            DisplayManager::StopDisplay();
        }
    }
}

PlayConfig MainWindow::GetPlayConfig() const {
    PlayConfig pc{};
    pc.hold_cnt = 6;
    pc.check_loop_delay = Milliseconds{1000} / sample_freq_spin_->value();
    pc.cv_hit_delay = Milliseconds{cv_hit_delay_spin_->value()};
    pc.sus_hit_delay = Milliseconds{sus_hit_delay_spin_->value()};
    pc.speed_factor = GetCurrentSpeedFactor();
    pc.sus_mode = sus_mode_checkbox_->isChecked();
    pc.auto_hit_delay = auto_hit_delay_checkbox_->isChecked();
    pc.loop_count = play_loop_count_spin_->value();
    pc.multi_song_choice_button =
        multi_song_choice_combo_->currentData().toString() == GetSceneItemName(SceneItem::Choose)
            ? SceneItem::Choose
            : SceneItem::Random;
    pc.auto_select = multi_mode_combo_->currentIndex() == 1;
    if (multi_mode_combo_->currentIndex() == kMultiMaxLevelModeIndex) {
        pc.max_level = multi_max_level_spin_->value();
    }

    switch (multi_max_diff_combo_->currentIndex()) {
        case 0: pc.max_diff = SongDifficulty::kEasy; break;
        case 1: pc.max_diff = SongDifficulty::kNormal; break;
        case 2: pc.max_diff = SongDifficulty::kHard; break;
        case 3: pc.max_diff = SongDifficulty::kExpert; break;
        case 4: pc.max_diff = SongDifficulty::kMaster; break;
        case 5: pc.max_diff = SongDifficulty::kAppend; break;
    }

    return pc;
}

SpeedFactor MainWindow::GetCurrentSpeedFactor() const {
    return static_cast<SpeedFactor>(speed_factor_combo_->currentData().toInt());
}

PlayMode MainWindow::GetCurrentPlayMode() const {
    int index = play_mode_combo_->currentIndex();
    switch (index) {
        case 0: return PlayMode::kOnce;
        case 1: return PlayMode::kSolo;
        case 2: return PlayMode::kMulti;
        default: return PlayMode::kOnce;
    }
}

void MainWindow::InitAutoPlayer() {
    InitMumuClient();
    auto_player_ = std::make_unique<AutoPlayer>(
        *touch_controller_, *mumu_client_, GetCurrentPlayMode(), GetPlayConfig());
    connect(auto_player_.get(), &AutoPlayer::playStopped, this,
            &MainWindow::UpdateUiOnStopped, Qt::QueuedConnection);
    connect(auto_player_.get(), &AutoPlayer::songFinishedOrHpDepleted, this,
            [this] { ShowNotification(tr("检测到歌曲已完成或 HP 为零。")); },
            Qt::QueuedConnection);
}

void MainWindow::InitMumuClient() {
    if (!mumu_client_) {
        auto client = std::make_unique<MumuClient>(
            mumu_path_edit_->text(), mumu_inst_spin_->value(),
            MumuClient::kDefaultPackageName);
        if (!client->IsInitialized()) {
            throw std::runtime_error("MuMu 连接或截图初始化失败，请检查模拟器路径、实例编号和运行状态。");
        }
        touch_controller_ = std::make_unique<TouchController>(*client);
        mumu_client_ = std::move(client);
        spdlog::info("Touch controller ready: {} slots", touch_controller_->SlotCapacity());
    }
}

void MainWindow::InitStoryReader() {
    if (!story_reader_) {
        InitMumuClient();
        story_reader_ = std::make_unique<StoryAutoReader>(
            *touch_controller_, *mumu_client_);

        connect(story_reader_.get(), &StoryAutoReader::stopped, this,
                [this]() {
                    story_start_button_->setEnabled(true);
                    story_stop_button_->setEnabled(false);
                    ShowNotification(tr("故事自动阅读已停止"));
                },
                Qt::QueuedConnection);
    }
}

void MainWindow::UpdateUiOnStarted() {
    SetPlaySettingsEnabled(false);
    start_button_->setEnabled(false);
    stop_button_->setEnabled(true);
    scenes_reload_button_->setEnabled(false);
    scenes_edit_button_->setEnabled(false);
    status_label_->setText("运行中...");
}

void MainWindow::UpdateUiOnStopped() {
    SetPlaySettingsEnabled(true);
    start_button_->setEnabled(true);
    stop_button_->setEnabled(false);
    scenes_reload_button_->setEnabled(true);
    scenes_edit_button_->setEnabled(true);
    status_label_->setText("就绪");
    ShowNotification(tr("自动打歌已停止"));
}

void MainWindow::ShowNotification(const QString& message) {
    if (!QSystemTrayIcon::isSystemTrayAvailable() ||
        !QSystemTrayIcon::supportsMessages()) {
        statusBar()->showMessage(message, 10000);
        QApplication::alert(this, 10000);
        return;
    }

    if (!notification_tray_) {
        const auto icon = windowIcon().isNull()
            ? style()->standardIcon(QStyle::SP_ComputerIcon)
            : windowIcon();
        notification_tray_ = new QSystemTrayIcon(icon, this);
        notification_tray_->setToolTip(windowTitle());
        notification_tray_->show();
    }
    notification_tray_->showMessage(windowTitle(), message,
                                    QSystemTrayIcon::Information, 10000);
}

void MainWindow::SetPlaySettingsEnabled(bool enabled) {
    QWidget* const settings[] = {
        cv_hit_delay_spin_, sus_hit_delay_spin_, sample_freq_spin_,
        speed_factor_combo_, play_mode_combo_, sus_mode_checkbox_,
        auto_hit_delay_checkbox_, multi_mode_combo_, multi_max_diff_combo_,
        multi_max_level_spin_, multi_song_choice_combo_,
    };
    for (auto* widget : settings) {
        widget->setEnabled(enabled);
    }
}

void MainWindow::OnStartButtonClicked() {
    if (!start_button_->isEnabled()) {
        return;
    }
    try {
        InitAutoPlayer();
        if (!auto_player_->Start()) {
            throw std::runtime_error("自动打歌启动失败");
        }
        UpdateUiOnStarted();
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误",
                              QString("启动失败: %1").arg(e.what()));
    }
}

void MainWindow::OnStopButtonClicked() {
    try {
        if (auto_player_) {
            auto_player_->Stop();
        }
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误",
                              QString("停止失败: %1").arg(e.what()));
    }
}

void MainWindow::AddLogMessage(const QString& message) {
    // 添加时间戳（如果消息中没有的话）
    log_display_->appendPlainText(message.trimmed());

    // 自动滚动到底部
    QScrollBar* scrollBar = log_display_->verticalScrollBar();
    scrollBar->setValue(scrollBar->maximum());
}

void MainWindow::OnLogLevelChanged() {
    QString level = log_level_combo_->currentText();
    spdlog::level::level_enum spdlog_level = spdlog::level::info;

    if (level == "Debug") {
        spdlog_level = spdlog::level::debug;
    } else if (level == "Info") {
        spdlog_level = spdlog::level::info;
    } else if (level == "Warn") {
        spdlog_level = spdlog::level::warn;
    } else if (level == "Error") {
        spdlog_level = spdlog::level::err;
    }

    spdlog::set_level(spdlog_level);
    spdlog::info("日志级别已更改为: {}", level.toStdString());
}

void MainWindow::OnClearLogClicked() {
    log_display_->clear();
    spdlog::info("日志已清除");
}

void MainWindow::OnStoryStartButtonClicked() {
    try {
        InitStoryReader();
        if (!story_reader_->Start(story_loop_count_spin_->value())) {
            throw std::runtime_error("故事自动阅读启动失败");
        }
        // 启动成功后更新按钮状态
        story_start_button_->setEnabled(false);
        story_stop_button_->setEnabled(true);
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误",
                              QString("启动失败: %1").arg(e.what()));
    }
}

void MainWindow::OnStoryStopButtonClicked() {
    try {
        if (story_reader_) {
            story_reader_->Stop();
        }
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误",
                              QString("停止失败: %1").arg(e.what()));
    }
}

void MainWindow::OnSusLoadByNameClicked() {
    const QString song = sus_name_edit_->text().trimmed();
    if (song.isEmpty()) {
        QMessageBox::warning(this, "提示", "请输入歌名");
        return;
    }
    status_label_->setText("状态: 正在按歌名加载...");
    psh::SusLoader::LoadSusByName(song, "", false, false);
}

void MainWindow::OnExportSusTrajectoryClicked() {
    const auto sus_path = QFileDialog::getOpenFileName(
        this, "选择 SUS 谱面", {}, "SUS 谱面 (*.sus)");
    if (sus_path.isEmpty()) return;

    const QFileInfo sus_info(sus_path);
    const auto default_path = sus_info.dir().filePath(sus_info.completeBaseName() + "-轨迹.png");
    auto png_path = QFileDialog::getSaveFileName(
        this, "保存轨迹图", default_path, "PNG 图片 (*.png)");
    if (png_path.isEmpty()) return;
    if (QFileInfo(png_path).suffix().isEmpty()) png_path += ".png";

    sus_export_trajectory_button_->setEnabled(false);
    statusBar()->showMessage("正在导出轨迹图…");
    auto* watcher = new QFutureWatcher<TrajectoryExportResult>(this);
    connect(watcher, &QFutureWatcher<TrajectoryExportResult>::finished, this,
            [this, watcher, png_path] {
        watcher->deleteLater();
        sus_export_trajectory_button_->setEnabled(true);
        const auto result = watcher->result();
        if (result.error.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("已导出 %1 张轨迹图，首张保存到 %2")
                                         .arg(result.page_count).arg(png_path), 6000);
        } else {
            statusBar()->clearMessage();
            QMessageBox::warning(this, "轨迹图导出失败", result.error);
        }
    });
    watcher->setFuture(QtConcurrent::run([sus_path, png_path] {
        TrajectoryExportResult result;
        try {
            result.error = ExportSusTrajectoryPlot(sus_path, png_path, &result.page_count);
        } catch (const std::exception& error) {
            result.error = QStringLiteral("导出轨迹图时出错。%1").arg(QString::fromUtf8(error.what()));
        }
        return result;
    }));
}

void MainWindow::OnSusMatchSongChanged(int index) {
    if (index < 0 || index >= static_cast<int>(sus_matches_cache_.size())) {
        sus_match_diff_combo_->clear();
        return;
    }

    sus_match_diff_combo_->blockSignals(true);

    sus_match_diff_combo_->clear();
    const auto& song_info = sus_matches_cache_[index].first;
    for (const auto& diff : song_info.difficulties) {
        sus_match_diff_combo_->addItem(diff);
    }

    sus_match_diff_combo_->blockSignals(false);
}

void MainWindow::OnScenesReloadClicked() {
    try {
        Scenes::Reload();
        status_label_->setText("场景识别已重新加载");
        spdlog::info("场景识别配置已重新加载");
    } catch (const std::exception& e) {
        QMessageBox::critical(
            this, "错误", QString("场景重载失败: %1").arg(e.what()));
    }
}

void MainWindow::OnSceneEditorClicked() {
    try {
        InitMumuClient();
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "错误", QString::fromUtf8(e.what()));
        return;
    }
    SceneEditorDialog dlg(mumu_client_.get(), this);
    dlg.exec();
}

} // namespace psh

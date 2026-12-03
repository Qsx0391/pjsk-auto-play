#include "player/auto_player.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

#include <spdlog/spdlog.h>

#include <QApplication>
#include <QMessageBox>
#include <QMetaObject>
#include <Qt>
#include <MikuMikuWorld/ScoreConverter.h>

#include "common/time_utils.h"
#include "common/finalizer.hpp"
#include "common/interruptible_wait.h"
#include "common/cv_utils.h"
#include "sus/score_touch.h"
#include "sus/sus_loader.h"
#include "player/display_manager.h"
#include "player/song_utils.h"
#include "scene/scene_navigation.h"
#include "scene/scene_stability.h"

namespace MMW = MikuMikuWorld;

namespace {
using namespace psh;

class HitDelayCalibration {
public:
    HitDelayCalibration(const char* mode, int base_delay_ms, cv::Point judgment_point)
        : mode_(mode), base_delay_ms_(base_delay_ms), judgment_point_(judgment_point) {}

    int Update(const Frame& frame) {
        const Judgment judgment = ReadJudgment(frame.img);
        if (judgment == Judgment::None) {
            // Require two clear frames to rearm the same color.
            if (clear_frames_ < hit_delay::kClearFramesToRearm &&
                ++clear_frames_ == hit_delay::kClearFramesToRearm) {
                visible_judgment_ = Judgment::None;
            }
        } else {
            clear_frames_ = 0;
            if (judgment != visible_judgment_) {
                visible_judgment_ = judgment;
                ObserveJudgment(judgment, frame.capture_time_ms);
            }
        }
        return base_delay_ms_ + correction_ms_;
    }

private:
    enum class Judgment { None, Fast, Late };

    Judgment ReadJudgment(const cv::Mat& image) const {
        if (image.type() != CV_8UC3 || judgment_point_.x < 0 ||
            judgment_point_.y < 0 || judgment_point_.x >= image.cols ||
            judgment_point_.y >= image.rows) {
            return Judgment::None;
        }

        const auto color = image.at<cv::Vec3b>(judgment_point_);
        if (color == hit_delay::kFastColorBgr) {
            return Judgment::Fast;
        }
        if (color == hit_delay::kLateColorBgr) {
            return Judgment::Late;
        }
        return Judgment::None;
    }

    void ObserveJudgment(Judgment judgment, int64_t capture_time_ms) {
        if (judgment != last_judgment_ ||
            capture_time_ms - last_judgment_time_ms_ >= hit_delay::kJudgmentTimeoutMs) {
            streak_ = 0;
        }
        last_judgment_ = judgment;
        last_judgment_time_ms_ = capture_time_ms;
        if (++streak_ < hit_delay::kRequiredJudgments) {
            return;
        }

        streak_ = 0;
        const bool fast = judgment == Judgment::Fast;
        const int step_ms = fast ? hit_delay::kCorrectionStepMs
                                 : -hit_delay::kCorrectionStepMs;
        const int next_correction_ms = std::clamp(
            correction_ms_ + step_ms,
            -hit_delay::kMaxCorrectionMs, hit_delay::kMaxCorrectionMs);
        if (next_correction_ms != correction_ms_) {
            correction_ms_ = next_correction_ms;
            spdlog::info("{} hit delay: {} x{}, correction {:+d} ms, delay {} ms",
                         mode_, fast ? "FAST" : "LATE", hit_delay::kRequiredJudgments,
                         correction_ms_, base_delay_ms_ + correction_ms_);
        }
    }

    const char* mode_;
    int base_delay_ms_;
    cv::Point judgment_point_;
    int correction_ms_ = 0;
    Judgment visible_judgment_ = Judgment::None;
    Judgment last_judgment_ = Judgment::None;
    int64_t last_judgment_time_ms_ = 0;
    int clear_frames_ = 0;
    int streak_ = 0;
};

void FillExecutorByScoreTouch(TouchExecutor& executor,
                              const ScoreTouch& score_touch,
                              const HorizontalSegment& hit_line) {
    constexpr double kLaneCount = 12.0;
    for (const auto& note : score_touch.notes) {
        cv::Point pos = hit_line.PosOf(note.lane / kLaneCount);
        if (note.flick == MMW::FlickType::None) {
            executor.TouchTap(note.delay_ms, pos, kTapDurationMs);
        } else {
            executor.TouchSlide(note.delay_ms + kSlideDelayMs, pos,
                                pos + cv::Point{0, kSlideMoveDY},
                                kSlideDurationMs, kSlideStepDelayMs, 1.0, 1.0);
        }
    }
    for (const auto& hold : score_touch.holds) {
        TouchTaskStream tasks;
        if (hold.start.flick == MMW::FlickType::None) {
            tasks.AddTask(hold.start.delay_ms, TouchAction::Down,
                          hit_line.PosOf(hold.start.lane / kLaneCount));
        } else {
            tasks.AddSlide(hold.start.delay_ms + kSlideDelayMs,
                           hit_line.PosOf(hold.start.lane / kLaneCount) -
                               cv::Point{0, kSlideMoveDY},
                           hit_line.PosOf(hold.start.lane / kLaneCount),
                           kSlideDurationMs, kSlideStepDelayMs, 1.0, 1.0, true,
                           false);
        }
        for (const auto& step : hold.steps) {
            tasks.AddTask(step.delay_ms, TouchAction::Move,
                          hit_line.PosOf(step.lane / kLaneCount));
        }
        if (hold.end.flick == MMW::FlickType::None) {
            tasks.AddTask(hold.end.delay_ms, TouchAction::Up, {});
        } else {
            tasks.AddSlide(hold.end.delay_ms + kHoldEndSlideDelayMs,
                           hit_line.PosOf(hold.end.lane / kLaneCount),
                           hit_line.PosOf(hold.end.lane / kLaneCount) +
                               cv::Point{0, kSlideMoveDY},
                           kSlideDurationMs, kSlideStepDelayMs, 1.0, 1.0, false,
                           true);
        }
        executor.Execute(std::move(tasks));
    }
}

} // namespace

namespace psh {

AutoPlayer::AutoPlayer(TouchController& touch, IScreen& screen,
                       PlayMode mode, const PlayConfig& play_config, QObject* parent)
    : QObject(parent), screen_(screen), touch_(touch), mode_(mode), pc_(play_config),
      loop_count_(play_config.loop_count) {}

AutoPlayer::~AutoPlayer() { Stop(); }

bool AutoPlayer::Start() {
    if (run_flag_.exchange(true, std::memory_order_acq_rel)) {
        spdlog::warn("Auto play already running");
        return false;
    }
    if (play_worker_.joinable()) {
        play_worker_.join();
    }
    play_worker_ = std::thread(&AutoPlayer::MainLoop, this);
    return true;
}

void AutoPlayer::Stop() {
    run_flag_.store(false, std::memory_order_release);
    if (play_worker_.joinable()) {
        play_worker_.join();
    }
}

void AutoPlayer::StartHoldTouch(TouchExecutor& executor,
                                HorizontalSegment hit_line) const {
    int n = pc_.hold_cnt;
    auto hold_ranges = hit_line.Split(n);
    for (int i = 0; i < n; ++i) {
        cv::Point pos = hold_ranges[i].PosOf(0.5);
        TouchTaskStream task_stream;
        task_stream.AddTask(0, TouchAction::Down, pos);
        executor.Execute(std::move(task_stream));
    }
}

void AutoPlayer::UpdateFrame() {
    frame_ = screen_.GetFrame();
}

void AutoPlayer::ExecuteTouch(TouchExecutor& executor, const Note& note,
                              int hit_delay_ms) const {
    const auto earliest = GetCurrentTimeMs() - (note.IsHoldEnd() ? kHoldDelayMs : 0);
    const auto real_hit_time = std::max(note.hit_time_ms + hit_delay_ms,
                                        earliest);
    if (note.IsHoldEnd() && note.is_slide) {
        TouchTaskStream task_stream;
        task_stream.AddTask(real_hit_time + kHoldDelayMs, TouchAction::Down,
                            note.hit_pos);
        task_stream.AddSlide(real_hit_time + kHoldEndSlideDelayMs, note.hit_pos,
                             note.hit_pos + cv::Point{0, kSlideMoveDY},
                             kSlideDurationMs, kSlideStepDelayMs, 1.0, 1.0,
                             false, true);
        executor.Execute(task_stream);
    } else if (note.is_slide) {
        executor.TouchSlide(real_hit_time, note.hit_pos,
                            note.hit_pos + cv::Point{0, kSlideMoveDY},
                            kSlideDurationMs, kSlideStepDelayMs, 1.0, 1.0);
    } else if (note.IsHoldEnd()) {
        executor.TouchTap(real_hit_time + kHoldDelayMs, note.hit_pos,
                          -kHoldDelayMs);
    } else {
        executor.TouchTap(real_hit_time, note.hit_pos, kTapDurationMs);
    }
}

void AutoPlayer::MainLoop() {
    try {
        multi_sus_request_.reset();
        spdlog::info("Start auto play");
        Finalizer finalizer([this]() {
            run_flag_.store(false, std::memory_order_release);
            emit playStopped();
            spdlog::info("Stop auto play");
        });

        using namespace std::chrono_literals;
        const auto running = [this] { return InterruptibleWait(run_flag_); };

        std::vector<SceneId> candidates;
        switch (mode_) {
        case PlayMode::kOnce:
            candidates = {SceneId::SoloSongPlaying, SceneId::MultiSongPlaying,
                          SceneId::SoloSongConfirm, SceneId::MultiSongConfirm,
                          SceneId::ChallengeSongConfirm};
            break;
        case PlayMode::kSolo:
            candidates = {SceneId::SoloSongPlaying, SceneId::SoloSongConfirm, SceneId::SoloSongChoosing,
                          SceneId::MainMenu, SceneId::LiveMenu, SceneId::MemberMenu};
            break;
        case PlayMode::kMulti:
            candidates = {SceneId::MultiSongPlaying, SceneId::MultiSongConfirm, SceneId::MultiModeChoosing,
                          SceneId::MultiSongChoosing, SceneId::MainMenu,
                          SceneId::LiveMenu, SceneId::MemberMenu};
            break;
        }

        std::uint64_t completed_rounds = 0;
        while (running()) {
            const auto capture = [this] {
                UpdateFrame();
                return frame_.img;
            };
            const auto interrupted = [&] { return !running(); };

            SceneStability stability(interrupted);
            const auto scene = stability.WaitForMatch(candidates, capture, 15s);
            std::optional<SceneItem> button;
            if (scene && !interrupted()) {
                spdlog::info("Detected scene: {}", scene->name.toStdString());
                switch (scene->id) {
                case SceneId::SoloSongPlaying:
                case SceneId::MultiSongPlaying:
                    if (!PlayScene(*scene)) {
                        return;
                    }
                    ++completed_rounds;
                    if (const int limit = loop_count_.load(std::memory_order_relaxed);
                        limit > 0 && completed_rounds >= static_cast<std::uint64_t>(limit)) {
                        spdlog::info("Auto play completed {} rounds", completed_rounds);
                        return;
                    }
                    continue;
                case SceneId::MainMenu:
                    button = SceneItem::Live;
                    break;
                case SceneId::LiveMenu:
                    button = mode_ == PlayMode::kSolo ? SceneItem::SoloLive : SceneItem::MultiLive;
                    break;
                case SceneId::MemberMenu:
                    button = SceneItem::Exit;
                    break;
                case SceneId::SoloSongChoosing:
                    button = SceneItem::Confirm;
                    break;
                case SceneId::MultiModeChoosing:
                    button = SceneItem::Veteran;
                    break;
                case SceneId::MultiSongChoosing:
                    button = pc_.multi_song_choice_button;
                    break;
                case SceneId::SoloSongConfirm:
                case SceneId::ChallengeSongConfirm:
                    if (pc_.sus_mode) {
                        const auto diff = FindSoloDifficulty(frame_.img);
                        if (!diff) {
                            continue;
                        }
                        const auto song_name_img = GetSongNameImg(
                            frame_.img, scene->GetArea(SceneItem::SongName));
                        SusLoader::LoadSusByImg(song_name_img, kDifficultyStrs[static_cast<int>(*diff)]);
                    }
                    if (mode_ == PlayMode::kSolo) {
                        button = SceneItem::Confirm;
                    }
                    break;
                case SceneId::MultiSongConfirm: {
                    MultiSongLevels recognized{};
                    if (pc_.max_level || pc_.sus_mode) {
                        recognized = ReadMultiSongLevels(frame_.img);
                    }

                    std::optional<SongDifficulty> selected = pc_.max_diff;
                    if (pc_.max_level) {
                        selected = SelectMultiDifficultyByLevel(recognized, *pc_.max_level);
                        if (!selected) {
                            spdlog::warn("No recognized difficulty at or below level {}; using Hard",
                                         *pc_.max_level);
                        }
                    } else if (pc_.auto_select) {
                        selected = SelectMultiDifficulty(frame_.img, pc_.max_diff);
                    }
                    if (selected && static_cast<std::size_t>(*selected) >= kMultiDifficultyButtons.size()) {
                        spdlog::warn("No button for multiplayer difficulty {}; using Hard",
                                     kDifficultyStrs[static_cast<std::size_t>(*selected)].toStdString());
                        selected.reset();
                    }

                    const auto index = static_cast<std::size_t>(selected.value_or(SongDifficulty::kHard));
                    if (pc_.max_level && selected) {
                        spdlog::info("Selected {} level {} (maximum {})",
                                     kDifficultyStrs[index].toStdString(),
                                     *recognized[index], *pc_.max_level);
                    }
                    if (pc_.sus_mode) {
                        // Keep this round tied to its own request, even when it must use CV.
                        multi_sus_request_.emplace();
                        if (selected && recognized[index]) {
                            const auto song_name_img = GetSongNameImg(
                                frame_.img, scene->GetArea(SceneItem::SongName));
                            SusLoader::DifficultyLevels observed;
                            for (std::size_t i = 0; i < recognized.size(); ++i) {
                                if (recognized[i]) {
                                    observed.insert(kDifficultyStrs[i], *recognized[i]);
                                }
                            }
                            multi_sus_request_ = SusLoader::LoadSusByImg(
                                song_name_img, kDifficultyStrs[index], false, false, std::move(observed));
                        }
                    }
                    capture();
                    if (interrupted() || !scene->Check(frame_.img)) {
                        break;
                    }
                    if (running()) {
                        touch_.TouchTap(scene->GetButton(kMultiDifficultyButtons[index]));
                    }
                    if (WaitForSceneExit(*scene, capture, run_flag_, interrupted, {}, 1s, 0)
                        == SceneExit::Left) {
                        continue;
                    }
                    button = SceneItem::Confirm;
                    break;
                }
                default:
                    break;
                }

                if (!interrupted()) {
                    std::function<void()> tap;
                    if (button) {
                        tap = [&] { touch_.TouchTap(scene->GetButton(*button)); };
                    }
                    SceneExit result;
                    do {
                        result = WaitForSceneExit(*scene, capture, run_flag_, interrupted,
                                                  tap, 30s, 3);
                    } while (!button && result == SceneExit::TimedOut);
                    if (result == SceneExit::TimedOut) {
                        spdlog::warn("Auto play timed out leaving scene '{}'", scene->name.toStdString());
                        return;
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        spdlog::error("Auto play error: {}", e.what());
    }
}

bool AutoPlayer::PlayScene(const Scene& scene) {
    using namespace std::chrono_literals;
    const auto running = [this] { return InterruptibleWait(run_flag_); };
    const auto capture = [this] {
        UpdateFrame();
        return frame_.img;
    };
    std::shared_ptr<SusLoader::SusResult> sus;
    auto request = std::exchange(multi_sus_request_, std::nullopt);
    if (pc_.sus_mode && scene.id == SceneId::MultiSongPlaying &&
        (request || mode_ == PlayMode::kMulti)) {
        if (request && request->valid() && request->wait_for(0s) == std::future_status::ready) {
            sus = request->get();
        }
    } else if (pc_.sus_mode) {
        sus = SusLoader::GetSus();
    }
    if (sus) {
        SusPlayLoop(sus->sus, scene);
    } else {
        if (pc_.sus_mode) {
            spdlog::info("No usable SUS chart for this round; using CV play");
        }
        SimpleCvPlayLoop(scene);
    }
    if (mode_ == PlayMode::kOnce || !running()) {
        return false;
    }

    SceneStability result_stability([&] { return !running(); });
    const auto result = result_stability.WaitForMatch(
        {SceneId::MainMenu, SceneId::SoloLiveClear, SceneId::MultiLiveClear},
        capture, 60s);
    if (!result) {
        if (running()) {
            spdlog::warn("Auto play timed out waiting for the live clear screen");
        }
        return false;
    }
    if (result->id == SceneId::MainMenu) {
        return true;
    }

    const auto next = result->GetButton(SceneItem::Next);
    const auto deadline = SceneStability::Clock::now() + 60s;
    while (running()) {
        UpdateFrame();
        if (result_stability.WaitForMatch(
                {SceneId::MainMenu, SceneId::LiveMenu}, capture, 2s)) {
            break;
        }
        if (SceneStability::Clock::now() >= deadline) {
            spdlog::warn("Auto play timed out returning to the main menu");
            return false;
        }
        if (!frame_.img.empty()) {
            touch_.TouchTap(next);
        }
    }
    return running();
}

class StopChecker {
public:
    StopChecker(cv::Point pos) : pos_(pos) {}

    bool Check(const Frame& frame) {
        cv::Vec3b color = frame.img.at<cv::Vec3b>(pos_);
        if (counter_ < 0) {
            return false;
        }
        if (frame.capture_time_ms - last_check_time_ < 200) {
            return true;
        }
        last_check_time_ = frame.capture_time_ms;

        if (ColorSimilar(color, kDeadColor, 10)) {
            QMetaObject::invokeMethod(
                qApp,
                []() {
                    auto* box = new QMessageBox(
                        QMessageBox::Information, QString::fromUtf8("提示"),
                        QString::fromUtf8("检测到歌曲已完成或hp为零，请注意。"),
                        QMessageBox::Ok);
                    box->setWindowModality(Qt::NonModal);
                    box->setAttribute(Qt::WA_DeleteOnClose);
                    box->show();
                },
                Qt::QueuedConnection);
            counter_ = -1;
            return false;
        }

        if (!ColorSimilar(color, kAliveColor, 10)) {
            ++counter_;
            if (counter_ == 5) {
                counter_ = -1;
                return false;
            }
        } else {
            counter_ = 0;
        }
        return true;
    }

private:
    cv::Point pos_;
    int64_t last_check_time_ = 0;
    int counter_ = 0;
};

void AutoPlayer::SimpleCvPlayLoop(const Scene& scene) {
    spdlog::info("Start simple cv auto play");
    Finalizer finalizer([this]() { 
        // DisplayManager::StopDisplay();
        spdlog::info("Stop simple cv auto play"); 
    });

    try {
        TouchExecutor executor = touch_.CreateExecutor();
        executor.Start();
        NoteTimeEstimator estimator(pc_.speed_factor);
        NoteFinder finder(estimator, scene);
        StopChecker stop_checker(scene.GetPoint(SceneItem::Hp));
        StartHoldTouch(executor, finder.GetHitLine());

        NoteTracker tracker(finder.GetNoteEntryY());
        const auto judgment_point = pc_.auto_hit_delay
            ? scene.GetPoint(SceneItem::HitJudgment) : cv::Point{-1, -1};
        HitDelayCalibration calibration("CV", pc_.cv_hit_delay_ms, judgment_point);

        int64_t check_time_ms = GetCurrentTimeMs();
        while (run_flag_.load(std::memory_order_acquire)) {
            int64_t cur_time_ms = GetCurrentTimeMs();
            if (cur_time_ms >= check_time_ms) {
                UpdateFrame();

                if (!stop_checker.Check(frame_)) {
                    return;
                }

                const int hit_delay_ms = pc_.auto_hit_delay
                    ? calibration.Update(frame_) : pc_.cv_hit_delay_ms;
                auto found = finder.FindAllNotes(frame_);
                for (const auto& note : tracker.Update(frame_.capture_time_ms, found,
                                                       hit_delay_ms,
                                                       pc_.check_loop_delay_ms)) {
                    ExecuteTouch(executor, note, hit_delay_ms);
                }
                check_time_ms = cur_time_ms +
                    (DisplayManager::UpdateDisplay(frame_.img, touch_, found)
                         ? kDisplayDelayMs : pc_.check_loop_delay_ms);
            }

            cur_time_ms = GetCurrentTimeMs();
            auto wait_time =
                std::max(kMinLoopWaitTimeMs, check_time_ms - cur_time_ms);
            InterruptibleWait(run_flag_, wait_time);
        }
    } catch (const std::exception& e) {
        spdlog::error("Simple cv play error: {}", e.what());
    }
}

void AutoPlayer::SusPlayLoop(const MikuMikuWorld::SUS& sus,
                             const Scene& scene) {
    spdlog::info("Start SUS play");
    Finalizer finalizer([this]() { 
        // DisplayManager::StopDisplay();
        spdlog::info("Stop SUS play"); 
    });

    try {
        MMW::ScoreConverter converter;
        MMW::Score score = converter.susToScore(sus);
        ScoreTouch score_touch = ScoreToTouch(score);

        NoteTimeEstimator estimator(pc_.speed_factor);
        NoteFinder finder(estimator, scene);
        HorizontalSegment hit_line = finder.GetHitLine();
        TouchExecutor executor = touch_.CreateExecutor();

        FillExecutorByScoreTouch(executor, score_touch, hit_line);

        int first_note_ms = INT_MAX;
        for (const auto& note : score_touch.notes) {
            first_note_ms = std::min(first_note_ms, note.delay_ms);
        }
        for (const auto& hold : score_touch.holds) {
            first_note_ms = std::min(first_note_ms, hold.start.delay_ms);
        }
        if (first_note_ms == INT_MAX) {
            spdlog::warn("No valid tap notes in the score");
            return;
        }

        UpdateFrame();
        cv::Mat track_img = finder.GetTrackImg(frame_.img);

        int64_t start_time_ms = -1;
        // 提前足够量探测首个 note，避免 SetBaseTime/Start 时已经晚于首个键
        int max_delay_ms = std::max(0, -pc_.sus_hit_delay_ms) +
                           pc_.check_loop_delay_ms * 6;
        while (true) {
            if (!run_flag_.load(std::memory_order_acquire)) {
                return;
            }

            UpdateFrame();
            cv::Mat cur_track = finder.GetTrackImg(frame_.img);
            cv::Mat diff, gray, mask;
            cv::absdiff(track_img, cur_track, diff);
            cv::cvtColor(diff, gray, cv::COLOR_BGR2GRAY);
            cv::threshold(gray, mask, 20, 255, cv::THRESH_BINARY);

            int max_y = -1;
            for (int y = mask.rows - 1; y >= 0; --y) {
                const uchar* row = mask.ptr<uchar>(y);
                if (cv::countNonZero(
                        cv::Mat(1, mask.cols, CV_8UC1, (void*)row))) {
                    max_y = y;
                    break;
                }
            }

            if (max_y != -1) {
                int delay_ms = finder.EstimateHitTimeFromTrackRow(max_y);
                if (delay_ms <= max_delay_ms) {
                    start_time_ms = frame_.capture_time_ms + delay_ms;
                    break;
                }
            }

            DisplayManager::UpdateDisplay(frame_.img, touch_, {});
            InterruptibleWait(run_flag_, pc_.check_loop_delay_ms);
        }

        const int64_t chart_start_time_ms = start_time_ms - first_note_ms;
        executor.SetBaseTime(chart_start_time_ms + pc_.sus_hit_delay_ms);
        executor.Start();

        StopChecker stop_checker(scene.GetPoint(SceneItem::Hp));
        const auto judgment_point = pc_.auto_hit_delay
            ? scene.GetPoint(SceneItem::HitJudgment) : cv::Point{-1, -1};
        HitDelayCalibration calibration("SUS", pc_.sus_hit_delay_ms, judgment_point);
        int applied_delay_ms = pc_.sus_hit_delay_ms;
        while (run_flag_.load(std::memory_order_acquire)) {
            UpdateFrame();
            if (!stop_checker.Check(frame_)) {
                return;
            }
            if (pc_.auto_hit_delay) {
                const int delay_ms = calibration.Update(frame_);
                if (delay_ms != applied_delay_ms) {
                    executor.SetBaseTime(chart_start_time_ms + delay_ms);
                    applied_delay_ms = delay_ms;
                }
            }
            int64_t wait_ms =
                DisplayManager::UpdateDisplay(frame_.img, touch_, {})
                    ? kDisplayDelayMs
                    : 200;
            if (pc_.auto_hit_delay) {
                wait_ms = std::min<int64_t>(wait_ms, hit_delay::kSusSampleIntervalMs);
            }
            InterruptibleWait(run_flag_, wait_ms);
        }
    } catch (const std::exception& e) {
        spdlog::error("SusPlay error: {}", e.what());
    }
}

} // namespace psh

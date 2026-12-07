#include "player/auto_player.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

#include <spdlog/spdlog.h>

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
    HitDelayCalibration(const char* mode, Milliseconds base_delay, cv::Point judgment_point)
        : mode_(mode), base_delay_(base_delay), judgment_point_(judgment_point) {}

    Milliseconds Update(const Frame& frame) {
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
                ObserveJudgment(judgment, frame.capture_time);
            }
        }
        return base_delay_ + correction_;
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

    void ObserveJudgment(Judgment judgment, TimePoint capture_time) {
        if (judgment != last_judgment_ ||
            capture_time - last_judgment_time_ >= hit_delay::kJudgmentTimeout) {
            streak_ = 0;
        }
        last_judgment_ = judgment;
        last_judgment_time_ = capture_time;
        if (++streak_ < hit_delay::kRequiredJudgments) {
            return;
        }

        streak_ = 0;
        const bool fast = judgment == Judgment::Fast;
        const auto step = fast ? hit_delay::kCorrectionStep
                                 : -hit_delay::kCorrectionStep;
        const auto next_correction = std::clamp(
            correction_ + step,
            -hit_delay::kMaxCorrection, hit_delay::kMaxCorrection);
        if (next_correction != correction_) {
            correction_ = next_correction;
            spdlog::info("{} hit delay: {} x{}, correction {:+d} ms, delay {} ms",
                         mode_, fast ? "FAST" : "LATE", hit_delay::kRequiredJudgments,
                         correction_.count(), (base_delay_ + correction_).count());
        }
    }

    const char* mode_;
    Milliseconds base_delay_;
    cv::Point judgment_point_;
    Milliseconds correction_{};
    Judgment visible_judgment_ = Judgment::None;
    Judgment last_judgment_ = Judgment::None;
    TimePoint last_judgment_time_{};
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
            executor.TouchTap(note.offset, pos, kTapDuration);
        } else {
            executor.TouchSlide(note.offset, pos,
                                pos + cv::Point{0, kSlideMoveDY},
                                kSlideDuration, kSlideStepDelay, 1.0, 1.0);
        }
    }
    for (const auto& hold : score_touch.holds) {
        TouchTaskStream tasks;
        if (hold.start.flick == MMW::FlickType::None) {
            tasks.AddTask(hold.start.offset, TouchAction::Down,
                          hit_line.PosOf(hold.start.lane / kLaneCount));
        } else {
            tasks.AddSlide(hold.start.offset + kSlideDelay,
                           hit_line.PosOf(hold.start.lane / kLaneCount) -
                               cv::Point{0, kSlideMoveDY},
                           hit_line.PosOf(hold.start.lane / kLaneCount),
                           kSlideDuration, kSlideStepDelay, 1.0, 1.0, true,
                           false);
        }
        if (hold.end.flick == MMW::FlickType::None) {
            for (const auto& step : hold.steps) {
                tasks.AddTask(step.offset, TouchAction::Move,
                              hit_line.PosOf(step.lane / kLaneCount));
            }
            tasks.AddTask(hold.end.offset, TouchAction::Up, {});
        } else {
            const auto hold_start = hold.start.flick == MMW::FlickType::None
                ? hold.start.offset
                : hold.start.offset + kSlideDelay + kSlideDuration;
            const auto flick_start =
                std::max(hold_start, hold.end.offset + kHoldEndSlideDelay);
            auto prev_offset = hold.start.offset;
            auto prev_lane = hold.start.lane;
            auto next_offset = hold.end.offset;
            auto next_lane = hold.end.lane;
            for (const auto& step : hold.steps) {
                if (step.offset >= flick_start) {
                    next_offset = step.offset;
                    next_lane = step.lane;
                    break;
                }
                if (step.offset >= hold_start) {
                    tasks.AddTask(step.offset, TouchAction::Move,
                                  hit_line.PosOf(step.lane / kLaneCount));
                }
                prev_offset = step.offset;
                prev_lane = step.lane;
            }
            const auto segment_duration = next_offset - prev_offset;
            const double ratio = segment_duration > Milliseconds::zero()
                ? std::clamp(static_cast<double>((flick_start - prev_offset).count()) /
                                 segment_duration.count(), 0.0, 1.0)
                : 1.0;
            const auto flick_lane = prev_lane + (next_lane - prev_lane) * ratio;
            const auto flick_pos = hit_line.PosOf(flick_lane / kLaneCount);
            tasks.AddTask(flick_start, TouchAction::Move, flick_pos);
            tasks.AddSlide(flick_start, flick_pos,
                           flick_pos + cv::Point{0, kSlideMoveDY},
                           kSlideDuration, kSlideStepDelay, 1.0, 1.0, false,
                           true);
        }
        executor.Execute(std::move(tasks));
    }
}

} // namespace

namespace psh {

using namespace std::chrono_literals;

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
        task_stream.AddTask(0ms, TouchAction::Down, pos);
        executor.Execute(std::move(task_stream));
    }
}

void AutoPlayer::UpdateFrame() {
    frame_ = screen_.GetFrame();
}

void AutoPlayer::ExecuteTouch(TouchExecutor& executor, const Note& note,
                              Milliseconds hit_delay, TimePoint base_time) const {
    const bool is_hold_end = note.IsHoldEnd();
    const auto earliest = Now() - (is_hold_end ? kHoldDelay : 0ms);
    const auto hit_offset =
        std::max(note.hit_time + hit_delay + note.SlideDelay(), earliest) - base_time;
    if (is_hold_end && note.is_slide) {
        TouchTaskStream task_stream;
        task_stream.AddTask(hit_offset + kHoldDelay, TouchAction::Down,
                            note.hit_pos);
        task_stream.AddSlide(hit_offset + kHoldEndSlideDelay, note.hit_pos,
                             note.hit_pos + cv::Point{0, kSlideMoveDY},
                             kSlideDuration, kSlideStepDelay, 1.0, 1.0,
                             false, true);
        executor.Execute(task_stream);
    } else if (note.is_slide) {
        executor.TouchSlide(hit_offset, note.hit_pos,
                            note.hit_pos + cv::Point{0, kSlideMoveDY},
                            kSlideDuration, kSlideStepDelay, 1.0, 1.0);
    } else if (is_hold_end) {
        executor.TouchTap(hit_offset + kHoldDelay, note.hit_pos,
                          -kHoldDelay);
    } else {
        executor.TouchTap(hit_offset, note.hit_pos, kTapDuration);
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

        const auto running = [this] { return InterruptibleWait(run_flag_); };

        std::vector<SceneId> candidates;
        switch (mode_) {
        case PlayMode::kOnce:
            candidates = {SceneId::MultiRoomDisbanded, SceneId::SoloSongPlaying, SceneId::MultiSongPlaying,
                          SceneId::SoloSongConfirm, SceneId::MultiSongConfirm,
                          SceneId::ChallengeSongConfirm};
            break;
        case PlayMode::kSolo:
            candidates = {SceneId::SoloSongPlaying, SceneId::SoloSongConfirm, SceneId::SoloSongChoosing,
                          SceneId::MainMenu, SceneId::LiveMenu, SceneId::MemberMenu};
            break;
        case PlayMode::kMulti:
            candidates = {SceneId::MultiRoomDisbanded, SceneId::MultiSongPlaying,
                          SceneId::MultiSongConfirm, SceneId::MultiModeChoosing,
                          SceneId::MultiSongChoosing, SceneId::MainMenu,
                          SceneId::LiveMenu, SceneId::MemberMenu};
            break;
        }

        const auto capture = [this] {
            UpdateFrame();
            return frame_.img;
        };
        const auto interrupted = [&] { return !running(); };

        std::uint64_t completed_rounds = 0;
        const auto destinations = mode_ == PlayMode::kSolo
            ? std::vector<SceneId>{} : std::vector{SceneId::MultiRoomDisbanded};
        const std::vector<SceneId> no_destinations;
        std::shared_ptr<const Scene> pending_scene;
        while (running()) {
            SceneStability stability(interrupted);
            const auto scene = pending_scene
                ? std::exchange(pending_scene, nullptr)
                : stability.WaitForMatch(candidates, capture, 15s);
            std::optional<SceneItem> button;
            int button_attempts = 3;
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
                case SceneId::MultiRoomDisbanded:
                    multi_sus_request_.reset();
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
                    // 用曲库的等级选难度，个别数字识别失败也不影响
                    MultiSongLevels levels{};
                    std::optional<SusLoader::SongInfo> song;
                    if (pc_.max_level || pc_.sus_mode) {
                        const MultiSongLevels recognized = ReadMultiSongLevels(frame_.img);
                        std::string levels_str;
                        SusLoader::DifficultyLevels observed;
                        for (std::size_t i = 0; i < kMultiDifficultyButtons.size(); ++i) {
                            levels_str += fmt::format(" {}={}", kDifficultyStrs[i].toStdString(),
                                                      recognized[i] ? std::to_string(*recognized[i]) : "?");
                            if (recognized[i]) {
                                observed.insert(kDifficultyStrs[i], *recognized[i]);
                            }
                        }
                        spdlog::info("Recognized levels:{}", levels_str);
                        song = SusLoader::IdentifySong(
                            GetSongNameImg(frame_.img, scene->GetArea(SceneItem::SongName)),
                            observed);
                        levels = song ? LevelsFromMap(song->levels) : recognized;
                    }

                    std::optional<SongDifficulty> selected = pc_.max_diff;
                    if (pc_.max_level) {
                        selected = SelectMultiDifficultyByLevel(levels, *pc_.max_level);
                        if (!selected) {
                            spdlog::warn("No difficulty at or below level {}; using Hard",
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
                        spdlog::info("Selected {} level {} (maximum {}, levels from {})",
                                     kDifficultyStrs[index].toStdString(), *levels[index],
                                     *pc_.max_level, song ? "song database" : "screen");
                    }
                    if (pc_.sus_mode) {
                        // Keep this round tied to its own request, even when it must use CV.
                        multi_sus_request_.emplace();
                        if (song) {
                            multi_sus_request_ =
                                SusLoader::LoadSusBySong(*song, kDifficultyStrs[index]);
                        }
                    }
                    capture();
                    if (interrupted()) {
                        return;
                    }
                    pending_scene = Scenes::MatchScene(destinations, frame_.img);
                    if (pending_scene || !scene->Check(frame_.img)) {
                        continue;
                    }
                    if (running()) {
                        touch_.TouchTap(scene->GetButton(kMultiDifficultyButtons[index]));
                    }
                    const auto exit = WaitForSceneExit(
                        *scene, capture, run_flag_, interrupted, {}, 1s, 0, destinations);
                    if (exit.status == SceneExit::Interrupted) {
                        return;
                    }
                    if (exit.status != SceneExit::TimedOut) {
                        pending_scene = exit.destination;
                        continue;
                    }
                    button = SceneItem::Confirm;
                    button_attempts = 1;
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
                    const auto& exit_destinations = scene->id == SceneId::MultiRoomDisbanded
                        ? no_destinations : destinations;
                    SceneExitResult result;
                    do {
                        result = WaitForSceneExit(*scene, capture, run_flag_, interrupted, tap, 30s,
                                                  button_attempts, exit_destinations);
                    } while (!button && result.status == SceneExit::TimedOut);
                    pending_scene = std::move(result.destination);
                    if (result.status == SceneExit::TimedOut) {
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
    StopChecker(cv::Point pos, std::function<void()> on_dead_color)
        : pos_(pos), on_dead_color_(std::move(on_dead_color)) {}

    bool Check(const Frame& frame) {
        cv::Vec3b color = frame.img.at<cv::Vec3b>(pos_);
        if (counter_ < 0) {
            return false;
        }
        if (frame.capture_time - last_check_time_ < kMainLoopDelay) {
            return true;
        }
        last_check_time_ = frame.capture_time;

        if (ColorSimilar(color, kDeadColor, 10)) {
            on_dead_color_();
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
    std::function<void()> on_dead_color_;
    TimePoint last_check_time_{};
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
        const auto base_time = Now();
        executor.SetBaseTime(base_time);
        executor.Start();
        NoteTimeEstimator estimator(pc_.speed_factor);
        NoteFinder finder(estimator, scene);
        StopChecker stop_checker(scene.GetPoint(SceneItem::Hp),
                                 [this] { emit songFinishedOrHpDepleted(); });
        StartHoldTouch(executor, finder.GetHitLine());

        NoteTracker tracker(finder.GetNoteEntryY());
        const auto judgment_point = pc_.auto_hit_delay
            ? scene.GetPoint(SceneItem::HitJudgment) : cv::Point{-1, -1};
        HitDelayCalibration calibration("CV", pc_.cv_hit_delay, judgment_point);

        auto check_time = base_time;
        while (run_flag_.load(std::memory_order_acquire)) {
            const auto now = Now();
            if (now >= check_time) {
                UpdateFrame();

                if (!stop_checker.Check(frame_)) {
                    return;
                }

                const Milliseconds hit_delay = pc_.auto_hit_delay
                    ? calibration.Update(frame_) : pc_.cv_hit_delay;
                auto found = finder.FindAllNotes(frame_);
                for (const auto& note : tracker.Update(frame_.capture_time, found,
                                                       hit_delay,
                                                       pc_.check_loop_delay)) {
                    ExecuteTouch(executor, note, hit_delay, base_time);
                }
                check_time = now +
                    (DisplayManager::UpdateDisplay(frame_.img, touch_, found)
                         ? kDisplayDelay : pc_.check_loop_delay);
            }

            auto wait_time =
                std::max(kMinLoopWaitTime, check_time - Now());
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

        auto first_note_offset = Milliseconds::max();
        for (const auto& note : score_touch.notes) {
            first_note_offset = std::min(first_note_offset, note.offset);
        }
        for (const auto& hold : score_touch.holds) {
            first_note_offset = std::min(first_note_offset, hold.start.offset);
        }
        if (first_note_offset == Milliseconds::max()) {
            spdlog::warn("No valid tap notes in the score");
            return;
        }

        UpdateFrame();
        cv::Mat track_img = finder.GetTrackImg(frame_.img);

        TimePoint start_time;
        // 提前足够量探测首个 note，避免 SetBaseTime/Start 时已经晚于首个键
        const auto max_delay = std::max(0ms, -pc_.sus_hit_delay) +
                               pc_.check_loop_delay * 6;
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
                const auto delay = finder.EstimateHitTimeFromTrackRow(max_y);
                if (delay <= max_delay) {
                    start_time = frame_.capture_time + delay;
                    break;
                }
            }

            DisplayManager::UpdateDisplay(frame_.img, touch_, {});
            InterruptibleWait(run_flag_, pc_.check_loop_delay);
        }

        const auto chart_start_time = start_time - first_note_offset;
        executor.SetBaseTime(chart_start_time + pc_.sus_hit_delay);
        executor.Start();

        StopChecker stop_checker(scene.GetPoint(SceneItem::Hp),
                                 [this] { emit songFinishedOrHpDepleted(); });
        const auto judgment_point = pc_.auto_hit_delay
            ? scene.GetPoint(SceneItem::HitJudgment) : cv::Point{-1, -1};
        HitDelayCalibration calibration("SUS", pc_.sus_hit_delay, judgment_point);
        auto applied_delay = pc_.sus_hit_delay;
        while (run_flag_.load(std::memory_order_acquire)) {
            UpdateFrame();
            if (!stop_checker.Check(frame_)) {
                return;
            }
            if (pc_.auto_hit_delay) {
                const auto delay = calibration.Update(frame_);
                if (delay != applied_delay) {
                    executor.SetBaseTime(chart_start_time + delay);
                    applied_delay = delay;
                }
            }
            auto wait =
                DisplayManager::UpdateDisplay(frame_.img, touch_, {})
                    ? kDisplayDelay
                    : kMainLoopDelay;
            if (pc_.auto_hit_delay) {
                wait = std::min(wait, hit_delay::kSusSampleInterval);
            }
            InterruptibleWait(run_flag_, wait);
        }
    } catch (const std::exception& e) {
        spdlog::error("SusPlay error: {}", e.what());
    }
}

} // namespace psh

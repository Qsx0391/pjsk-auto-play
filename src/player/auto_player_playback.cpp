#include "player/auto_player.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/cv_utils.h"
#include "common/finalizer.hpp"
#include "common/interruptible_wait.h"
#include "common/time_utils.h"
#include "player/auto_play_constant.h"
#include "player/display_manager.h"
#include "player/note_finder.h"
#include "sus/score_touch.h"
#include "sus/visual_sync.h"
#include "touch/touch_log.h"

namespace MMW = MikuMikuWorld;

namespace {
using namespace psh;
using namespace std::chrono_literals;

constexpr int kSlideMoveDY = -200;
constexpr Milliseconds kMinLoopWaitTime{1};
constexpr Milliseconds kMainLoopDelay{200};
const cv::Vec3b kAliveColor = cv::Vec3b{153, 255, 136};
const cv::Vec3b kDeadColor  = cv::Vec3b{ 76,  50,  50};

namespace hit_delay {
const cv::Vec3b kFastColorBgr{255, 170, 85};
const cv::Vec3b kLateColorBgr{136, 85, 255};

constexpr int kClearFramesToRearm = 2;
constexpr int kRequiredJudgments = 3;
constexpr Milliseconds kJudgmentTimeout{3000};
constexpr Milliseconds kCorrectionStep{10};
constexpr Milliseconds kMaxCorrection{100};
constexpr Milliseconds kSusSampleInterval{17};
} // namespace hit_delay

class HitDelayCalibration {
public:
    HitDelayCalibration(const char* mode, Milliseconds base_delay, cv::Point judgment_point)
        : mode_(mode), base_delay_(base_delay), judgment_point_(judgment_point) {}

    Milliseconds Update(const Frame& frame, bool allow_correction = true) {
        if (!allow_correction) streak_ = 0;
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
                if (allow_correction) ObserveJudgment(judgment, frame.capture_time);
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
    for (const auto& contact : score_touch.contacts) {
        TouchTaskStream tasks;
        for (const auto& event : contact.events) {
            const auto action = event.action == PlannedAction::Down ? TouchAction::Down
                : event.action == PlannedAction::Move ? TouchAction::Move : TouchAction::Up;
            const auto position = hit_line.PosOf(event.lane / kLaneCount) +
                                  cv::Point{0, static_cast<int>(event.slide_height * kSlideMoveDY)};
            tasks.AddTask(event.offset, action, position);
        }
        executor.Execute(std::move(tasks));
    }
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

} // namespace

namespace psh {

using namespace std::chrono_literals;

void AutoPlayer::StartHoldTouch(TouchExecutor& executor,
                                HorizontalSegment hit_line) const {
    constexpr int kContactCount = 4;
    for (int i = 0; i < kContactCount; ++i) {
        // Four contacts at lanes 1.5, 4.5, 7.5 and 10.5 leave half a lane
        // of margin for a one-lane hold with 1.5 lanes of edge tolerance.
        const int x = cvRound(hit_line.length * (i + 0.5) / kContactCount);
        const auto pos = hit_line.pos + cv::Point{x, 0};
        TouchTaskStream task_stream;
        task_stream.AddTask(0ms, TouchAction::Down, pos);
        executor.Execute(std::move(task_stream));
    }
}

void AutoPlayer::SimpleCvPlayLoop(const Scene& scene) {
    spdlog::info("Start simple cv auto play");
    Finalizer finalizer([this]() {
        // DisplayManager::StopDisplay();
        spdlog::info("Stop simple cv auto play");
    });

    try {
        TouchLogRecorder touch_log;
        TouchExecutor executor = touch_.CreateExecutor();
        NoteTimeEstimator estimator(pc_.speed_factor);
        NoteFinder finder(estimator, scene);
        const auto base_time = Now();
        if (pc_.record_touch_log) {
            touch_log.Start(executor, base_time, finder.GetHitLine());
        }
        executor.SetBaseTime(base_time);
        executor.Start();
        StopChecker stop_checker(scene.GetPoint(SceneItem::Hp),
                                 [this] { emit songFinishedOrHpDepleted(); });
        StartHoldTouch(executor, finder.GetHitLine());

        NoteTracker tracker(finder.GetNoteEntryY());
        CvTouchPlanner planner(base_time);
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
                const auto notes = tracker.Update(frame_.capture_time, found, pc_.check_loop_delay,
                                                  CvTouchPlanner::PressLead(hit_delay));
                for (const auto& touch : planner.Update(notes, hit_delay, Now(), pc_.check_loop_delay)) {
                    TouchTaskStream stream;
                    stream.AddTask(touch.down, TouchAction::Down, touch.pos);
                    if (touch.slide) {
                        stream.AddSlide(touch.finish, touch.pos, touch.pos + cv::Point{0, kSlideMoveDY},
                                        kSlideDuration, kTouchSampleInterval, 1.0, 1.0, false, true);
                    } else {
                        stream.AddTask(touch.finish, TouchAction::Up, {});
                    }
                    executor.Execute(std::move(stream));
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

void AutoPlayer::SusPlayLoop(const SusLoader::SusResult& song,
                             const Scene& scene) {
    spdlog::info("Start SUS play");
    Finalizer finalizer([this]() {
        // DisplayManager::StopDisplay();
        spdlog::info("Stop SUS play");
    });

    try {
        const auto& score = song.score;
        const auto& score_touch = song.touch_plan;

        NoteTimeEstimator estimator(pc_.speed_factor);
        NoteFinder finder(estimator, scene);
        HorizontalSegment hit_line = finder.GetHitLine();
        TouchLogRecorder touch_log;
        TouchExecutor executor = touch_.CreateExecutor();

        FillExecutorByScoreTouch(executor, score_touch, hit_line);

        if (score_touch.requirements.empty() || score_touch.contacts.empty()) {
            spdlog::warn("No playable judgment in the score");
            return;
        }
        SusVisualSync sync(score, hit_line);
        const auto earliest_press = score_touch.contacts.front().events.front().offset;
        const auto interval = std::min(pc_.check_loop_delay, hit_delay::kSusSampleInterval);
        const auto fallback_lead = std::max(50ms, 4 * interval - pc_.sus_hit_delay);
        const int bottom = hit_line.pos.y - cvRound(scene.GetArea(SceneItem::Track).src_pts[0].y);
        UpdateFrame();
        const auto background = finder.GetTrackImg(frame_.img);
        while (!sync.Origin()) {
            if (!run_flag_.load(std::memory_order_acquire)) return;
            UpdateFrame();
            auto found = finder.FindAllNotes(frame_);
            if (const auto sample = sync.Observe(frame_.capture_time, found)) {
                spdlog::info("SUS visual start tick={}, first press in {} ms", sample->tick,
                             (sample->origin + earliest_press + pc_.sus_hit_delay - Now()).count());
                break;
            }

            // Last chance for an unrecognised first key or a ribbon without a head.
            cv::Mat diff, gray, mask;
            cv::absdiff(background, finder.GetTrackImg(frame_.img), diff);
            cv::cvtColor(diff, gray, cv::COLOR_BGR2GRAY);
            cv::threshold(gray, mask, 20, 255, cv::THRESH_BINARY);
            Milliseconds nominal{};
            for (int y = std::min(bottom, mask.rows) - 1; y >= 0; --y) {
                if (cv::countNonZero(mask.row(y)) < 3) continue;
                nominal = finder.EstimateHitTimeFromTrackRow(y);
                break;
            }
            if (sync.TryTrackStart(frame_.capture_time, nominal, earliest_press, fallback_lead)) {
                spdlog::info("SUS track edge fallback, first press in {} ms",
                             (*sync.Origin() + earliest_press + pc_.sus_hit_delay - Now()).count());
                break;
            }
            DisplayManager::UpdateDisplay(frame_.img, touch_, found);
            InterruptibleWait(run_flag_, interval);
        }

        const auto chart_start_time = *sync.Origin();
        if (pc_.record_touch_log) {
            touch_log.Start(executor, chart_start_time, hit_line,
                            (song.title + ' ' + song.difficulty).trimmed(), TouchLogChartId(score));
        }
        executor.SetBaseTime(chart_start_time + pc_.sus_hit_delay);
        executor.Start();

        StopChecker stop_checker(scene.GetPoint(SceneItem::Hp),
                                 [this] { emit songFinishedOrHpDepleted(); });
        const auto judgment_point = pc_.auto_hit_delay
            ? scene.GetPoint(SceneItem::HitJudgment) : cv::Point{-1, -1};
        HitDelayCalibration calibration("SUS", pc_.sus_hit_delay, judgment_point);
        auto applied_delay = pc_.sus_hit_delay;
        TimePoint resume_judgments{};
        while (run_flag_.load(std::memory_order_acquire)) {
            UpdateFrame();
            if (!stop_checker.Check(frame_)) {
                return;
            }
            SusVisualSync::Observations found;
            if (pc_.auto_hit_delay) {
                found = finder.FindAllNotes(frame_);
                const auto previous = sync.Correction();
                if (const auto sample = sync.Observe(frame_.capture_time, found)) {
                    spdlog::debug("SUS tick={} visual offset={:+d} ms correction={:+d} ms",
                                  sample->tick, sample->residual.count(), sync.Correction().count());
                }
                // Don't also count judgments caused by a drift we just corrected.
                if (sync.Correction() != previous) resume_judgments = frame_.capture_time + 500ms;
                const auto input = calibration.Update(frame_, frame_.capture_time >= resume_judgments);
                const auto delay = input + sync.Correction();
                if (delay != applied_delay) {
                    spdlog::info("SUS clock: visual={:+d} ms input={:+d} ms total={:+d} ms",
                                 sync.Correction().count(), input.count(), delay.count());
                    executor.SetBaseTime(chart_start_time + delay);
                    applied_delay = delay;
                }
            }
            const bool display = DisplayManager::UpdateDisplay(frame_.img, touch_, found);
            const auto wait = pc_.auto_hit_delay ? interval : (display ? kDisplayDelay : kMainLoopDelay);
            InterruptibleWait(run_flag_, wait);
        }
    } catch (const std::exception& e) {
        spdlog::error("SusPlay error: {}", e.what());
    }
}

} // namespace psh

#include "player/auto_player.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/cv_utils.h"
#include "common/finalizer.hpp"
#include "common/interruptible_wait.h"
#include "common/time_utils.h"
#include "player/display_manager.h"
#include "player/note_finder.h"
#include "sus/score_touch.h"

namespace MMW = MikuMikuWorld;

namespace {
using namespace psh;
using namespace std::chrono_literals;

constexpr auto kFrictionPressLead = 100ms;

constexpr int kSlideMoveDY = -200;
constexpr Milliseconds kSlideDuration{30};
constexpr Milliseconds kSlideStepDelay{4};
constexpr Milliseconds kTapDuration{20};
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

Milliseconds FrictionPressLead(const NoteTouch& note) {
    return note.friction && note.flick == MMW::FlickType::None
        ? kFrictionPressLead : 0ms;
}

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
            // Keep contact through the friction note without a fresh press at its tick.
            const auto lead = FrictionPressLead(note);
            executor.TouchTap(note.offset - lead, pos, lead + kTapDuration);
        } else {
            executor.TouchSlide(note.offset + kSlideDelay, pos,
                                pos + cv::Point{0, kSlideMoveDY},
                                kSlideDuration, kSlideStepDelay, 1.0, 1.0);
        }
    }
    for (const auto& hold : score_touch.holds) {
        TouchTaskStream tasks;
        if (hold.start.flick == MMW::FlickType::None) {
            tasks.AddTask(hold.start.offset - FrictionPressLead(hold.start),
                          TouchAction::Down,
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
    int n = pc_.hold_cnt;
    auto hold_ranges = hit_line.Split(n);
    for (int i = 0; i < n; ++i) {
        cv::Point pos = hold_ranges[i].PosOf(0.5);
        TouchTaskStream task_stream;
        task_stream.AddTask(0ms, TouchAction::Down, pos);
        executor.Execute(std::move(task_stream));
    }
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
        const auto score = ConvertSusToScore(sus);
        ScoreTouch score_touch = ScoreToTouch(score);

        NoteTimeEstimator estimator(pc_.speed_factor);
        NoteFinder finder(estimator, scene);
        HorizontalSegment hit_line = finder.GetHitLine();
        TouchExecutor executor = touch_.CreateExecutor();

        FillExecutorByScoreTouch(executor, score_touch, hit_line);

        const NoteTouch* first_note = nullptr;
        auto earliest_press = Milliseconds::max();
        const auto consider_note = [&](const NoteTouch& note) {
            if (!first_note || note.tick < first_note->tick) {
                first_note = &note;
            }
            earliest_press = std::min(earliest_press, note.offset - FrictionPressLead(note));
        };
        for (const auto& note : score_touch.notes) {
            consider_note(note);
        }
        for (const auto& hold : score_touch.holds) {
            consider_note(hold.start);
        }
        if (!first_note) {
            spdlog::warn("No valid tap notes in the score");
            return;
        }

        UpdateFrame();
        cv::Mat track_img = finder.GetTrackImg(frame_.img);

        TimePoint start_time;
        // 提前足够量探测首个 note，避免 SetBaseTime/Start 时已经晚于首个键
        const auto press_lead = first_note->offset - earliest_press;
        const auto max_delay = std::max(0ms, press_lead - pc_.sus_hit_delay) +
                               pc_.check_loop_delay * 2;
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
                const auto delay = EstimateSusHitDelay(
                    score, first_note->tick, finder.EstimateHitTimeFromTrackRow(max_y));
                if (delay <= max_delay) {
                    start_time = frame_.capture_time + std::chrono::round<Milliseconds>(delay);
                    break;
                }
            }

            DisplayManager::UpdateDisplay(frame_.img, touch_, {});
            InterruptibleWait(run_flag_, pc_.check_loop_delay);
        }

        const auto chart_start_time = start_time - first_note->offset;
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

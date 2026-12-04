#pragma once

#ifndef PSH_PLAYER_AUTO_PLAYER_H_
#define PSH_PLAYER_AUTO_PLAYER_H_

#include <atomic>
#include <array>
#include <thread>
#include <vector>
#include <optional>
#include <functional>
#include <future>

#include <opencv2/opencv.hpp>
#include <MikuMikuWorld/SUS.h>
#include <QObject>

#include "common/horizontal_segment.h"
#include "touch/i_touch.h"
#include "screen/i_screen.h"
#include "scene/scenes.h"
#include "sus/sus_loader.h"
#include "player/auto_play_constant.h"
#include "player/note_time_estimator.h"
#include "player/note_sample.h"

namespace psh {

// clang-format off
struct PlayConfig {
    int hold_cnt             = 6;
    Milliseconds check_loop_delay = kDisplayDelay;
    Milliseconds cv_hit_delay{-40};
    Milliseconds sus_hit_delay{-30};
    SpeedFactor speed_factor = SpeedFactor::kSpeed11x;
    SongDifficulty max_diff  = SongDifficulty::kHard;
    bool sus_mode            = false;
    bool auto_hit_delay      = false;
    bool auto_select         = false;
    std::optional<int> max_level;
    int loop_count = 0;
    SceneItem multi_song_choice_button = SceneItem::Random;
};
// clang-format on

enum class PlayMode { kOnce, kSolo, kMulti };

class AutoPlayer : public QObject {
    Q_OBJECT
public:
    AutoPlayer(TouchController &touch, IScreen &screen,
               PlayMode mode, const PlayConfig &play_config,
               QObject *parent = nullptr);
    virtual ~AutoPlayer();

    bool Start();
    void Stop();
    void SetLoopCount(int count) { loop_count_.store(count, std::memory_order_relaxed); }

signals:
    void playStopped();
    void songFinishedOrHpDepleted();

private:
    void MainLoop();
    bool PlayScene(const Scene& scene);
    void SimpleCvPlayLoop(const Scene &scene);
    void SusPlayLoop(const MikuMikuWorld::SUS &sus, const Scene &scene);

    void StartHoldTouch(TouchExecutor &executor, HorizontalSegment hit_line) const;
    void ExecuteTouch(TouchExecutor &executor, const Note &note,
                      Milliseconds hit_delay, TimePoint base_time) const;

    void UpdateFrame();

    std::thread play_worker_;
    std::atomic_bool run_flag_{false};

    Frame frame_;
    std::optional<std::shared_future<std::shared_ptr<SusLoader::SusResult>>> multi_sus_request_;

    IScreen &screen_;
    TouchController &touch_;

    const PlayMode mode_;
    const PlayConfig pc_;
    std::atomic_int loop_count_;
};

} // namespace psh

#endif // !PSH_PLAYER_AUTO_PLAYER_H_

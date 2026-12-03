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
#include "player/auto_play_constant.h"
#include "player/note_time_estimator.h"
#include "player/note_sample.h"

namespace psh {

// clang-format off
struct PlayConfig {
    int hold_cnt             = 6;
    int check_loop_delay_ms  = kDisplayDelayMs;
    int cv_hit_delay_ms      = -40;
    int sus_hit_delay_ms     = -30;
    SpeedFactor speed_factor = SpeedFactor::kSpeed11x;
    SongDifficulty max_diff  = SongDifficulty::kHard;
    bool sus_mode            = false;
    bool auto_hit_delay      = false;
    bool auto_select         = false;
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

signals:
    void playStopped();

private:
    void MainLoop();
    bool PlayScene(const Scene& scene);
    void SimpleCvPlayLoop(const Scene &scene);
    void SusPlayLoop(const MikuMikuWorld::SUS &sus, const Scene &scene);

    void StartHoldTouch(TouchExecutor &executor, HorizontalSegment hit_line) const;
    void ExecuteTouch(TouchExecutor &executor, const Note &note,
                      int hit_delay_ms) const;

    void UpdateFrame();

    std::thread play_worker_;
    std::atomic_bool run_flag_{false};

    Frame frame_;

    IScreen &screen_;
    TouchController &touch_;

    const PlayMode mode_;
    const PlayConfig pc_;
};

} // namespace psh

#endif // !PSH_PLAYER_AUTO_PLAYER_H_

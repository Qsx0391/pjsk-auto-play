#include "player/auto_player.h"

#include <chrono>
#include <cstdint>
#include <utility>

#include <spdlog/spdlog.h>

#include "common/finalizer.hpp"
#include "common/interruptible_wait.h"
#include "player/song_utils.h"
#include "scene/scene_navigation.h"
#include "scene/scene_stability.h"
#include "sus/sus_loader.h"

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

void AutoPlayer::UpdateFrame() {
    frame_ = screen_.GetFrame();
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
            candidates = {SceneId::SoloSongPlaying, SceneId::MultiSongPlaying,
                          SceneId::SoloSongConfirm, SceneId::MultiSongConfirm,
                          SceneId::CheerfulSongConfirm, SceneId::ChallengeSongConfirm};
            break;
        case PlayMode::kSolo:
            candidates = {SceneId::SoloSongPlaying, SceneId::SoloSongConfirm, SceneId::SoloSongChoosing,
                          SceneId::MainMenu, SceneId::LiveMenu};
            break;
        case PlayMode::kMulti:
            candidates = {SceneId::MultiSongPlaying, SceneId::MultiSongConfirm,
                          SceneId::CheerfulSongConfirm, SceneId::MultiModeChoosing,
                          SceneId::MultiSongChoosing, SceneId::MainMenu,
                          SceneId::LiveMenu};
            break;
        }

        const auto capture = [this] {
            UpdateFrame();
            return frame_.img;
        };
        const auto interrupted = [&] { return !running(); };

        std::uint64_t completed_rounds = 0;
        std::vector<SceneId> destinations;
        if (mode_ != PlayMode::kSolo) {
            destinations = {SceneId::MultiRoomDisbanded2, SceneId::MultiRoomDisbanded};
            candidates.insert(candidates.begin(), destinations.begin(), destinations.end());
        }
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
                case SceneId::MultiRoomDisbanded2:
                case SceneId::MultiRoomDisbanded:
                    multi_sus_request_.reset();
                    button = scene->id == SceneId::MultiRoomDisbanded2
                        ? SceneItem::Confirm : SceneItem::Exit;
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
                        const auto request = SusLoader::LoadSusByImg(
                            GetSongNameImg(frame_.img, scene->GetArea(SceneItem::SongName)),
                            GetJacketImg(frame_.img, scene->GetArea(SceneItem::Jacket)),
                            DifficultyName(*diff));
                        // 没有倒计时，可等谱面加载完，避免退回 CV
                        if (mode_ == PlayMode::kSolo && request.valid()) {
                            while (running() &&
                                   request.wait_for(25ms) != std::future_status::ready) {
                            }
                        }
                    }
                    if (mode_ == PlayMode::kSolo) {
                        button = SceneItem::Confirm;
                    }
                    break;
                case SceneId::MultiSongConfirm:
                case SceneId::CheerfulSongConfirm: {
                    // 用曲库的等级选难度，个别数字识别失败也不影响
                    MultiSongLevels levels{};
                    std::optional<SusLoader::SongInfo> song;
                    if (std::holds_alternative<MaxLevel>(pc_.difficulty) || pc_.sus_mode) {
                        const MultiSongLevels recognized = ReadMultiSongLevels(frame_.img, *scene);
                        std::string levels_str;
                        SusLoader::DifficultyLevels observed;
                        for (std::size_t i = 0; i < kMultiDifficulties.size(); ++i) {
                            levels_str += fmt::format(" {}={}", kMultiDifficulties[i].Name().toStdString(),
                                                      recognized[i] ? recognized[i]->ToString().toStdString() : "?");
                            if (recognized[i]) {
                                observed.insert(kMultiDifficulties[i].Name(), *recognized[i]);
                            }
                        }
                        spdlog::info("Recognized levels:{}", levels_str);
                        song = SusLoader::IdentifySong(
                            GetSongNameImg(frame_.img, scene->GetArea(SceneItem::SongName)),
                            GetJacketImg(frame_.img, scene->GetArea(SceneItem::Jacket)),
                            observed);
                        levels = song ? LevelsFromMap(song->levels) : recognized;
                        spdlog::info("Song levels from {}", song ? "song database" : "screen");
                        // Old caches only stored the numeric part. Use the screen suffix when available.
                        for (std::size_t i = 0; i < levels.size(); ++i) {
                            if (levels[i] && !levels[i]->is_plus.has_value() && recognized[i]) {
                                levels[i]->is_plus = recognized[i]->is_plus;
                            }
                        }
                    }

                    const auto selected = SelectMultiDifficulty(pc_.difficulty, frame_.img, *scene, levels);
                    if (pc_.sus_mode) {
                        // Keep this round tied to its own request, even when it must use CV.
                        multi_sus_request_.emplace();
                        if (song) {
                            multi_sus_request_ =
                                SusLoader::LoadSusBySong(*song, selected.Name());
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
                        touch_.TouchTap(scene->GetButton(selected.button));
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
                    const auto& exit_destinations = (scene->id == SceneId::MultiRoomDisbanded ||
                                                     scene->id == SceneId::MultiRoomDisbanded2)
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
        SusPlayLoop(*sus, scene);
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
    const bool multi = scene.id == SceneId::MultiSongPlaying;
    // 多人结算页随活动变化，但「次へ」位置不变，不必先认出是哪一页
    const auto result = multi
        ? Scenes::GetScene(SceneId::MultiLiveClear)
        : result_stability.WaitForMatch({SceneId::MainMenu, SceneId::SoloLiveClear}, capture, 60s);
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
    // 血量归零会提前结束演奏，多人时须等整首歌放完
    const auto deadline = SceneStability::Clock::now() + (multi ? 5min : 60s);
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
        if (running() && !frame_.img.empty()) {
            touch_.TouchTap(next);
        }
    }
    return running();
}

} // namespace psh

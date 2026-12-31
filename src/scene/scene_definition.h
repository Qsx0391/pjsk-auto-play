#pragma once

#include <array>
#include <vector>

#include <QString>

namespace psh {

enum class SceneId {
    ChallengeSongConfirm,
    CheerfulSongConfirm,
    LiveMenu,
    MainMenu,
    MultiModeChoosing,
    MultiSongConfirm,
    MultiSongChoosing,
    MultiSongPlaying,
    SoloSongConfirm,
    SoloSongChoosing,
    SoloSongPlaying,
    StoryEventChoosing,
    StoryChoosing1,
    StoryChoosing2,
    StoryConfirm,
    StoryReading,
    StoryReward,
    SoloLiveClear,
    MultiLiveClear,
    MultiRoomDisbanded,
    MultiRoomDisbanded2,
    Count
};

enum class SceneItem {
    AppendStatus,
    Bonus,
    ChallengeLive,
    Confirm,
    Difficulty,
    Easy,
    EasyStatus,
    Exit,
    Expert,
    ExpertStatus,
    Free,
    Hard,
    HardStatus,
    HitJudgment,
    HitLine,
    Hp,
    Jacket,
    Live,
    Master,
    MasterStatus,
    MultiLive,
    Next,
    Normal,
    NormalStatus,
    Random,
    SoloLive,
    SongName,
    Veteran,
    ContinuousReading,
    StoryList,
    Pass,
    Track,
    NoteCheckTop,
    NoteCheckBottom,
    NoteEntry,
    Count
};

struct SceneDefinition {
    SceneId id;
    QString name;
    std::vector<SceneItem> buttons;
    std::vector<SceneItem> points;
    std::vector<SceneItem> rects;
    std::vector<SceneItem> areas;
};

const std::array<SceneDefinition, static_cast<std::size_t>(SceneId::Count)>&
GetSceneDefinitions();
const SceneDefinition& GetSceneDefinition(SceneId id);
QString GetSceneItemName(SceneItem item);

} // namespace psh

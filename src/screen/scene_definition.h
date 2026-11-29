#pragma once

#include <array>
#include <vector>

#include <QString>

namespace psh {

enum class SceneId {
    ChallengePlayStart,
    LiveMenu,
    MainMenu,
    MemberMenu,
    MultiModeChoosing,
    MultiPlayStart,
    MultiSongChoosing,
    MultiSongPlaying,
    SoloPlayStart,
    SoloSongChoosing,
    SoloSongPlaying,
    Count
};

enum class SceneItem {
    AppendStatus,
    Bonus,
    ChallengeLive,
    Choose,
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
    Live,
    Master,
    MasterStatus,
    MultiLive,
    Next1,
    Next2,
    Normal,
    NormalStatus,
    Random,
    SoloLive,
    SongName,
    Veteran,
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

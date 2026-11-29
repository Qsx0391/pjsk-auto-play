#include "screen/scene_definition.h"

namespace psh {

const std::array<SceneDefinition, static_cast<std::size_t>(SceneId::Count)>&
GetSceneDefinitions() {
    using Item = SceneItem;
    static const std::array<SceneDefinition, static_cast<std::size_t>(SceneId::Count)> definitions = {{
        {SceneId::ChallengePlayStart, QStringLiteral("challenge_play_start"),
         {Item::Confirm},
         {Item::Difficulty},
         {},
         {Item::SongName}},
        {SceneId::LiveMenu, QStringLiteral("live_menu"),
         {Item::SoloLive, Item::MultiLive, Item::ChallengeLive},
         {},
         {},
         {}},
        {SceneId::MainMenu, QStringLiteral("main_menu"),
         {Item::Live, Item::Bonus, Item::Next1, Item::Next2},
         {},
         {},
         {}},
        {SceneId::MemberMenu, QStringLiteral("member_menu"),
         {Item::Exit},
         {},
         {},
         {}},
        {SceneId::MultiModeChoosing, QStringLiteral("multi_mode_choosing"),
         {Item::Free, Item::Veteran},
         {},
         {},
         {}},
        {SceneId::MultiPlayStart, QStringLiteral("multi_play_start"),
         {Item::Easy, Item::Normal, Item::Hard, Item::Expert, Item::Master, Item::Confirm},
         {Item::EasyStatus, Item::NormalStatus, Item::HardStatus, Item::ExpertStatus, Item::MasterStatus, Item::AppendStatus},
         {},
         {Item::SongName}},
        {SceneId::MultiSongChoosing, QStringLiteral("multi_song_choosing"),
         {Item::Random, Item::Choose},
         {},
         {},
         {}},
        {SceneId::MultiSongPlaying, QStringLiteral("multi_song_playing"),
         {Item::Exit},
         {Item::Hp, Item::HitJudgment},
         {Item::HitLine},
         {}},
        {SceneId::SoloPlayStart, QStringLiteral("solo_play_start"),
         {Item::Confirm},
         {Item::Difficulty},
         {},
         {Item::SongName}},
        {SceneId::SoloSongChoosing, QStringLiteral("solo_song_choosing"),
         {Item::Confirm},
         {},
         {},
         {}},
        {SceneId::SoloSongPlaying, QStringLiteral("solo_song_playing"),
         {Item::Exit},
         {Item::Hp, Item::HitJudgment},
         {Item::HitLine},
         {}},
    }};
    return definitions;
}

const SceneDefinition& GetSceneDefinition(SceneId id) {
    return GetSceneDefinitions().at(static_cast<std::size_t>(id));
}

QString GetSceneItemName(SceneItem item) {
    static const std::array<QString, static_cast<std::size_t>(SceneItem::Count)> names = {{
        QStringLiteral("append_status"),
        QStringLiteral("bonus"),
        QStringLiteral("challenge_live"),
        QStringLiteral("choose"),
        QStringLiteral("confirm"),
        QStringLiteral("difficulty"),
        QStringLiteral("easy"),
        QStringLiteral("easy_status"),
        QStringLiteral("exit"),
        QStringLiteral("expert"),
        QStringLiteral("expert_status"),
        QStringLiteral("free"),
        QStringLiteral("hard"),
        QStringLiteral("hard_status"),
        QStringLiteral("hit_judgment"),
        QStringLiteral("hit_line"),
        QStringLiteral("hp"),
        QStringLiteral("live"),
        QStringLiteral("master"),
        QStringLiteral("master_status"),
        QStringLiteral("multi_live"),
        QStringLiteral("next1"),
        QStringLiteral("next2"),
        QStringLiteral("normal"),
        QStringLiteral("normal_status"),
        QStringLiteral("random"),
        QStringLiteral("solo_live"),
        QStringLiteral("song_name"),
        QStringLiteral("veteran"),
    }};
    return names.at(static_cast<std::size_t>(item));
}

} // namespace psh

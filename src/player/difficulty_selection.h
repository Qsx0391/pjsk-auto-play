#pragma once

#include <array>
#include <optional>
#include <variant>

#include "common/song_level.h"
#include "player/auto_play_constant.h"
#include "scene/scene_definition.h"

namespace psh {

struct FixedDifficulty {
    SongDifficulty difficulty;
};

struct AutoDifficulty {
    SongDifficulty max_difficulty;
};

struct MaxLevel {
    int level;
};

using DifficultySelection = std::variant<FixedDifficulty, AutoDifficulty, MaxLevel>;

struct MultiDifficulty {
    SongDifficulty difficulty;
    SceneItem button;
    SceneItem status;

    const QString& Name() const { return DifficultyName(difficulty); }
};

// Ordered from easiest to hardest. Append is only available in solo mode.
inline constexpr std::array kMultiDifficulties{
    MultiDifficulty{SongDifficulty::kEasy, SceneItem::Easy, SceneItem::EasyStatus},
    MultiDifficulty{SongDifficulty::kNormal, SceneItem::Normal, SceneItem::NormalStatus},
    MultiDifficulty{SongDifficulty::kHard, SceneItem::Hard, SceneItem::HardStatus},
    MultiDifficulty{SongDifficulty::kExpert, SceneItem::Expert, SceneItem::ExpertStatus},
    MultiDifficulty{SongDifficulty::kMaster, SceneItem::Master, SceneItem::MasterStatus},
};

// Both arrays follow kMultiDifficulties. Unreadable levels are nullopt.
using MultiSongLevels = std::array<std::optional<SongLevel>, kMultiDifficulties.size()>;
using MultiSongStatuses = std::array<SongStatus, kMultiDifficulties.size()>;

inline constexpr MultiDifficulty MultiDifficultyFor(SongDifficulty difficulty) {
    for (const auto& entry : kMultiDifficulties)
        if (entry.difficulty == difficulty) return entry;
    return kMultiDifficulties[static_cast<std::size_t>(SongDifficulty::kHard)];
}

inline MultiDifficulty SelectByStatus(const MultiSongStatuses& statuses, SongDifficulty limit) {
    const auto maximum = MultiDifficultyFor(limit);
    std::size_t best = 0;
    for (std::size_t i = 0; i < statuses.size(); ++i) {
        // Prefer the least completed chart, then the highest difficulty.
        if (statuses[i] <= statuses[best]) best = i;
        if (kMultiDifficulties[i].difficulty == maximum.difficulty) break;
    }
    return kMultiDifficulties[best];
}

inline std::optional<std::size_t> SelectByLevel(const MultiSongLevels& levels, int limit) {
    std::optional<std::size_t> best;
    int best_rank = 0;
    for (std::size_t i = 0; i < levels.size(); ++i) {
        const auto& level = levels[i];
        if (!level || level->number <= 0 || level->number > limit) continue;
        const int rank = 2 * level->number + level->is_plus.value_or(false);
        if (rank >= best_rank) {
            best_rank = rank;
            best = i;
        }
    }
    return best;
}

} // namespace psh

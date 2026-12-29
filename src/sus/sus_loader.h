#pragma once

#ifndef PSH_SUS_SUS_LOADER
#define PSH_SUS_SUS_LOADER

#include <memory>
#include <vector>
#include <future>
#include <mutex>
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>

#include <QHash>

#include <QString>
#include <QStringList>
#include <QUrl>
#include <QObject>
#include <opencv2/opencv.hpp>
#include "common/song_level.h"
#include "sus/score_touch.h"

namespace psh {

class SusLoader : public QObject {
public:
    Q_OBJECT

public:
    using DifficultyLevels = QHash<QString, SongLevel>;

    struct SongInfo {
        int id = 0;
        QString title;
        std::vector<QString> difficulties;
        DifficultyLevels levels;
    };

    struct SusResult {
        MikuMikuWorld::Score score;
        ScoreTouch touch_plan;
        QString title;
        QString difficulty;
        QString local_path;
    };

    ~SusLoader() = default;

    static SusLoader& Instance();
    static void LoadSusByFile(const QString& path);

    static void LoadSusByName(const QString& song_name,
                              const QString& difficulty,
                              bool force_download = false,
                              bool exact_match = false);
    static std::shared_future<std::shared_ptr<SusResult>> LoadSusByImg(
        const cv::Mat& song_name_img, const cv::Mat& jacket_img, const QString& difficulty);
    static std::optional<SongInfo> IdentifySong(const cv::Mat& song_name_img,
                                                const cv::Mat& jacket_img,
                                                const DifficultyLevels& observed_levels);
    static std::shared_future<std::shared_ptr<SusResult>> LoadSusBySong(
        const SongInfo& song, const QString& difficulty);
    static std::shared_ptr<SusResult> GetSus();

    static void RefreshSongsCache();

signals:
    void LoadStarted();
    void LoadFinished();
    void MatchesUpdated(
        const std::vector<std::pair<SongInfo, double>>& matches);
    void SusUpdated(std::shared_ptr<SusResult> result);

private:
    SusLoader();
    SusLoader(const SusLoader&) = delete;
    SusLoader& operator=(const SusLoader&) = delete;
    SusLoader(SusLoader&&) = delete;
    SusLoader& operator=(SusLoader&&) = delete;

    // clang-format off
    inline static const QString kSekaiViewerDb  = QStringLiteral("https://sekai-world.github.io/sekai-master-db-diff");
    inline static const QString kSekaiAssets    = QStringLiteral("https://storage.sekai.best/sekai-jp-assets");
    inline static const QString kSekaiAssetsMirror = QStringLiteral("https://storage.exmeaning.com/sekai-jp-assets");
    inline static const QString kDefaultSongsCache = QStringLiteral("cache/songs_cache.json");
    inline static const QString kDefaultChartsDir  = QStringLiteral("charts");
    // clang-format on

    static constexpr std::size_t kCandidates = 32;
    // 找歌会等待这些请求，没响应要尽快放弃
    static constexpr auto kLookupTimeout = std::chrono::seconds{3};

    bool GetSongs(bool force_refresh = false);
    bool LoadSongsCache();
    void SaveSongsCache();

    // 数据目录：若设置了 PJSH_CHARTS_DIR 环境变量，则 songs_cache.json 与谱面文件
    // 都保存在该目录；否则回退到默认的相对路径 cache/ 与 charts/。
    static QString SongsCacheFilePath();
    static QString HttpCacheDir();
    static QString ChartsDir();
    std::vector<SongInfo> FetchSongsFromRemote();
    QString GetChartData(int song_id, const QString& difficulty);
    QString SaveChartToFile(
        const QString& song_title, const QString& difficulty,
        const QString& chart_data, const QString& output_dir);
    QString CheckChartFileExists(
        const QString& song_title, const QString& difficulty,
        const QString& output_dir);

    QString NormalizeText(const QString& text) const;
    double CalculateSimilarity(const QString& query, const QString& target,
                               bool substring_match) const;
    std::vector<std::pair<SongInfo, double>> SearchSongByName(
        const QString& song_name, const QString& difficulty, bool exact_match,
        std::size_t limit);
    // 封面相同的歌会移到最前；歌名最像的那首取不到封面时为 Unknown
    enum class JacketMatch { Same, Different, Unknown };
    JacketMatch MatchJacket(const cv::Mat& jacket_img,
                            std::vector<std::pair<SongInfo, double>>& matches) const;
    std::shared_ptr<SusLoader::SusResult> LoadSusImpl(const QString& song_name,
                                                      const QString& difficulty,
                                                      bool force_download,
                                                      bool exact_match);
    std::optional<SongInfo> FindSong(const QString& song_name, const QString& difficulty,
                                     bool exact_match, const DifficultyLevels& observed_levels = {},
                                     const cv::Mat& jacket_img = {});
    std::shared_ptr<SusResult> LoadChartImpl(const SongInfo& selected, const QString& difficulty,
                                             bool force_download);
    std::shared_future<std::shared_ptr<SusResult>> StartLoad(
        std::function<std::shared_ptr<SusResult>()> work);

    QString MakeSafeFileName(const QString& base) const;
    std::vector<cv::Mat> FetchJackets(const std::vector<int>& song_ids) const;
    QByteArray FetchUrlWithRetry(const QUrl& url,
                                 std::chrono::milliseconds timeout = std::chrono::seconds{10},
                                 const QString& http_cache_dir = {}) const;

    std::vector<SongInfo> songs_;
    std::mutex songs_mutex_;
    std::mutex refresh_mutex_;
    std::shared_ptr<SusResult> sus_;
    std::mutex sus_mutex_;
    std::atomic<bool> is_loading_ = false;
};

} // namespace psh

#endif // !PSH_SUS_SUS_LOADER

#include "sus/sus_loader.h"

#include <vector>
#include <algorithm>
#include <cmath>

#include <spdlog/spdlog.h>

#include <QDir>
#include <QSet>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QByteArray>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QEventLoop>
#include <chrono>

#include <QDateTime>

#include <MikuMikuWorld/SusParser.h>

#include "common/command.h"
#include "common/finalizer.hpp"
#include "ocr/ocr_utils.h"

namespace psh {
namespace {

std::shared_ptr<SusLoader::SusResult> PrepareChart(const QString& path) {
    const QFileInfo info(path);
    if (!info.isFile() || !info.isReadable()) {
        throw std::runtime_error("Cannot read SUS file: " + path.toStdString());
    }
    MikuMikuWorld::SusParser parser;
    auto result = std::make_shared<SusLoader::SusResult>();
    result->score = ConvertSusToScore(parser.parse(path.toStdString()));
    const auto& score = result->score;
    if (score.notes.empty() || score.tempoChanges.empty() ||
        std::any_of(score.tempoChanges.begin(), score.tempoChanges.end(),
                    [](const auto& tempo) { return !std::isfinite(tempo.bpm) || tempo.bpm <= 0; })) {
        throw std::runtime_error("Chart has no notes or contains invalid BPM: " + path.toStdString());
    }
    result->touch_plan = ScoreToTouch(score);
    spdlog::info("SusLoader: loaded chart and generated touch plan: {}", path.toStdString());
    return result;
}

} // namespace

namespace {

bool LevelsMatch(const SusLoader::SongInfo& song,
                 const SusLoader::DifficultyLevels& observed_levels) {
    for (auto it = observed_levels.constBegin(); it != observed_levels.constEnd(); ++it) {
        const auto expected = song.levels.value(it.key());
        if (expected.number <= 0) {
            spdlog::warn("SusLoader: missing {} play level for {}; refresh the songs cache",
                         it.key().toStdString(), song.title.toStdString());
            return false;
        }
        if (expected.number != it.value().number ||
            (expected.is_plus.has_value() && it.value().is_plus.has_value() &&
             expected.is_plus != it.value().is_plus)) {
            spdlog::warn("SusLoader: {} {} level is {}, screenshot shows {}",
                         song.title.toStdString(), it.key().toStdString(),
                         expected.ToString().toStdString(), it.value().ToString().toStdString());
            return false;
        }
    }
    return true;
}

// 缩小后只比配色和构图。上缘可能盖着联动横幅，下缘可能盖着通关图标，左右边缘会混入背景，只取中间
double JacketSimilarity(const cv::Mat& screenshot, const cv::Mat& jacket) {
    const cv::Size size(16, 16);
    const cv::Rect visible(1, 2, 14, 11);
    cv::Mat a, b, similarity;
    cv::resize(screenshot, a, size, 0, 0, cv::INTER_AREA);
    cv::resize(jacket, b, size, 0, 0, cv::INTER_AREA);
    cv::matchTemplate(a(visible), b(visible), similarity, cv::TM_CCOEFF_NORMED);
    return similarity.at<float>(0);
}

QNetworkRequest MakeRequest(const QUrl& url, std::chrono::milliseconds timeout) {
    QNetworkRequest req(url);
    // storage.sekai.best 要求 UA 以 Mozilla/5.0 开头且带 Accept（Qt 默认不发送），否则返回 403
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("Mozilla/5.0 pjsk-auto-play/1.0"));
    req.setRawHeader("Accept", "*/*");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(timeout);
    return req;
}

} // namespace

SusLoader::SusLoader() : QObject(nullptr) {}

void SusLoader::LoadSusByFile(const QString& path) {
    const auto absolute_path = QFileInfo(path).absoluteFilePath();
    Instance().StartLoad([absolute_path] {
        auto result = PrepareChart(absolute_path);
        result->title = QString::fromStdString(result->score.metadata.title).trimmed();
        if (result->title.isEmpty()) result->title = QFileInfo(absolute_path).completeBaseName();
        result->local_path = absolute_path;
        return result;
    });
}

void SusLoader::LoadSusByName(const QString& song_name,
                              const QString& difficulty, bool force_download,
                              bool exact_match) {
    auto& inst = Instance();
    inst.StartLoad([&inst, song_name, difficulty, force_download, exact_match] {
        return inst.LoadSusImpl(song_name, difficulty, force_download, exact_match);
    });
}

std::shared_future<std::shared_ptr<SusLoader::SusResult>> SusLoader::LoadSusByImg(
    const cv::Mat& song_name_img, const cv::Mat& jacket_img, const QString& difficulty) {
    auto& inst = Instance();
    return inst.StartLoad([&inst, song_name_img, jacket_img,
                           difficulty]() -> std::shared_ptr<SusResult> {
        const auto song = inst.FindSong(ExtractSongNameFromImage(song_name_img), difficulty,
                                        false, {}, jacket_img);
        return song ? inst.LoadChartImpl(*song, difficulty, false) : nullptr;
    });
}

std::optional<SusLoader::SongInfo> SusLoader::IdentifySong(
    const cv::Mat& song_name_img, const cv::Mat& jacket_img,
    const DifficultyLevels& observed_levels) {
    // 多人只会选基本难度，排除同名同封面但只有 APPEND 的曲目
    return Instance().FindSong(ExtractSongNameFromImage(song_name_img), QStringLiteral("easy"),
                               false, observed_levels, jacket_img);
}

std::shared_future<std::shared_ptr<SusLoader::SusResult>> SusLoader::LoadSusBySong(
    const SongInfo& song, const QString& difficulty) {
    auto& inst = Instance();
    return inst.StartLoad(
        [&inst, song, difficulty] { return inst.LoadChartImpl(song, difficulty, false); });
}

std::shared_future<std::shared_ptr<SusLoader::SusResult>> SusLoader::StartLoad(
    std::function<std::shared_ptr<SusResult>()> work) {
    if (is_loading_.exchange(true)) {
        spdlog::warn("SusLoader: load already in progress, ignoring request");
        return {};
    }
    std::promise<std::shared_ptr<SusResult>> promise;
    auto result = promise.get_future().share();
    emit LoadStarted();
    std::thread load_thread([this, work = std::move(work),
                             promise = std::move(promise)]() mutable {
        Finalizer guard([this]() { is_loading_.store(false); });
        {
            std::lock_guard<std::mutex> lk(sus_mutex_);
            sus_.reset();
        }
        std::shared_ptr<SusResult> sus;
        try {
            sus = work();
        } catch (const std::exception& error) {
            spdlog::error("SusLoader: failed to prepare chart: {}", error.what());
        }
        {
            std::lock_guard<std::mutex> lk(sus_mutex_);
            sus_ = sus;
        }
        if (sus) {
            emit SusUpdated(sus);
        }
        promise.set_value(sus);
        emit LoadFinished();
    });
    load_thread.detach();
    return result;
}

SusLoader& SusLoader::Instance() {
    static SusLoader instance;
    return instance;
}

void SusLoader::RefreshSongsCache() {
    auto& inst = Instance();
    std::thread th([&inst]() {
        inst.GetSongs(true);
    });
    th.detach();
}

std::shared_ptr<SusLoader::SusResult> SusLoader::GetSus() {
    auto& inst = Instance();
    std::lock_guard<std::mutex> lk(inst.sus_mutex_);
    return inst.sus_;
}

bool SusLoader::GetSongs(bool force_refresh) {
    if (!force_refresh) {
        std::lock_guard lock(songs_mutex_);
        if (songs_.empty()) {
            LoadSongsCache();
        }
        return true;
    }

    // 避免同时刷新时旧数据覆盖新数据
    std::lock_guard refresh_lock(refresh_mutex_);
    auto fetched = FetchSongsFromRemote();
    if (fetched.empty()) {
        spdlog::warn("SusLoader: failed to refresh songs cache");
        return false;
    }
    std::lock_guard lock(songs_mutex_);
    songs_ = std::move(fetched);
    SaveSongsCache();
    spdlog::info("SusLoader: songs cache refreshed, count={}", songs_.size());
    return true;
}

QString SusLoader::SongsCacheFilePath() {
    const QString env = qEnvironmentVariable("PJSH_CHARTS_DIR");
    if (!env.isEmpty()) {
        return QDir(env).filePath(QStringLiteral("songs_cache.json"));
    }
    return kDefaultSongsCache;
}

QString SusLoader::HttpCacheDir() {
    return QFileInfo(SongsCacheFilePath()).dir().filePath(QStringLiteral("http"));
}

QString SusLoader::ChartsDir() {
    const QString env = qEnvironmentVariable("PJSH_CHARTS_DIR");
    if (!env.isEmpty()) {
        return env;
    }
    return kDefaultChartsDir;
}

bool SusLoader::LoadSongsCache() {
    QFile file(SongsCacheFilePath());
    if (!file.exists()) {
        return false;
    }

    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray data = file.readAll();
    file.close();

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonObject obj = doc.object();
    const QJsonValue songs_val = obj.value(QStringLiteral("songs"));
    if (!songs_val.isArray()) {
        return false;
    }
    const QJsonArray arr = songs_val.toArray();
    std::vector<SongInfo> parsed;
    parsed.reserve(arr.size());
    for (const QJsonValue& v : arr) {
        const QJsonObject s = v.toObject();
        SongInfo info;
        info.id = s.value(QStringLiteral("id")).toInt();
        info.title = s.value(QStringLiteral("title")).toString();

        const QJsonValue diffs_val = s.value(QStringLiteral("difficulties"));
        if (diffs_val.isArray()) {
            for (const QJsonValue& dv : diffs_val.toArray()) {
                const QString d = dv.toString();
                if (!d.isEmpty()) info.difficulties.push_back(d);
            }
        }
        const auto levels = s.value(QStringLiteral("levels")).toObject();
        for (auto it = levels.constBegin(); it != levels.constEnd(); ++it) {
            const auto cached = it.value().toObject();
            const int number = it.value().isDouble() ? it.value().toInt()
                                                     : cached.value(QStringLiteral("number")).toInt();
            if (number > 0) {
                const auto plus = cached.value(QStringLiteral("isPlus"));
                info.levels.insert(it.key(), SongLevel{
                    number, plus.isBool() ? std::optional<bool>(plus.toBool()) : std::nullopt});
            }
        }
        if (info.id != 0 && !info.title.isEmpty()) {
            parsed.push_back(std::move(info));
        }
    }
    songs_.swap(parsed);
    return !songs_.empty();
}

void SusLoader::SaveSongsCache() {
    const QString file_path = SongsCacheFilePath();
    QDir().mkpath(QFileInfo(file_path).path());
    QSaveFile file(file_path);
    if (!file.open(QIODevice::WriteOnly)) {
        return;
    }
    QJsonArray arr;
    for (const auto& s : songs_) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), s.id);
        o.insert(QStringLiteral("title"), s.title);
        if (!s.difficulties.empty()) {
            QJsonArray diffs;
            for (const auto& d : s.difficulties) diffs.push_back(d);
            o.insert(QStringLiteral("difficulties"), diffs);
        }
        if (!s.levels.isEmpty()) {
            QJsonObject levels;
            for (auto it = s.levels.constBegin(); it != s.levels.constEnd(); ++it) {
                QJsonObject level;
                level.insert(QStringLiteral("number"), it.value().number);
                if (it.value().is_plus.has_value()) {
                    level.insert(QStringLiteral("isPlus"), *it.value().is_plus);
                }
                levels.insert(it.key(), level);
            }
            o.insert(QStringLiteral("levels"), levels);
        }
        arr.push_back(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("songs"), arr);
    root.insert(QStringLiteral("timestamp"),
                QDateTime::currentSecsSinceEpoch());
    root.insert(QStringLiteral("count"), static_cast<int>(songs_.size()));
    const QJsonDocument doc(root);
    const auto data = doc.toJson(QJsonDocument::Indented);
    if (file.write(data) != data.size() || !file.commit()) {
        spdlog::warn("SusLoader: failed to save songs cache");
    }
}

std::vector<SusLoader::SongInfo> SusLoader::FetchSongsFromRemote() {
    std::vector<SongInfo> result;
    const QString http_cache_dir = HttpCacheDir();
    const QByteArray musics_data = FetchUrlWithRetry(
        QUrl(kSekaiViewerDb + QStringLiteral("/musics.json")), kLookupTimeout, http_cache_dir);
    if (musics_data.isEmpty()) {
        return result;
    }
    const QByteArray diffs_data = FetchUrlWithRetry(
        QUrl(kSekaiViewerDb + QStringLiteral("/musicDifficulties.json")), kLookupTimeout,
        http_cache_dir);

    QJsonParseError err{};
    const QJsonDocument musics_doc = QJsonDocument::fromJson(musics_data, &err);
    if (err.error != QJsonParseError::NoError || !musics_doc.isArray()) {
        return result;
    }

    QHash<int, std::vector<QString>> diffs_map;
    QHash<int, DifficultyLevels> levels_map;
    const auto diffs_doc = QJsonDocument::fromJson(diffs_data);
    if (!diffs_doc.isArray() || diffs_doc.array().isEmpty()) {
        return result;
    }
    for (const auto& value : diffs_doc.array()) {
        const auto entry = value.toObject();
        const int music_id = entry.value(QStringLiteral("musicId")).toInt();
        const auto diff = entry.value(QStringLiteral("musicDifficulty")).toString();
        if (music_id <= 0 || diff.isEmpty()) continue;
        diffs_map[music_id].push_back(diff);
        const int level = entry.value(QStringLiteral("playLevel")).toInt();
        if (level > 0) {
            levels_map[music_id].insert(diff, SongLevel{
                level, entry.value(QStringLiteral("isPlus")).toBool()});
        }
    }

    const QJsonArray arr = musics_doc.array();
    result.reserve(arr.size());
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        SongInfo info;
        info.id = o.value(QStringLiteral("id")).toInt();
        info.title = o.value(QStringLiteral("title")).toString();
        if (info.id != 0 && !info.title.isEmpty()) {
            if (diffs_map.contains(info.id))
                info.difficulties = diffs_map.value(info.id);
            info.levels = levels_map.value(info.id);
            result.push_back(std::move(info));
        }
    }
    return result;
}

std::vector<cv::Mat> SusLoader::FetchJackets(const std::vector<int>& song_ids) const {
    std::vector<cv::Mat> jackets(song_ids.size());
    QNetworkAccessManager mgr;
    auto* cache = new QNetworkDiskCache(&mgr);
    cache->setCacheDirectory(HttpCacheDir());
    mgr.setCache(cache);
    QEventLoop loop;
    auto pending = song_ids.size();
    const std::function<void(std::size_t, const QString&)> fetch = [&](std::size_t i,
                                                                       const QString& host) {
        const QUrl url(host + QStringLiteral("/thumbnail/music_jacket/jacket_s_%1.webp")
                                  .arg(song_ids[i], 3, 10, QLatin1Char('0')));
        auto* reply = mgr.get(MakeRequest(url, kLookupTimeout));
        QObject::connect(reply, &QNetworkReply::finished, &loop, [&, reply, i, host] {
            if (reply->error() != QNetworkReply::NoError && host != kSekaiAssetsMirror) {
                fetch(i, kSekaiAssetsMirror);
                return;
            }
            const QByteArray data = reply->readAll();
            if (reply->error() == QNetworkReply::NoError && !data.isEmpty()) {
                jackets[i] = cv::imdecode(
                    std::vector<uchar>(data.begin(), data.end()), cv::IMREAD_COLOR);
            }
            if (--pending == 0) loop.quit();
        });
    };
    for (std::size_t i = 0; i < song_ids.size(); ++i) fetch(i, kSekaiAssets);
    if (pending > 0) loop.exec();
    return jackets;
}

QString SusLoader::GetChartData(int song_id, const QString& difficulty) {
    spdlog::info("Downloading chart data for song id: {} difficulty: {}",
                 song_id, difficulty.toUtf8().constData());
    const QString song_id_str =
        QStringLiteral("%1_01").arg(song_id, 4, 10, QLatin1Char('0'));
    const QString path = QStringLiteral("/music/music_score/") + song_id_str +
                         QStringLiteral("/") + difficulty + QStringLiteral(".txt");
    QByteArray data = FetchUrlWithRetry(QUrl(kSekaiAssets + path));
    if (data.isEmpty()) {
        spdlog::info("SusLoader: trying the chart asset mirror");
        data = FetchUrlWithRetry(QUrl(kSekaiAssetsMirror + path));
    }
    return QString::fromUtf8(data);
}

QString SusLoader::SaveChartToFile(const QString& song_title,
                                   const QString& difficulty,
                                   const QString& chart_data,
                                   const QString& output_dir) {
    QDir().mkpath(output_dir);
    const QString filename = MakeSafeFileName(
        song_title + QStringLiteral("_") + difficulty + QStringLiteral(".sus"));
    const QString filepath = QDir(output_dir).filePath(filename);
    QFile f(filepath);
    if (f.exists()) return filepath;
    if (!f.open(QIODevice::WriteOnly)) {
        spdlog::error("SusLoader: failed to open file for write: {} reason: {}",
                      filepath.toUtf8().constData(),
                      f.errorString().toUtf8().constData());
        return QString();
    }
    f.write(chart_data.toUtf8());
    f.close();
    return filepath;
}

QString SusLoader::CheckChartFileExists(const QString& song_title,
                                        const QString& difficulty,
                                        const QString& output_dir) {
    const QString filename = MakeSafeFileName(
        song_title + QStringLiteral("_") + difficulty + QStringLiteral(".sus"));
    const QString filepath = QDir(output_dir).filePath(filename);
    return QFile::exists(filepath) ? filepath : QString();
}

QString SusLoader::NormalizeText(const QString& text) const {
    if (text.isEmpty()) return QString();

    // 1. Unicode NFKC 标准化（全角半角统一）
    QString t = text.normalized(QString::NormalizationForm_KC);
    t = t.toLower();

    // 2. 保留字符范围：
    // - \w (字母数字下划线)
    // - \s (空白)
    // - 日文假名 + 汉字
    // - 小片假名 (31F0-31FF)
    // - 常见符号: ・ー〜♪!?！？()
    static const QRegularExpression re(
        QStringLiteral("[^\\w\\s"
                       "\\x{3040}-\\x{309F}" // 平假名
                       "\\x{30A0}-\\x{30FF}" // 片假名
                       "\\x{31F0}-\\x{31FF}" // 小片假名扩展
                       "\\x{4E00}-\\x{9FFF}" // CJK 基本汉字
                       "ー・〜♪!\\?！？（）()]+"));

    t.replace(re, QString());

    // 3. 压缩多余空白
    return t.simplified();
}

double SusLoader::CalculateSimilarity(const QString& query,
                                      const QString& target,
                                      bool substring_match) const {
    const QString q = query.trimmed().toLower();
    const QString t = target.trimmed().toLower();
    if (q.isEmpty() || t.isEmpty()) return 0.0;
    if (q == t) return 1.0;
    const int n = q.size();
    const int m = t.size();
    std::vector<std::vector<int>> dp(n + 1, std::vector<int>(m + 1));
    for (int i = 0; i <= n; ++i) dp[i][0] = i;
    for (int j = 0; j <= m; ++j) dp[0][j] = j;
    for (int i = 1; i <= n; ++i) {
        for (int j = 1; j <= m; ++j) {
            int cost = (q[i - 1] == t[j - 1]) ? 0 : 1;
            dp[i][j] = std::min(
                {dp[i - 1][j] + 1, dp[i][j - 1] + 1, dp[i - 1][j - 1] + cost});
        }
    }
    int distance = dp[n][m];
    return substring_match
               ? 1.0 - static_cast<double>(distance - std::abs(m - n)) /
                           std::min(n, m)
               : 1.0 - static_cast<double>(distance) / std::max(n, m);
}

std::vector<std::pair<SusLoader::SongInfo, double>> SusLoader::SearchSongByName(
    const QString& song_name, const QString& difficulty, bool exact_match, std::size_t limit) {
    GetSongs(false);
    std::vector<SongInfo> songs;
    {
        std::lock_guard lock(songs_mutex_);
        std::copy_if(songs_.begin(), songs_.end(), std::back_inserter(songs),
                     [&](const SongInfo& s) {
                         return difficulty.isEmpty() ||
                                std::find(s.difficulties.begin(), s.difficulties.end(),
                                          difficulty) != s.difficulties.end();
                     });
    }
    std::vector<std::pair<SongInfo, double>> scored;

    if (exact_match) {
        const QString nq = NormalizeText(song_name);
        for (const auto& s : songs) {
            if (NormalizeText(s.title) == nq) {
                scored.emplace_back(s, 1.0);
            }
        }
    } else {
        auto tryMatch = [&]() {
            auto& list = songs;

            using Pair = std::pair<double, SongInfo>;
            auto cmp = [](const Pair& a, const Pair& b) {
                return a.first > b.first;
            };
            std::priority_queue<Pair, std::vector<Pair>, decltype(cmp)> pq(cmp);

            for (const auto& s : list) {
                const double sim =
                    song_name.size() >= 10 && s.title.size() > song_name.size()
                        ? CalculateSimilarity(song_name, s.title, true)
                        : CalculateSimilarity(song_name, s.title, false);
                pq.emplace(sim, s);
                if (pq.size() > limit) pq.pop();
            }

            std::vector<std::pair<SongInfo, double>> topk;
            topk.reserve(pq.size());
            while (!pq.empty()) {
                topk.emplace_back(pq.top().second, pq.top().first);
                pq.pop();
            }
            std::reverse(topk.begin(), topk.end());
            return topk;
        };

        scored = tryMatch();
    }

    std::vector<std::pair<SusLoader::SongInfo, double>> out;
    out.reserve(scored.size());
    for (const auto& p : scored) out.push_back(p);
    return out;
}

std::shared_ptr<SusLoader::SusResult> SusLoader::LoadSusImpl(
    const QString& song_name, const QString& difficulty, bool force_download,
    bool exact_match) {
    const auto selected = FindSong(song_name, difficulty, exact_match);
    if (!selected) {
        return nullptr;
    }
    return LoadChartImpl(*selected, difficulty, force_download);
}

SusLoader::JacketMatch SusLoader::MatchJacket(
    const cv::Mat& jacket_img, std::vector<std::pair<SongInfo, double>>& matches) const {
    constexpr double kSameJacket = 0.9;
    std::vector<int> ids;
    for (const auto& [song, sim] : matches) ids.push_back(song.id);
    const auto jackets = FetchJackets(ids);

    auto same = matches.end();
    double best = kSameJacket;
    for (std::size_t i = 0; i < jackets.size(); ++i) {
        const double score = jackets[i].empty() ? 0.0 : JacketSimilarity(jacket_img, jackets[i]);
        if (score > best) {
            same = matches.begin() + i;
            best = score;
        }
    }
    if (same != matches.end()) {
        std::rotate(matches.begin(), same, same + 1);
        return JacketMatch::Same;
    }
    return !jackets.empty() && jackets.front().empty() ? JacketMatch::Unknown
                                                       : JacketMatch::Different;
}

std::optional<SusLoader::SongInfo> SusLoader::FindSong(
    const QString& song_name, const QString& difficulty, bool exact_match,
    const DifficultyLevels& observed_levels, const cv::Mat& jacket_img) {
    std::vector<std::pair<SongInfo, double>> matches;
    auto jacket = JacketMatch::Unknown;
    const auto is_confirmed = [&] {
        if (matches.empty() || jacket == JacketMatch::Different) return false;
        const auto& [song, sim] = matches.front();
        return LevelsMatch(song, observed_levels) &&
               (jacket == JacketMatch::Same || !observed_levels.isEmpty() || sim == 1.0);
    };
    const auto search = [&](std::size_t limit) {
        matches = SearchSongByName(song_name, difficulty, exact_match, limit);
        jacket = JacketMatch::Unknown;
        // 歌名完全一致、等级也全部吻合时不必再比封面
        const bool same_name = !matches.empty() && matches.front().second == 1.0;
        if (!jacket_img.empty() && (!same_name || observed_levels.isEmpty() || !is_confirmed())) {
            jacket = MatchJacket(jacket_img, matches);
        }
    };
    search(kCandidates);
    if (!is_confirmed()) {
        // 可能是新歌、追加难度或等级改动
        spdlog::info("SusLoader: song not confirmed, refreshing songs cache");
        if (GetSongs(true)) search(kCandidates);
    }
    if (jacket == JacketMatch::Different) {
        // 可能是歌名错得太多，正确的歌没排进候选
        spdlog::info("SusLoader: no candidate has this jacket, comparing all songs");
        search(SIZE_MAX);
    }
    if (!exact_match) {
        const auto shown = std::min<std::size_t>(matches.size(), 5);
        emit MatchesUpdated({matches.begin(), matches.begin() + shown});
    }
    // 手动输入的歌名可以只输入一部分，画面上的歌必须确认过
    if (matches.empty() ||
        (!jacket_img.empty() && jacket != JacketMatch::Same && !is_confirmed())) {
        spdlog::error("SusLoader: cannot find song for query: {}",
                      song_name.toUtf8().constData());
        return std::nullopt;
    }
    const auto& [selected, sim] = matches.front();
    spdlog::info("SusLoader: selected song: {} (id={}, sim={:.2f}, same jacket={})",
                 selected.title.toUtf8().constData(), selected.id, sim,
                 jacket == JacketMatch::Same);
    return selected;
}

std::shared_ptr<SusLoader::SusResult> SusLoader::LoadChartImpl(
    const SongInfo& selected, const QString& difficulty, bool force_download) {
    // 校验难度
    if (difficulty.isEmpty()) {
        return nullptr;
    }
    if (std::find(selected.difficulties.begin(), selected.difficulties.end(),
                  difficulty) == selected.difficulties.end()) {
        QStringList list;
        for (const auto& d : selected.difficulties) list << d;
        spdlog::error("SusLoader: difficulty not available: {}, available: {}",
                      difficulty.toUtf8().constData(),
                      list.join(", ").toUtf8().constData());
        return nullptr;
    }

    auto path = force_download ? QString{} :
        CheckChartFileExists(selected.title, difficulty, ChartsDir());
    if (path.isEmpty()) {
        const auto chart = GetChartData(selected.id, difficulty);
        if (chart.isEmpty()) {
            spdlog::error("SusLoader: failed to download chart data for song: {} diff: {}",
                          selected.title.toUtf8().constData(), difficulty.toUtf8().constData());
            return nullptr;
        }
        path = SaveChartToFile(selected.title, difficulty, chart, ChartsDir());
        if (path.isEmpty()) {
            spdlog::error("SusLoader: failed to save chart file");
            return nullptr;
        }
    }

    auto result = PrepareChart(path);
    result->title = selected.title;
    result->difficulty = difficulty;
    return result;
}

QString SusLoader::MakeSafeFileName(const QString& base) const {
    static const QRegularExpression invalid(
        QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1F]"));
    QString sanitized = base;
    sanitized.replace(invalid, QStringLiteral("_"));
    while (!sanitized.isEmpty() &&
           (sanitized.endsWith(' ') || sanitized.endsWith('.'))) {
        sanitized.chop(1);
    }
    if (sanitized.isEmpty()) sanitized = QStringLiteral("file");
    return sanitized;
}

QByteArray SusLoader::FetchUrlWithRetry(const QUrl& initial_url, std::chrono::milliseconds timeout,
                                        const QString& http_cache_dir) const {
    spdlog::info("SusLoader: fetching url: {}",
                 initial_url.toString().toUtf8().constData());
    QNetworkAccessManager mgr;
    if (!http_cache_dir.isEmpty()) {
        auto* cache = new QNetworkDiskCache(&mgr);
        cache->setCacheDirectory(http_cache_dir);
        // 让缓存过期，强制向服务器确认有没有更新
        auto meta = cache->metaData(initial_url);
        if (meta.isValid()) {
            meta.setExpirationDate(QDateTime::fromSecsSinceEpoch(0));
            cache->updateMetaData(meta);
        }
        mgr.setCache(cache);
    }
    QEventLoop loop;
    QObject::connect(&mgr, &QNetworkAccessManager::finished, &loop,
                     &QEventLoop::quit);
    QUrl url = initial_url;
    QByteArray data;
    const int max_attempts = 3;
    QString last_error_string;
    int last_http_status = 0;
    int last_qnet_error = 0;
    for (int attempt = 1; attempt <= max_attempts; ++attempt) {
        QNetworkReply* reply = mgr.get(MakeRequest(url, timeout));
        loop.exec();
        const QVariant http_status_var =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
        last_http_status =
            http_status_var.isValid() ? http_status_var.toInt() : 0;
        last_qnet_error = static_cast<int>(reply->error());
        last_error_string = reply->errorString();
        if (reply->error() == QNetworkReply::NoError) {
            data = reply->readAll();
            reply->deleteLater();
            break;
        }
        if (reply->error() == QNetworkReply::TimeoutError) {
            spdlog::warn("SusLoader: request timeout (attempt {}/{}): "
                         "http_status={}",
                         attempt, max_attempts, last_http_status);
        } else {
            spdlog::warn("SusLoader: request failed (attempt {}/{}): "
                         "qnet_error={} reason={} http_status={}",
                         attempt, max_attempts, last_qnet_error,
                         last_error_string.toUtf8().constData(),
                         last_http_status);
        }
        const QVariant redir =
            reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
        if (redir.isValid()) {
            const QUrl new_url = url.resolved(redir.toUrl());
            spdlog::info("SusLoader: redirecting to {}",
                         new_url.toString().toUtf8().constData());
            url = new_url;
        }
        reply->deleteLater();
        if (last_http_status == 403 || last_http_status == 404) {
            return QByteArray();
        }
        if (attempt == max_attempts) {
            spdlog::error("SusLoader: all attempts failed: url={}",
                          initial_url.toString().toUtf8().constData());
            return QByteArray();
        }
    }
    return data;
}

} // namespace psh

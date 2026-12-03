#include "scene/scenes.h"

#include <spdlog/spdlog.h>

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <mutex>
#include <stdexcept>

#include "common/cv_utils.h"
#include "ocr/ocr_utils.h"

namespace psh {

namespace {

bool ContainsRegion(const cv::Mat& image, const cv::Rect& region) {
    return !image.empty() && !region.empty() && region.x >= 0 && region.y >= 0 &&
           region.width <= image.cols - region.x && region.height <= image.rows - region.y;
}

cv::Mat WhiteTextMask(const cv::Mat& image) {
    cv::Mat mask;
    const cv::Scalar lower = image.channels() == 4
        ? cv::Scalar(210, 210, 210, 0) : cv::Scalar::all(210);
    cv::inRange(image, lower, cv::Scalar::all(255), mask);
    return mask;
}

QString NormalizeCheckText(QString text) {
    static const QRegularExpression whitespace(QStringLiteral("\\s+"),
        QRegularExpression::UseUnicodePropertiesOption);
    return text.normalized(QString::NormalizationForm_KC).remove(whitespace);
}

} // namespace

std::shared_ptr<const Scene> Scenes::GetScene(SceneId id) {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    auto scene = inst.scenes_.value(GetSceneDefinition(id).name);
    if (!scene || !scene->HasCheck()) {
        throw std::runtime_error(
            "Scene configuration is unavailable: " + GetSceneDefinition(id).name.toStdString());
    }
    return scene;
}

Scene Scenes::GetSceneCopy(const QString& name) {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    const auto stored = inst.scenes_.value(name);
    lock.unlock();
    if (!stored) {
        throw std::out_of_range("Unknown scene name");
    }
    Scene scene = *stored;
    scene.full_img = scene.full_img.clone();
    return scene;
}

std::shared_ptr<const Scene> Scenes::MatchScene(
    const std::vector<SceneId>& ids, const cv::Mat& img, std::optional<double> min_psnr) {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    const auto scenes = inst.scenes_;
    lock.unlock();
    for (SceneId id : ids) {
        if (static_cast<std::size_t>(id) >= GetSceneDefinitions().size()) {
            continue;
        }
        auto scene = scenes.value(GetSceneDefinition(id).name);
        if (scene && scene->HasCheck() &&
            scene->Check(img, min_psnr.value_or(scene->min_match_psnr_))) {
            return scene;
        }
    }
    return nullptr;
}

void Scenes::Reload() {
    auto& inst = instance();
    std::unique_lock lock(inst.mutex_);
    inst.loadScenes();
}

void Scenes::SaveScene(const Scene& scene) {
    if (!IsValidSceneName(scene.name)) {
        throw std::invalid_argument("Invalid scene name");
    }
    auto& inst = instance();
    std::unique_lock lock(inst.mutex_);
    const QDir root(GetScenesDir());
    scene.SaveToDir(root.filePath(scene.name));
    inst.loadScenes();
}

void Scenes::DeleteScene(const QString& name) {
    if (!IsValidSceneName(name)) {
        throw std::invalid_argument("Invalid scene name");
    }
    auto& inst = instance();
    std::unique_lock lock(inst.mutex_);
    const QDir root(GetScenesDir());
    const QFileInfo entry(root.absoluteFilePath(name));
    if (entry.isSymLink() || entry.isJunction() ||
        (entry.exists() && (!entry.isDir() ||
            QFileInfo(entry.canonicalFilePath()).path() != root.canonicalPath()))) {
        throw std::runtime_error("Invalid scene directory");
    }
    if (entry.exists()) {
        const QString directory = entry.canonicalFilePath();
        QDirIterator children(directory,
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
            QDirIterator::Subdirectories);
        while (children.hasNext()) {
            const auto child = children.nextFileInfo();
            if (child.isSymLink() || child.isJunction()) {
                throw std::runtime_error("The scene directory contains a filesystem link");
            }
        }
        if (!QDir(directory).removeRecursively()) {
            inst.loadScenes();
            throw std::runtime_error("Could not completely delete the scene directory");
        }
    }
    inst.loadScenes();
}

QStringList Scenes::GetSceneNames() {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    const QDir root(GetScenesDir());
    QStringList names;
    for (auto it = inst.scenes_.cbegin(); it != inst.scenes_.cend(); ++it) {
        if (QFileInfo(root.filePath(it.key())).isDir()) {
            names.append(it.key());
        }
    }
    names.sort();
    return names;
}

bool Scenes::IsValidSceneName(const QString& name) {
    static const QRegularExpression valid(R"(\A[\p{L}\p{N}_-]{1,80}\z)");
    static const QRegularExpression reserved(
        R"(\A(?:CON|PRN|AUX|NUL|(?:COM|LPT)[0-9\x{B9}\x{B2}\x{B3}])\z)",
        QRegularExpression::CaseInsensitiveOption);
    return valid.match(name).hasMatch() && !reserved.match(name).hasMatch();
}

QString Scenes::GetScenesDir() {
    QString dir = qEnvironmentVariable("PJSH_SCENES_DIR");
    if (dir.isEmpty()) {
        dir = QCoreApplication::applicationDirPath() + "/scenes";
    }
    return dir;
}

Scenes& Scenes::instance() {
    static Scenes inst;
    return inst;
}

Scene Scenes::ParseSceneDir(const QString& dirPath,
                            const QString& name, SceneId id) {
    Scene scene;
    scene.name = name;
    scene.id = id;
    int version = 0;

    QDir scene_dir(dirPath);

    // 1) 完整截图（screen.png）
    QFile screenFile(scene_dir.filePath("screen.png"));
    if (screenFile.open(QIODevice::ReadOnly)) {
        QByteArray data = screenFile.readAll();
        std::vector<uchar> buf(data.begin(), data.end());
        scene.full_img = cv::imdecode(buf, cv::IMREAD_COLOR);
    }

    // 2) scene.json（check + buttons/points/rects/areas）
    QFile jsonFile(scene_dir.filePath("scene.json"));
    if (jsonFile.exists() && jsonFile.open(QIODevice::ReadOnly)) {
        QByteArray data = jsonFile.readAll();
        QJsonDocument doc = QJsonDocument::fromJson(data);
        if (doc.isObject()) {
            QJsonObject root = doc.object();
            version = root.value("version").toInt();

            // check（识别区域）
            if (root.contains("check")) {
                QJsonObject c = root["check"].toObject();
                scene.check_rect = cv::Rect(c["x"].toInt(), c["y"].toInt(),
                                         c["width"].toInt(),
                                         c["height"].toInt());
                const auto method = c.value("method");
                if (method == QStringLiteral("white_text")) {
                    scene.check_method = Scene::CheckMethod::WhiteText;
                } else if (method == QStringLiteral("ocr")) {
                    scene.check_method = Scene::CheckMethod::Ocr;
                    scene.check_text = c.value("text").toString();
                } else if (!method.isUndefined() && method != QStringLiteral("psnr")) {
                    scene.check_method = Scene::CheckMethod::Unknown;
                }
            }

            auto readItems = [&](const char* group, auto& items, auto parse) {
                const auto object = root.value(group).toObject();
                for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                    if (!it.key().isEmpty()) {
                        items.insert(it.key(), parse(it.value()));
                    }
                }
            };
            auto readPoint = [](const QJsonValue& value) -> std::optional<cv::Point> {
                const auto coords = value.toArray();
                if (coords.size() != 2) {
                    return std::nullopt;
                }
                return cv::Point(coords[0].toInt(), coords[1].toInt());
            };
            readItems("buttons", scene.btns, readPoint);
            readItems("points", scene.points, readPoint);
            readItems("rects", scene.rects, [&](const QJsonValue& value) -> std::optional<cv::Rect> {
                const auto rect = value.toObject();
                const auto topLeft = readPoint(rect.value("tl"));
                if (!topLeft || !rect.contains("width") || !rect.contains("height")) {
                    return std::nullopt;
                }
                return cv::Rect(topLeft->x, topLeft->y,
                                rect.value("width").toInt(), rect.value("height").toInt());
            });
            readItems("areas", scene.areas, [&](const QJsonValue& value) -> std::optional<Scene::Area> {
                const auto corners = value.toArray();
                if (corners.size() != 4) {
                    return std::nullopt;
                }
                std::vector<cv::Point2f> points;
                for (const auto& corner : corners) {
                    const auto point = readPoint(corner);
                    if (!point) {
                        return std::nullopt;
                    }
                    points.emplace_back(point->x, point->y);
                }
                Scene::Area area;
                Scene::BuildArea(points, area);
                return area;
            });
        }
    }

    if (version == 0 &&
        (id == SceneId::SoloSongPlaying || id == SceneId::MultiSongPlaying)) {
        // Supply fields introduced after the original playing scene files.
        if (!scene.areas.contains(GetSceneItemName(SceneItem::Track))) {
            Scene::Area track;
            Scene::BuildArea({{610, 0}, {669, 0}, {1270, 720}, {10, 720}}, track);
            scene.areas.insert(GetSceneItemName(SceneItem::Track), track);
        }
        for (const auto item : {SceneItem::NoteCheckTop, SceneItem::NoteCheckBottom,
                                SceneItem::NoteEntry}) {
            const auto name = GetSceneItemName(item);
            if (!scene.points.contains(name)) {
                const int y = item == SceneItem::NoteCheckTop ? 80
                    : item == SceneItem::NoteCheckBottom ? 270 : 150;
                scene.points.insert(name, cv::Point(640, y));
            }
        }
        if (!scene.rects.contains(GetSceneItemName(SceneItem::HitLine))) {
            scene.rects.insert(GetSceneItemName(SceneItem::HitLine), cv::Rect(137, 543, 1005, 48));
        }
    }

    scene.RebuildCheck();
    return scene;
}

void Scenes::loadScenes() {
    const QString root = GetScenesDir();
    const QDir baseDir(root);
    QHash<QString, std::shared_ptr<const Scene>> loaded;
    if (!baseDir.exists()) {
        spdlog::warn("场景目录不存在: {}", root.toStdString());
    }
    int configured = 0;
    auto load = [&](const QString& name, SceneId id) {
        Scene scene = ParseSceneDir(baseDir.filePath(name), name, id);
        using namespace std::chrono_literals;
        switch (id) {
        case SceneId::SoloSongPlaying:
        case SceneId::MultiSongPlaying:
            scene.stable_for = 0ms;
            scene.min_match_psnr_ = 40.0;
            break;
        case SceneId::EventChoosing:
        case SceneId::StoryChoosing1:
        case SceneId::StoryChoosing2:
        case SceneId::StoryConfirm:
        case SceneId::StoryReading:
        case SceneId::StoryReward:
            scene.stable_for = 250ms;
            break;
        case SceneId::SoloLiveClear:
        case SceneId::MultiLiveClear:
            scene.stable_for = 200ms;
            break;
        case SceneId::MultiRoomDisbanded:
            scene.stable_for = 0ms;
            break;
        default:
            break;
        }
        if (!scene.HasCheck()) {
            spdlog::warn("Scene '{}': missing or invalid recognition configuration ({})",
                         name.toStdString(), root.toStdString());
        } else {
            ++configured;
        }
        loaded.insert(name, std::make_shared<const Scene>(std::move(scene)));
    };
    for (const auto& definition : GetSceneDefinitions()) {
        load(definition.name, definition.id);
    }
    for (const QString& name : baseDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        if (IsValidSceneName(name) && !loaded.contains(name) &&
            QFileInfo(baseDir.filePath(name + "/scene.json")).isFile()) {
            load(name, SceneId::Count);
        }
    }

    scenes_ = std::move(loaded);
    spdlog::info("场景识别配置已加载: {} 个场景", configured);
}

bool Scene::HasCheck() const {
    switch (check_method) {
    case CheckMethod::Psnr:
    case CheckMethod::WhiteText:
        return !check_img_.empty();
    case CheckMethod::Ocr:
        return !check_rect.empty() && check_rect.x >= 0 && check_rect.y >= 0 &&
               !NormalizeCheckText(check_text).isEmpty();
    case CheckMethod::Unknown:
        return false;
    }
    return false;
}

void Scene::RebuildCheck() {
    check_img_.release();
    if (check_method == CheckMethod::Ocr || check_method == CheckMethod::Unknown ||
        !ContainsRegion(full_img, check_rect)) {
        return;
    }
    const auto roi = full_img(check_rect);
    if (check_method == CheckMethod::Psnr) {
        check_img_ = roi.clone();
    } else {
        auto mask = WhiteTextMask(roi);
        if (cv::countNonZero(mask) > 0) {
            check_img_ = std::move(mask);
        }
    }
}

void Scene::BuildArea(const std::vector<cv::Point2f>& src_pts, Area& out) {
    out.src_pts = src_pts;
    out.M = cv::Mat();
    out.width = 0;
    out.height = 0;
    if (src_pts.size() == 4) {
        float width1 = cv::norm(src_pts[0] - src_pts[1]);
        float width2 = cv::norm(src_pts[2] - src_pts[3]);
        float height1 = cv::norm(src_pts[0] - src_pts[3]);
        float height2 = cv::norm(src_pts[1] - src_pts[2]);
        int width = static_cast<int>(std::max(width1, width2));
        int height = static_cast<int>(std::max(height1, height2));
        if (width > 0 && height > 0) {
            std::vector<cv::Point2f> dst_pts = {
                cv::Point2f(0, 0), cv::Point2f(width - 1, 0),
                cv::Point2f(width - 1, height - 1), cv::Point2f(0, height - 1)};
            out.M = cv::getPerspectiveTransform(src_pts, dst_pts);
            out.width = width;
            out.height = height;
        }
    }
}

void Scene::SaveToDir(const QString& dirPath) const {
    if (check_method == CheckMethod::Unknown) {
        throw std::runtime_error("Unknown scene recognition method");
    }
    if (check_method != CheckMethod::Psnr) {
        Scene validated = *this;
        validated.RebuildCheck();
        if (!validated.HasCheck()) {
            throw std::runtime_error("Invalid scene recognition region, template or text");
        }
    }
    if (!QDir().mkpath(dirPath)) {
        throw std::runtime_error("Could not create scene directory");
    }
    const QDir dir(dirPath);
    auto writeFile = [&](const QString& filename, const char* data, qint64 size) {
        QSaveFile file(dir.filePath(filename));
        if (!file.open(QIODevice::WriteOnly) || file.write(data, size) != size || !file.commit()) {
            throw std::runtime_error(file.errorString().toUtf8().constData());
        }
    };

    if (!full_img.empty()) {
        std::vector<uchar> buf;
        if (!cv::imencode(".png", full_img, buf)) {
            throw std::runtime_error("Could not encode scene screenshot");
        }
        writeFile("screen.png", reinterpret_cast<const char*>(buf.data()),
                  static_cast<qint64>(buf.size()));
    }

    QJsonObject root{{"version", 1}};
    if (!check_rect.empty()) {
        QJsonObject check{{"x", check_rect.x}, {"y", check_rect.y},
                          {"width", check_rect.width}, {"height", check_rect.height}};
        if (check_method == CheckMethod::WhiteText) {
            check["method"] = QStringLiteral("white_text");
        } else if (check_method == CheckMethod::Ocr) {
            check["method"] = QStringLiteral("ocr");
            check["text"] = check_text;
        }
        root["check"] = check;
    }

    auto writeItems = [&](const char* group, const auto& items, auto serialize) {
        QJsonObject object;
        for (auto it = items.constBegin(); it != items.constEnd(); ++it) {
            object[it.key()] = it.value() ? QJsonValue(serialize(*it.value()))
                                         : QJsonValue(QJsonValue::Null);
        }
        root[group] = object;
    };
    auto writePoint = [](const cv::Point& point) { return QJsonArray{point.x, point.y}; };
    writeItems("buttons", btns, writePoint);
    writeItems("points", points, writePoint);
    writeItems("rects", rects, [&](const cv::Rect& rect) {
        return QJsonObject{{"tl", writePoint(rect.tl())},
                           {"width", rect.width}, {"height", rect.height}};
    });
    writeItems("areas", areas, [](const Area& area) {
        QJsonArray corners;
        for (const auto& point : area.src_pts) {
            corners.append(QJsonArray{cvRound(point.x), cvRound(point.y)});
        }
        return corners;
    });

    const QByteArray data = QJsonDocument(root).toJson(QJsonDocument::Indented);
    writeFile("scene.json", data.constData(), data.size());
}

bool Scene::Check(const cv::Mat& img, double min_psnr) const {
    if (!HasCheck() || !ContainsRegion(img, check_rect)) {
        return false;
    }

    const auto roi = img(check_rect);
    switch (check_method) {
    case CheckMethod::Psnr:
        return roi.type() == check_img_.type() && CalcSimilarity(roi, check_img_) >= min_psnr;
    case CheckMethod::WhiteText: {
        constexpr double kMinOverlap = 0.75;
        const auto mask = WhiteTextMask(roi);
        cv::Mat intersection;
        cv::bitwise_and(mask, check_img_, intersection);
        const double common = cv::countNonZero(intersection);
        const double total = cv::countNonZero(mask) + cv::countNonZero(check_img_) - common;
        return common >= kMinOverlap * total;
    }
    case CheckMethod::Ocr:
        return NormalizeCheckText(RecognizeJapaneseTextLine(roi))
            .contains(NormalizeCheckText(check_text));
    case CheckMethod::Unknown:
        return false;
    }
    return false;
}

cv::Point Scene::GetPoint(SceneItem item) const {
    const auto value = points.constFind(GetSceneItemName(item));
    if (value == points.constEnd() || !*value) {
        spdlog::error("Point '{}' not found", GetSceneItemName(item).toStdString());
        return cv::Point(-1, -1);
    }
    return **value;
}

cv::Point Scene::GetButton(SceneItem item) const {
    const auto value = btns.constFind(GetSceneItemName(item));
    if (value == btns.constEnd() || !*value) {
        spdlog::error("Button '{}' not found", GetSceneItemName(item).toStdString());
        return cv::Point(-1, -1);
    }
    return **value;
}

cv::Rect Scene::GetRect(SceneItem item) const {
    const auto value = rects.constFind(GetSceneItemName(item));
    if (value == rects.constEnd() || !*value) {
        spdlog::error("Rect '{}' not found", GetSceneItemName(item).toStdString());
        return {};
    }
    return **value;
}

cv::Mat Scene::GetRect(const cv::Mat& img, SceneItem item) const {
    const auto r = GetRect(item);
    if (r.empty() || r.x < 0 || r.y < 0 || r.x + r.width > img.cols ||
        r.y + r.height > img.rows) {
        return cv::Mat();
    }
    return img(r).clone();
}

Scene::Area Scene::GetArea(SceneItem item) const {
    const auto value = areas.constFind(GetSceneItemName(item));
    if (value == areas.constEnd() || !*value) {
        spdlog::error("Area '{}' not found", GetSceneItemName(item).toStdString());
        return {};
    }
    return **value;
}

} // namespace psh

#include "screen/events.h"

#include <spdlog/spdlog.h>

#include <QCoreApplication>

#include <algorithm>

#include "common/time_utils.h"
#include "common/cv_utils.h"

namespace psh {

const Event& Events::GetEvent(const QString& name) {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    auto it = inst.events_.find(name);
    if (it == inst.events_.end()) {
        throw std::runtime_error("Invalid event name");
    }
    return it.value();
}

Event Events::GetEventCopy(const QString& name) {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    auto it = inst.events_.find(name);
    if (it == inst.events_.end()) {
        throw std::runtime_error("Invalid event name");
    }
    Event ev = it.value();
    if (!ev.full_img.empty()) {
        ev.full_img = ev.full_img.clone();
    }
    return ev;
}

const Event* Events::MatchEventByName(const std::vector<QString>& names,
                                      cv::Mat img, double min_psnr) {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    for (const auto& name : names) {
        auto it = inst.events_.find(name);
        if (it == inst.events_.end()) {
            continue;
        }
        const Event& event = it.value();
        if (event.Check(img, min_psnr)) {
            return &event;
        }
    }
    return nullptr;
}

void Events::Reload() {
    auto& inst = instance();
    std::unique_lock lock(inst.mutex_);
    inst.loadEvents();
}

void Events::SaveEvent(const Event& ev) {
    QString root = GetEventsDir();
    QDir().mkpath(root);
    QString dirPath = QDir(root).filePath(ev.name);
    ev.SaveToDir(dirPath);
    Reload();
}

QString Events::GetEventsDir() {
    QString dir = qEnvironmentVariable("PJSH_EVENTS_DIR");
    if (dir.isEmpty()) {
        dir = QCoreApplication::applicationDirPath() + "/events";
    }
    return dir;
}

QStringList Events::GetSceneNames() {
    auto& inst = instance();
    std::shared_lock lock(inst.mutex_);
    QStringList names = inst.events_.keys();
    names.sort();
    return names;
}

Events& Events::instance() {
    static Events inst;
    return inst;
}

Event Events::ParseEventDir(const QString& dirPath, const QString& name) {
    Event ev;
    ev.name = name;

    QDir evDir(dirPath);

    // 1) 完整截图（screen.png）
    QFile screenFile(evDir.filePath("screen.png"));
    if (screenFile.open(QIODevice::ReadOnly)) {
        QByteArray data = screenFile.readAll();
        std::vector<uchar> buf(data.begin(), data.end());
        ev.full_img = cv::imdecode(buf, cv::IMREAD_COLOR);
    }

    // 2) event.json（check + buttons/points/rects/areas）
    QFile jsonFile(evDir.filePath("event.json"));
    if (jsonFile.exists() && jsonFile.open(QIODevice::ReadOnly)) {
        QByteArray data = jsonFile.readAll();
        QJsonDocument doc = QJsonDocument::fromJson(data);
        if (doc.isObject()) {
            QJsonObject root = doc.object();

            // check（识别区域）
            if (root.contains("check")) {
                QJsonObject c = root["check"].toObject();
                ev.check_rect = cv::Rect(c["x"].toInt(), c["y"].toInt(),
                                         c["width"].toInt(),
                                         c["height"].toInt());
            }

            // buttons
            if (root.contains("buttons")) {
                QJsonObject obj = root["buttons"].toObject();
                for (auto it = obj.begin(); it != obj.end(); ++it) {
                    QJsonArray arr = it.value().toArray();
                    if (arr.size() == 2)
                        ev.btns[it.key()] =
                            cv::Point(arr[0].toInt(), arr[1].toInt());
                }
            }

            // points
            if (root.contains("points")) {
                QJsonObject obj = root["points"].toObject();
                for (auto it = obj.begin(); it != obj.end(); ++it) {
                    QJsonArray arr = it.value().toArray();
                    if (arr.size() == 2)
                        ev.points[it.key()] =
                            cv::Point(arr[0].toInt(), arr[1].toInt());
                }
            }

            // rects
            if (root.contains("rects")) {
                QJsonObject obj = root["rects"].toObject();
                for (auto it = obj.begin(); it != obj.end(); ++it) {
                    QJsonObject robj = it.value().toObject();
                    if (robj.contains("tl") && robj.contains("width") &&
                        robj.contains("height")) {
                        QJsonArray tl = robj["tl"].toArray();
                        if (tl.size() == 2) {
                            int x = tl[0].toInt();
                            int y = tl[1].toInt();
                            int w = robj["width"].toInt();
                            int h = robj["height"].toInt();
                            ev.rects[it.key()] = cv::Rect(x, y, w, h);
                        }
                    }
                }
            }

            // areas
            if (root.contains("areas")) {
                QJsonObject obj = root["areas"].toObject();
                for (auto it = obj.begin(); it != obj.end(); ++it) {
                    QJsonArray arr = it.value().toArray();
                    if (arr.size() == 4) {
                        std::vector<cv::Point2f> src_pts;
                        for (int i = 0; i < 4; i++) {
                            QJsonArray pt = arr[i].toArray();
                            if (pt.size() == 2) {
                                src_pts.emplace_back(pt[0].toInt(),
                                                     pt[1].toInt());
                            }
                        }
                        if (src_pts.size() == 4) {
                            Event::Area area;
                            Event::BuildArea(src_pts, area);
                            ev.areas[it.key()] = area;
                        }
                    }
                }
            }
        }
    }

    ev.RebuildCheck();

    return ev;
}

void Events::loadEvents() {
    const QString root = GetEventsDir();
    const QDir baseDir(root);
    QHash<QString, Event> loaded;
    if (!baseDir.exists()) {
        spdlog::warn("场景目录不存在: {}", root.toStdString());
    }
    const QStringList eventNames =
        baseDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString& name : eventNames) {
        Event event = ParseEventDir(baseDir.filePath(name), name);
        if (event.check_img_.empty()) {
            spdlog::warn("Skipping scene '{}': missing or invalid screenshot/check region ({})",
                         name.toStdString(), root.toStdString());
            continue;
        }
        loaded.insert(name, std::move(event));
    }

    events_ = std::move(loaded);
    spdlog::info("场景识别配置已加载: {} 个场景", events_.size());
}

void Event::RebuildCheck() {
    check_img_.release();
    if (full_img.empty() || check_rect.width <= 0 || check_rect.height <= 0) {
        return;
    }
    cv::Rect r = check_rect;
    if (r.x < 0 || r.y < 0 || r.x + r.width > full_img.cols ||
        r.y + r.height > full_img.rows) {
        return;
    }
    check_img_ = full_img(r).clone();
}

void Event::BuildArea(const std::vector<cv::Point2f>& src_pts, Area& out) {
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

void Event::SaveToDir(const QString& dirPath) const {
    QDir().mkpath(dirPath);

    // screen.png
    if (!full_img.empty()) {
        std::vector<uchar> buf;
        if (cv::imencode(".png", full_img, buf)) {
            QFile f(QDir(dirPath).filePath("screen.png"));
            if (f.open(QIODevice::WriteOnly)) {
                f.write(reinterpret_cast<const char*>(buf.data()),
                        static_cast<qint64>(buf.size()));
            }
        }
    }

    // event.json
    QJsonObject root;

    QJsonObject check;
    check["x"] = check_rect.x;
    check["y"] = check_rect.y;
    check["width"] = check_rect.width;
    check["height"] = check_rect.height;
    root["check"] = check;

    QJsonObject buttonsJson;
    for (auto it = btns.begin(); it != btns.end(); ++it) {
        QJsonArray arr;
        arr.append(it.value().x);
        arr.append(it.value().y);
        buttonsJson[it.key()] = arr;
    }
    root["buttons"] = buttonsJson;

    QJsonObject pointsJson;
    for (auto it = points.begin(); it != points.end(); ++it) {
        QJsonArray arr;
        arr.append(it.value().x);
        arr.append(it.value().y);
        pointsJson[it.key()] = arr;
    }
    root["points"] = pointsJson;

    QJsonObject rectsJson;
    for (auto it = rects.begin(); it != rects.end(); ++it) {
        QJsonArray tl;
        tl.append(it.value().x);
        tl.append(it.value().y);
        QJsonObject r;
        r["tl"] = tl;
        r["width"] = it.value().width;
        r["height"] = it.value().height;
        rectsJson[it.key()] = r;
    }
    root["rects"] = rectsJson;

    QJsonObject areasJson;
    for (auto it = areas.begin(); it != areas.end(); ++it) {
        QJsonArray arr;
        for (const auto& pt : it.value().src_pts) {
            QJsonArray corner;
            corner.append(cvRound(pt.x));
            corner.append(cvRound(pt.y));
            arr.append(corner);
        }
        areasJson[it.key()] = arr;
    }
    root["areas"] = areasJson;

    QJsonDocument doc(root);
    QFile jsonFile(QDir(dirPath).filePath("event.json"));
    if (jsonFile.open(QIODevice::WriteOnly)) {
        jsonFile.write(doc.toJson(QJsonDocument::Indented));
    }
}

bool Event::Check(const cv::Mat& img, double min_psnr) const {
    if (check_img_.empty()) {
        spdlog::error("Check image is empty");
        return false;
    }

    if (check_rect.x < 0 || check_rect.y < 0 ||
        check_rect.x + check_rect.width > img.cols ||
        check_rect.y + check_rect.height > img.rows) {
        return false;
    }

    cv::Mat roi = img(check_rect);
    return CalcSimilarity(roi, check_img_) >= min_psnr;
}

cv::Point Event::GetPoint(const QString& name) const {
    if (!points.contains(name)) {
        spdlog::error("Point '{}' not found", name.toStdString());
        return cv::Point(-1, -1);
    }
    return points[name];
}

cv::Point Event::GetButton(const QString& name) const {
    if (!btns.contains(name)) {
        spdlog::error("Button '{}' not found", name.toStdString());
        return cv::Point(-1, -1);
    }
    return btns[name];
}

cv::Mat Event::GetRect(const cv::Mat& img, const QString& name) const {
    if (!rects.contains(name)) {
        spdlog::error("Rect '{}' not found", name.toStdString());
        return cv::Mat();
    }
    cv::Rect r = rects.value(name);
    if (r.x < 0 || r.y < 0 || r.x + r.width > img.cols ||
        r.y + r.height > img.rows) {
        return cv::Mat();
    }
    return img(r).clone();
}

Event::Area Event::GetArea(const QString& name) const {
    if (!areas.contains(name)) {
        spdlog::error("Area '{}' not found", name.toStdString());
        return {};
    }
    return areas[name];
}

} // namespace psh

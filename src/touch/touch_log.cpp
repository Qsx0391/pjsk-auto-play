#include "touch/touch_log.h"

#include <algorithm>
#include <climits>

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>
#include <spdlog/spdlog.h>

#include <MikuMikuWorld/Score.h>

namespace psh {
namespace {

QString SaveTouchLog(const TouchLog& log) {
    const QDir dir(TouchLogDirectory());
    if (!dir.mkpath(QStringLiteral("."))) return QStringLiteral("无法创建触控日志目录。");

    QJsonArray events;
    for (const auto& event : log.events) {
        const auto action = event.action == TouchAction::Down ? QStringLiteral("down")
            : event.action == TouchAction::Move ? QStringLiteral("move") : QStringLiteral("up");
        events.append(QJsonArray{event.time_ms, event.slot, action, event.pos.x, event.pos.y});
    }
    const auto file_name = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"))
        + QStringLiteral("-") + QUuid::createUuid().toString(QUuid::WithoutBraces)
        + QStringLiteral(".touch.json");
    QSaveFile output(dir.filePath(file_name));
    if (!output.open(QIODevice::WriteOnly)) return output.errorString();
    const auto data = QJsonDocument(QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("song"), log.song},
        {QStringLiteral("chart_id"), log.chart_id},
        {QStringLiteral("hit_line"), QJsonArray{log.hit_line.pos.x, log.hit_line.pos.y, log.hit_line.length}},
        {QStringLiteral("end_ms"), log.end_ms},
        {QStringLiteral("events"), events},
    }).toJson(QJsonDocument::Compact);
    if (output.write(data) != data.size() || !output.commit()) return output.errorString();
    spdlog::info("Touch log saved: {}", output.fileName().toStdString());
    return {};
}

bool ReadInt(const QJsonValue& value, int& result) {
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (number < INT_MIN || number > INT_MAX) return false;
    result = static_cast<int>(number);
    return number == result;
}

} // namespace

QString TouchLogDirectory() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
        .filePath(QStringLiteral("touch-logs"));
}

QString TouchLogChartId(const MikuMikuWorld::Score& score) {
    QByteArray data;
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << quint32(score.notes.size()) << quint32(score.tempoChanges.size());
    for (const auto& [id, note] : score.notes) {
        stream << qint32(note.tick) << qint32(note.lane) << qint32(note.width)
               << quint8(note.getType()) << quint8(note.flick) << note.friction << note.critical;
    }
    for (const auto& tempo : score.tempoChanges) stream << qint32(tempo.tick) << tempo.bpm;
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString LoadTouchLog(const QString& path, TouchLog& log) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return file.errorString();
    QJsonParseError parse_error;
    const auto data = QJsonDocument::fromJson(file.readAll(), &parse_error);
    if (parse_error.error != QJsonParseError::NoError) return parse_error.errorString();
    const auto root = data.object();
    if (root.value(QStringLiteral("version")).toInt() != 1) return QStringLiteral("不支持的触控日志格式。");

    TouchLog parsed;
    parsed.song = root.value(QStringLiteral("song")).toString();
    parsed.chart_id = root.value(QStringLiteral("chart_id")).toString();
    const auto hit_line = root.value(QStringLiteral("hit_line")).toArray();
    if (hit_line.size() != 3 || !ReadInt(hit_line[0], parsed.hit_line.pos.x) ||
        !ReadInt(hit_line[1], parsed.hit_line.pos.y) || !ReadInt(hit_line[2], parsed.hit_line.length) ||
        parsed.hit_line.length <= 0 || !ReadInt(root.value(QStringLiteral("end_ms")), parsed.end_ms) ||
        !root.value(QStringLiteral("events")).isArray()) {
        return QStringLiteral("触控日志缺少有效的判定线、时间或事件数据。");
    }
    const auto events = root.value(QStringLiteral("events")).toArray();
    parsed.events.reserve(events.size());
    for (const auto& value : events) {
        const auto row = value.toArray();
        TouchLogEvent event{};
        if (row.size() != 5 || !ReadInt(row[0], event.time_ms) || !ReadInt(row[1], event.slot) ||
            !ReadInt(row[3], event.pos.x) || !ReadInt(row[4], event.pos.y) || event.slot < 0 ||
            (!parsed.events.empty() && event.time_ms < parsed.events.back().time_ms) ||
            event.time_ms > parsed.end_ms) {
            return QStringLiteral("触控日志包含无效或乱序的事件。");
        }
        const auto action = row[2].toString();
        if (action == QStringLiteral("down")) event.action = TouchAction::Down;
        else if (action == QStringLiteral("move")) event.action = TouchAction::Move;
        else if (action == QStringLiteral("up")) event.action = TouchAction::Up;
        else return QStringLiteral("触控日志包含未知的触控动作。");
        parsed.events.push_back(event);
    }
    log = std::move(parsed);
    return {};
}

void TouchLogRecorder::Start(TouchExecutor& executor, TimePoint origin, HorizontalSegment hit_line,
                             QString song, QString chart_id) {
    origin_ = origin;
    log_.hit_line = hit_line;
    log_.song = std::move(song);
    log_.chart_id = std::move(chart_id);
    executor.SetDispatchObserver([this](TimePoint time, TouchAction action, int slot, cv::Point pos) {
        if (truncated_) return;
        try {
            log_.events.push_back({static_cast<int>((time - origin_).count()), action, slot, pos});
        } catch (const std::bad_alloc&) {
            truncated_ = true;
        }
    });
    started_ = true;
}

TouchLogRecorder::~TouchLogRecorder() {
    if (!started_) return;
    try {
        log_.end_ms = static_cast<int>((Now() - origin_).count());
        if (truncated_) spdlog::warn("Touch log is incomplete: event buffer allocation failed");
        const auto error = SaveTouchLog(log_);
        if (!error.isEmpty()) spdlog::warn("Could not save touch log: {}", error.toStdString());
    } catch (const std::exception& error) {
        spdlog::warn("Could not save touch log: {}", error.what());
    }
}

} // namespace psh

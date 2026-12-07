#include "sus/trajectory_plot.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <limits>
#include <map>

#include <QFileInfo>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QSaveFile>
#include <QStringList>

#include <MikuMikuWorld/SusParser.h>

#include "sus/hold_trajectory.h"

namespace psh {
namespace {

constexpr Milliseconds kGapInterval{5};
constexpr Milliseconds kMinimumPlotSpan{1008};
constexpr Milliseconds kMaximumPlotSpan{10000};
constexpr int kImageScale = 2;
constexpr double kLaneCount = 12.0;
const QColor kText("#17253b");
const QColor kMuted("#465874");
const std::array<QColor, 8> kHoldColors{
    QColor("#006bc7"), QColor("#c84224"), QColor("#167a53"), QColor("#8741b3"),
    QColor("#aa3661"), QColor("#227b82"), QColor("#77510e"), QColor("#4656aa")};

struct TimeRange {
    Milliseconds begin;
    Milliseconds end;

    qreal fraction(Milliseconds time) const {
        return static_cast<qreal>((time - begin).count()) / (end - begin).count();
    }
};

QPointF PlotPoint(const QRectF& area, TimeRange time, Milliseconds offset,
                  double value, double maximum) {
    return {area.left() + area.width() * time.fraction(offset),
            area.bottom() - area.height() * value / maximum};
}

void SetText(QPainter& painter, int size, QColor color, bool bold = false) {
    auto font = painter.font();
    font.setFamilies({QStringLiteral("Microsoft YaHei UI"), QStringLiteral("Microsoft YaHei"),
                      QStringLiteral("Segoe UI")});
    font.setPixelSize(size);
    font.setBold(bold);
    painter.setFont(font);
    painter.setPen(color);
}

void DrawPanel(QPainter& painter, const QRectF& card, const QString& title,
               const QString& subtitle) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(Qt::white);
    painter.drawRoundedRect(card, 14, 14);
    SetText(painter, 20, kText, true);
    const auto header = card.adjusted(24, 9, -24, 0);
    painter.drawText(QRectF(header.topLeft(), QSizeF(header.width(), 27)),
                     Qt::AlignLeft | Qt::AlignVCenter, title);
    SetText(painter, 14, kMuted);
    painter.drawText(QRectF(header.topLeft(), QSizeF(header.width(), 27)),
                     Qt::AlignRight | Qt::AlignVCenter, subtitle);
}

void DrawAxes(QPainter& painter, const QRectF& area, TimeRange time,
              double maximum, const std::vector<double>& y_ticks) {
    SetText(painter, 13, kMuted);
    for (const auto value : y_ticks) {
        const auto y = PlotPoint(area, time, time.begin, value, maximum).y();
        painter.setPen(QColor("#dce4ef"));
        painter.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        painter.setPen(kMuted);
        painter.drawText(QRectF(area.left() - 55, y - 10, 45, 20),
                         Qt::AlignRight | Qt::AlignVCenter, QString::number(value));
    }
    const int divisions = std::max(4, static_cast<int>((time.end - time.begin).count() / 250));
    for (int i = 0; i <= divisions; ++i) {
        const auto x = area.left() + area.width() * i / divisions;
        const auto tick = time.begin + (time.end - time.begin) * i / divisions;
        painter.setPen(QColor("#e7edf5"));
        painter.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
        painter.setPen(kMuted);
        painter.drawText(QRectF(x - 43, area.bottom() + 4, 86, 20),
                         Qt::AlignHCenter | Qt::AlignVCenter, QString::number(tick.count()));
    }
    painter.drawText(QPointF(area.right() + 26, area.bottom() + 19), "ms");
}

void DrawHolds(QPainter& painter, const QRectF& area, TimeRange time,
               const std::vector<HoldTouch>& holds) {
    painter.save();
    painter.setClipRect(area.adjusted(-4, -4, 4, 4));
    for (std::size_t i = 0; i < holds.size(); ++i) {
        const auto& hold = holds[i];
        if (hold.end.offset < time.begin || hold.start.offset > time.end) continue;
        const auto start = PlotPoint(area, time, hold.start.offset, hold.start.lane, kLaneCount);
        auto step = std::lower_bound(hold.steps.begin(), hold.steps.end(), time.begin,
            [](const HoldStepTouch& point, Milliseconds offset) { return point.offset < offset; });
        const auto previous = step == hold.steps.begin()
            ? HoldStepTouch{hold.start.offset, hold.start.lane} : *(step - 1);
        QPainterPath path(PlotPoint(area, time, previous.offset, previous.lane, kLaneCount));
        for (; step != hold.steps.end(); ++step) {
            path.lineTo(PlotPoint(area, time, step->offset, step->lane, kLaneCount));
            if (step->offset >= time.end) break;
        }
        const auto end = PlotPoint(area, time, hold.end.offset, hold.end.lane, kLaneCount);
        if (step == hold.steps.end()) path.lineTo(end);
        const auto color = kHoldColors[i % kHoldColors.size()];
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(color, 2));
        painter.drawPath(path);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawEllipse(start, 3, 3);
        painter.drawEllipse(end, 3, 3);
    }
    painter.restore();
}

std::map<Milliseconds, float> MinimumGaps(const std::vector<HoldTouch>& holds) {
    std::map<Milliseconds, std::vector<float>> active_lanes;
    for (const auto& hold : holds) {
        const auto start = hold.start.offset;
        const auto end = hold.end.offset;
        auto step = hold.steps.begin();
        HoldStepTouch previous{start, hold.start.lane};
        const HoldStepTouch last{end, hold.end.lane};
        // All holds share a sampling grid, including those that start between samples.
        const auto interval = kGapInterval.count();
        const auto shift = (interval - start.count() % interval) % interval;
        for (auto time = start + Milliseconds{shift}; time <= end; time += kGapInterval) {
            while (step != hold.steps.end() && step->offset <= time) {
                previous = *step++;
            }
            const auto& next = step == hold.steps.end() ? last : *step;
            const auto duration = next.offset - previous.offset;
            const float ratio = duration.count() > 0
                ? static_cast<float>((time - previous.offset).count()) / duration.count() : 0.0f;
            active_lanes[time].push_back(previous.lane + ratio * (next.lane - previous.lane));
        }
    }
    std::map<Milliseconds, float> result;
    for (auto& [time, lanes] : active_lanes) {
        if (lanes.size() < 2) continue;
        std::sort(lanes.begin(), lanes.end());
        float minimum = std::numeric_limits<float>::max();
        for (std::size_t i = 1; i < lanes.size(); ++i) {
            minimum = std::min(minimum, lanes[i] - lanes[i - 1]);
        }
        result.emplace(time, minimum);
    }
    return result;
}

void DrawGaps(QPainter& painter, const QRectF& area, TimeRange time,
              const std::map<Milliseconds, float>& gaps, double maximum) {
    QPainterPath path;
    Milliseconds previous = time.begin - 2 * kGapInterval;
    float previous_gap = kPreferredHoldSpacing;
    painter.save();
    painter.setClipRect(area.adjusted(-1, -1, 1, 1));
    for (auto it = gaps.lower_bound(time.begin); it != gaps.end() && it->first <= time.end; ++it) {
        const auto [offset, gap] = *it;
        const auto point = PlotPoint(area, time, offset, gap, maximum);
        if (offset - previous == kGapInterval) {
            const auto left = PlotPoint(area, time, previous, 0, maximum).x();
            if (std::min(gap, previous_gap) < kPreferredHoldSpacing - 0.001f) {
                painter.fillRect(QRectF(left, area.top(), point.x() - left, area.height()),
                                 QColor(255, 218, 143, 80));
            }
            path.lineTo(point);
        } else {
            path.moveTo(point);
        }
        previous = offset;
        previous_gap = gap;
    }
    const auto target_y = PlotPoint(area, time, time.begin, kPreferredHoldSpacing, maximum).y();
    painter.setPen(QPen(QColor("#9e772b"), 1, Qt::DashLine));
    painter.drawLine(QPointF(area.left(), target_y), QPointF(area.right(), target_y));
    painter.setPen(QPen(QColor("#59429a"), 2));
    painter.drawPath(path);
    painter.restore();
}

QString RenderPage(const QString& title, const QString& png_path, TimeRange time,
                   const std::vector<HoldTouch>& authored, const std::vector<HoldTouch>& planned,
                   const std::map<Milliseconds, float>& gaps, double gap_axis_max) {
    float min_gap = std::numeric_limits<float>::max();
    for (auto it = gaps.lower_bound(time.begin); it != gaps.end() && it->first <= time.end; ++it) {
        min_gap = std::min(min_gap, it->second);
    }

    // One logical pixel per millisecond, independent of the page duration.
    const int plot_width = static_cast<int>((time.end - time.begin).count());
    const int image_width = plot_width + 192;
    QImage image(image_width * kImageScale, 820 * kImageScale, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
        return QStringLiteral("无法分配轨迹图所需的图像内存。");
    }
    image.fill(QColor("#f4f7fb"));
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(kImageScale, kImageScale);
    SetText(painter, 30, kText, true);
    painter.drawText(QRectF(36, 17, image_width - 72, 44), Qt::AlignVCenter, title);
    SetText(painter, 15, kMuted);
    painter.drawText(QPointF(37, 78), QStringLiteral("横轴为谱面时间，纵轴为轨道坐标。颜色区分各条长按或触控流。"));

    const QRectF authored_area(102, 146, plot_width, 144);
    const QRectF planned_area(102, 382, plot_width, 144);
    const QRectF gap_area(102, 618, plot_width, 133);
    DrawPanel(painter, QRectF(36, 100, image_width - 72, 222), QStringLiteral("谱面长按轨迹"),
              QStringLiteral("按谱面节点和缓动插值"));
    DrawAxes(painter, authored_area, time, kLaneCount, {0, 3, 6, 9, 12});
    DrawHolds(painter, authored_area, time, authored);
    DrawPanel(painter, QRectF(36, 336, image_width - 72, 222), QStringLiteral("程序生成的触控轨迹"),
              QStringLiteral("SUS 触控计划的横坐标"));
    DrawAxes(painter, planned_area, time, kLaneCount, {0, 3, 6, 9, 12});
    DrawHolds(painter, planned_area, time, planned);
    DrawPanel(painter, QRectF(36, 572, image_width - 72, 211), QStringLiteral("相邻触点最小间距"),
              min_gap == std::numeric_limits<float>::max() ? QStringLiteral("没有同时活动的长按")
                           : QStringLiteral("计划最小间距 %1 轨").arg(min_gap, 0, 'f', 2));
    DrawAxes(painter, gap_area, time, gap_axis_max, {0, 1, 2, 3, gap_axis_max});
    DrawGaps(painter, gap_area, time, gaps, gap_axis_max);
    SetText(painter, 14, kMuted);
    painter.drawText(QPointF(38, 805), QStringLiteral("间距每 5 ms 采样。虚线为 3 轨目标，浅黄色区间低于目标。"));
    painter.end();

    QSaveFile output(png_path);
    if (!output.open(QIODevice::WriteOnly)) {
        return output.errorString();
    }
    if (!image.save(&output, "PNG")) {
        return QStringLiteral("无法编码 PNG。");
    }
    return output.commit() ? QString{} : output.errorString();
}

} // namespace

QString ExportSusTrajectoryPlot(const QString& sus_path, const QString& png_path, int* page_count) {
    if (!QFileInfo(sus_path).isReadable()) {
        return QStringLiteral("无法读取选中的 SUS 文件。");
    }
    std::vector<HoldTouch> authored;
    ScoreTouch touch;
    try {
        MikuMikuWorld::SusParser parser;
        const auto score = ConvertSusToScore(parser.parse(sus_path.toStdString()));
        touch = ScoreToTouch(score, &authored);
    } catch (const std::exception& error) {
        return QStringLiteral("无法解析 SUS 谱面。%1").arg(QString::fromUtf8(error.what()));
    }
    if (touch.holds.empty()) {
        return QStringLiteral("该谱面没有可绘制的长按触控。");
    }

    TimeRange time{touch.holds.front().start.offset, touch.holds.front().end.offset};
    for (const auto* holds : {&authored, &touch.holds}) {
        for (const auto& hold : *holds) {
            time.begin = std::min(time.begin, hold.start.offset);
            time.end = std::max(time.end, hold.end.offset);
        }
    }
    const auto duration = time.end - time.begin;
    const auto count = std::max<Milliseconds::rep>(
        1, (duration.count() + kMaximumPlotSpan.count() - 1) / kMaximumPlotSpan.count());
    const QFileInfo destination(png_path);
    QStringList outputs{png_path};
    for (Milliseconds::rep i = 1; i < count; ++i) {
        const auto name = QStringLiteral("%1-%2.png")
            .arg(destination.completeBaseName()).arg(i + 1, 2, 10, QLatin1Char('0'));
        const auto path = destination.dir().filePath(name);
        if (QFileInfo::exists(path)) {
            return QStringLiteral("分页文件已存在，请选择其他文件名。\n%1").arg(path);
        }
        outputs.push_back(path);
    }

    const auto gaps = MinimumGaps(touch.holds);
    float max_gap = 0;
    for (const auto& [offset, gap] : gaps) {
        max_gap = std::max(max_gap, gap);
    }
    const double gap_axis_max = std::max(4.0, std::ceil(static_cast<double>(max_gap)));
    const auto title = QFileInfo(sus_path).fileName() + QStringLiteral("  |  SUS 长按轨迹");
    for (qsizetype i = 0; i < outputs.size(); ++i) {
        const auto start = time.begin + i * kMaximumPlotSpan;
        const auto span = std::clamp(time.end - start, kMinimumPlotSpan, kMaximumPlotSpan);
        const auto page_title = count == 1 ? title : QStringLiteral("%1  (%2/%3)").arg(title).arg(i + 1).arg(count);
        const auto error = RenderPage(page_title, outputs[i], {start, start + span},
                                      authored, touch.holds, gaps, gap_axis_max);
        if (!error.isEmpty()) {
            return QStringLiteral("保存 %1 失败。\n%2").arg(outputs[i], error);
        }
    }
    if (page_count) *page_count = static_cast<int>(count);
    return {};
}

} // namespace psh

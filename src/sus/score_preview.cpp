#include "sus/score_preview.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <optional>

#include <QFileInfo>
#include <QFontMetricsF>
#include <QCheckBox>
#include <QFileDialog>
#include <QGraphicsItem>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStringList>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <MikuMikuWorld/Constants.h>

#include "sus/score_touch.h"
#include "touch/touch_log.h"

namespace psh {
namespace {

namespace MMW = MikuMikuWorld;

constexpr int kLaneWidth = 36;
constexpr int kMargin = 24;
constexpr int kTimeRulerWidth = 112;
constexpr int kTrackWidth = MMW::NUM_LANES * kLaneWidth;
constexpr int kPixelsPerBeat = 224;
const QColor kOutline(17, 21, 32);


QColor ContactColor(std::size_t id) {
    // Adjacent IDs are separated by approximately the golden angle.
    const auto hue = static_cast<int>((185 + id * 137) % 360);
    return QColor::fromHsv(hue, hue >= 215 && hue <= 275 ? 104 : 157, 255);
}

double TrackY(double tick) {
    return -static_cast<double>(tick) * kPixelsPerBeat / MMW::TICKS_PER_BEAT;
}

class ScoreTimeline {
public:
    explicit ScoreTimeline(const std::vector<MMW::Tempo>& tempos) {
        double time_ms = 0;
        for (const auto& tempo : tempos) {
            if (!std::isfinite(tempo.bpm) || tempo.bpm <= 0) continue;
            if (!segments_.empty()) {
                const auto& previous = segments_.back();
                time_ms += (static_cast<double>(tempo.tick) - previous.tick) * previous.ms_per_tick;
            }
            segments_.push_back({tempo.tick, time_ms, 60000.0 / tempo.bpm / MMW::TICKS_PER_BEAT});
        }
        if (segments_.empty()) {
            segments_.push_back({0, 0, 500.0 / MMW::TICKS_PER_BEAT});
        }
    }

    double YAtTime(double time_ms) const {
        auto segment = std::upper_bound(segments_.begin(), segments_.end(), time_ms,
            [](double time, const Segment& entry) { return time < entry.time_ms; });
        if (segment != segments_.begin()) --segment;
        const double tick = segment->tick + (time_ms - segment->time_ms) / segment->ms_per_tick;
        return TrackY(tick);
    }

    double TimeAtY(double y) const {
        const double tick = -y * MMW::TICKS_PER_BEAT / kPixelsPerBeat;
        auto segment = std::upper_bound(segments_.begin(), segments_.end(), tick,
            [](double tick, const Segment& entry) { return tick < entry.tick; });
        if (segment != segments_.begin()) --segment;
        return segment->time_ms + (tick - segment->tick) * segment->ms_per_tick;
    }

    QPointF operator()(Milliseconds offset, float lane) const {
        return {lane * double(kLaneWidth), YAtTime(offset.count())};
    }

    double LabelInterval(double scene_spacing) const {
        const auto slowest = std::max_element(segments_.begin(), segments_.end(),
            [](const Segment& a, const Segment& b) { return a.ms_per_tick < b.ms_per_tick; });
        const double spacing_ms = scene_spacing * MMW::TICKS_PER_BEAT / kPixelsPerBeat *
            slowest->ms_per_tick;
        return 1000 * std::max(1.0, std::ceil(spacing_ms / 1000));
    }

private:
    struct Segment {
        int tick;
        double time_ms;
        double ms_per_tick;
    };
    std::vector<Segment> segments_;
};

QString JudgmentName(const JudgmentRequirement& req) {
    switch (req.action) {
        case JudgmentAction::Press: return QStringLiteral("按下");
        case JudgmentAction::Release: return QStringLiteral("抬起");
        case JudgmentAction::Sustain: return req.friction ? QStringLiteral("摩擦") : QStringLiteral("持续接触");
        case JudgmentAction::Slide: return req.friction ? QStringLiteral("滑动摩擦") : QStringLiteral("上滑");
    }
    return {};
}

QString JudgmentText(const JudgmentRequirement& req) {
    return QStringLiteral("%1 ms  %2  ·  音符 #%3")
        .arg(req.offset.count()).arg(JudgmentName(req)).arg(req.note_id);
}

QGraphicsItemGroup* AddLayer(QGraphicsItem* parent, int z) {
    auto* layer = new QGraphicsItemGroup(parent);
    layer->setHandlesChildEvents(false); // Keep each path and marker's own tooltip.
    layer->setZValue(z);
    return layer;
}

// Symbols are anchored in chart coordinates but keep their size at every zoom.
QGraphicsPathItem* AddSymbol(QGraphicsItem* layer, QPointF position, const QPainterPath& shape,
                             const QColor& color, const QString& tip) {
    auto* item = new QGraphicsPathItem(shape, layer);
    item->setFlag(QGraphicsItem::ItemIgnoresTransformations);
    item->setPos(position);
    item->setPen(QPen(kOutline, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    item->setBrush(color);
    item->setToolTip(tip);
    return item;
}

void AddEndpoint(QGraphicsItem* layer, QPointF position, bool down, const QColor& color, const QString& tip) {
    QPainterPath shape;
    shape.addEllipse(QPointF(), 4.6, 4.6);
    if (!down) shape.addEllipse(QPointF(), 2.0, 2.0);
    AddSymbol(layer, position, shape, color, tip);
}

void AddArrow(QGraphicsItem* layer, QPointF position, const QColor& color, const QString& tip, int angle) {
    QPainterPath arrow;
    arrow.addPolygon(QPolygonF{{0, -9}, {6, -2}, {2, -2}, {2, 7}, {-2, 7}, {-2, -2}, {-6, -2}});
    arrow.closeSubpath();
    // Offset sideways so even a very short flick leaves both endpoints visible.
    arrow = QTransform().rotate(angle).map(arrow);
    arrow.translate(11, 0);
    AddSymbol(layer, position, arrow, color, tip);
}

void AddContactId(QGraphicsItem* layer, QPointF position, std::size_t id, const QColor& color,
                  const QString& tip) {
    const auto text = QStringLiteral("#%1").arg(id);
    QFont font;
    font.setPixelSize(11);
    font.setBold(true);
    const double width = QFontMetricsF(font).horizontalAdvance(text) + 8;
    const double x = position.x() < width + 8 ? 8 : -width - 8;
    QPainterPath badge;
    badge.addRoundedRect(QRectF(x, 1, width, 16), 4, 4);
    auto* box = AddSymbol(layer, position, badge, kOutline, tip);
    box->setPen(QPen(color, 1));
    auto* label = new QGraphicsSimpleTextItem(text, box);
    label->setFont(font);
    label->setBrush(color);
    label->setPos(x + 4, 9 - label->boundingRect().height() / 2);
    label->setToolTip(tip);
}

void AddJudgment(QGraphicsItem* layer, const ScoreTimeline& timeline, const JudgmentRequirement& req,
                 std::size_t contact_id) {
    const auto target = timeline(req.offset, req.lane);
    QPainterPath shape;
    const auto color = ContactColor(contact_id);
    const auto tip = QStringLiteral("触点 #%1\n%2").arg(contact_id).arg(JudgmentText(req));
    if (req.action == JudgmentAction::Sustain || req.action == JudgmentAction::Slide) {
        shape.addPolygon(QPolygonF{{0,-7}, {7,0}, {0,7}, {-7,0}});
        shape.closeSubpath();
        if (req.action == JudgmentAction::Slide) {
            shape.addPolygon(QPolygonF{{-4,-7}, {0,-12}, {4,-7}});
            shape.closeSubpath();
        }
    } else {
        // Brackets frame the assigned key without hiding its actual Down/Up.
        shape.addRect(QRectF(-9, -4, 2.5, 8));
        shape.addRect(QRectF(6.5, -4, 2.5, 8));
    }
    AddSymbol(layer, target, shape, color, tip);
}

QPointF NoteEdge(const MMW::Note& note, bool right) {
    return {(note.lane + (right ? note.width : 0)) * double(kLaneWidth), TrackY(note.tick)};
}

void AddHoldSegment(QGraphicsScene& scene, const MMW::Note& start, const MMW::Note& end,
                    MMW::EaseType ease, const QColor& color) {
    const auto append_edge = [ease](QPainterPath& path, QPointF from, QPointF to, bool reverse) {
        if (ease == MMW::EaseType::Linear) {
            path.lineTo(to);
            return;
        }
        const bool control_at_start = (ease == MMW::EaseType::EaseIn) != reverse;
        path.quadTo(control_at_start ? from.x() : to.x(), (from.y() + to.y()) / 2, to.x(), to.y());
    };

    const auto start_left = NoteEdge(start, false);
    const auto end_left = NoteEdge(end, false);
    const auto start_right = NoteEdge(start, true);
    const auto end_right = NoteEdge(end, true);
    QPainterPath path(start_left);
    append_edge(path, start_left, end_left, false);
    path.lineTo(end_right);
    append_edge(path, end_right, start_right, true);
    path.closeSubpath();
    scene.addPath(path, Qt::NoPen, color);
}

void AddHold(QGraphicsScene& scene, const MMW::Score& score, const MMW::HoldNote& hold) {
    const auto* start = &score.notes.at(hold.start.ID);
    auto ease = hold.start.ease;
    const QColor color = hold.isGuide() ? QColor(139, 119, 221, 135) : QColor(60, 205, 154, 160);
    for (const auto& step : hold.steps) {
        if (step.type == MMW::HoldStepType::Skip) continue;
        const auto& end = score.notes.at(step.ID);
        AddHoldSegment(scene, *start, end, ease, color);
        start = &end;
        ease = step.ease;
    }
    AddHoldSegment(scene, *start, score.notes.at(hold.end), ease, color);
}

void AddNote(QGraphicsScene& scene, const MMW::Note& note, bool endpoint_without_key) {
    const double left = NoteEdge(note, false).x();
    const double right = NoteEdge(note, true).x();
    const double center = (left + right) / 2;
    const bool flick = !endpoint_without_key && note.isFlick();
    const bool friction = !endpoint_without_key && note.friction;
    QColor color = note.getType() == MMW::NoteType::Tap ? QColor(101, 203, 255)
                                                       : QColor(109, 239, 181);
    if (flick) color = QColor(255, 131, 181);
    if (note.critical) color = QColor(255, 218, 111);
    const bool is_node = endpoint_without_key || note.getType() == MMW::NoteType::HoldMid;
    const int height = is_node ? 2 : (friction ? 4 : 9);
    QPainterPath path;
    path.addRoundedRect(QRectF(left + 1, -height / 2.0, right - left - 2, height), 3, 3);

    if (flick) {
        double arrow_x = center;
        if (note.flick == MMW::FlickType::Left) arrow_x -= 9;
        if (note.flick == MMW::FlickType::Right) arrow_x += 9;
        path.addPolygon(QPolygonF{{center - 6, -7}, {arrow_x, -18}, {center + 6, -7}});
        path.closeSubpath();
    }
    auto* glyph = scene.addPath(path, Qt::NoPen, color);
    glyph->setPos(0, TrackY(note.tick));
    glyph->setFlag(QGraphicsItem::ItemIgnoresTransformations);
    if (friction) {
        auto* marker = new QGraphicsPolygonItem(
            QPolygonF{{center, -4}, {center + 6, 0}, {center, 4}, {center - 6, 0}}, glyph);
        marker->setPen(QPen(color));
        marker->setBrush(QColor(20, 24, 33));
    }
}

enum PlanLayer { Endpoints, Slides, Judgments, Ids, LayerCount };

class ScorePreview final : public QGraphicsView {
public:
    ScorePreview(const MMW::Score& score, QSpinBox& zoom, QWidget* parent)
        : QGraphicsView(parent), timeline_(score.tempoChanges), zoom_(zoom) {
        setRenderHint(QPainter::Antialiasing);
        setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
        setDragMode(QGraphicsView::ScrollHandDrag);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        setAlignment(Qt::AlignHCenter | Qt::AlignBottom);
        setMinimumWidth(kTrackWidth + kMargin + kTimeRulerWidth +
                        verticalScrollBar()->sizeHint().width() + 2 * frameWidth());

        int first_tick = 0;
        int last_tick = MMW::TICKS_PER_BEAT;
        for (const auto& [id, note] : score.notes) {
            first_tick = std::min(first_tick, note.tick);
            last_tick = std::max(last_tick, note.tick);
        }
        track_rect_ = QRectF(0, TrackY(last_tick), kTrackWidth, TrackY(first_tick) - TrackY(last_tick));
        auto* scene = new QGraphicsScene(this);
        scene->setSceneRect(track_rect_.adjusted(-kMargin, -kMargin, kTimeRulerWidth, kMargin));
        for (const auto& [id, hold] : score.holdNotes) {
            AddHold(*scene, score, hold);
        }
        for (const auto& [id, note] : score.notes) {
            const bool is_start = note.getType() == MMW::NoteType::Hold;
            const bool is_end = note.getType() == MMW::NoteType::HoldEnd;
            bool endpoint_without_key = false;
            if (is_start || is_end) {
                const auto hold = score.holdNotes.find(is_start ? id : note.parentID);
                if (hold != score.holdNotes.end()) {
                    const auto type = is_start ? hold->second.startType : hold->second.endType;
                    endpoint_without_key = type != MMW::HoldNoteType::Normal;
                }
            }
            AddNote(*scene, note, endpoint_without_key);
        }
        setScene(scene);
    }

    void SetZoomPercent(int percent) {
        const QScopedValueRollback guard(repositioning_, true);
        auto* bar = verticalScrollBar();
        const bool at_bottom = bar->value() == bar->maximum();
        const auto center = mapToScene(viewport()->rect().center());
        const double scale = percent / 100.0;
        setTransform(QTransform::fromScale(1, scale));
        UpdateSceneBounds();
        centerOn(center);
        if (at_bottom) bar->setValue(bar->maximum());
    }

    void SetPlanVisible(const ScoreTouch& plan, bool visible) {
        if (!touch_layer_ && !visible) return;
        const QScopedValueRollback guard(repositioning_, true);
        auto* bar = verticalScrollBar();
        const bool at_bottom = bar->value() == bar->maximum();
        const auto center = mapToScene(viewport()->rect().center());
        if (!touch_layer_) AddTouchPlan(plan);
        touch_layer_->setVisible(visible);
        UpdateSceneBounds();
        centerOn(center);
        if (at_bottom) bar->setValue(bar->maximum());
    }

    void SetLayerVisible(PlanLayer layer, bool visible) {
        if (layers_[layer]) layers_[layer]->setVisible(visible);
    }

protected:
    void wheelEvent(QWheelEvent* event) override {
        if (!event->modifiers().testFlag(Qt::ControlModifier)) {
            zoom_wheel_delta_ = 0;
            QGraphicsView::wheelEvent(event);
            return;
        }

        constexpr int delta_per_step = 120;
        zoom_wheel_delta_ += event->angleDelta().y();
        const int steps = zoom_wheel_delta_ / delta_per_step;
        zoom_wheel_delta_ %= delta_per_step;
        if (steps != 0) {
            zoom_.setValue(zoom_.value() + steps * zoom_.singleStep());
        }
        event->accept();
    }

private:
    void AddTouchPlan(const ScoreTouch& plan) {
        touch_layer_ = AddLayer(nullptr, 1);
        scene()->addItem(touch_layer_);
        for (int i = 0; i < LayerCount; ++i) layers_[i] = AddLayer(touch_layer_, i + 1);
        plan_rect_ = track_rect_;
        using Key = std::pair<int, JudgmentAction>;
        std::multimap<Key, std::size_t> assignments;
        std::map<std::size_t, std::vector<SlideSegment>> segments;
        for (const auto& a : plan.assignments) {
            assignments.emplace(Key{a.note_id, a.action}, a.contact_id);
            if (a.segment) segments[a.contact_id].push_back(*a.segment);
        }

        std::map<std::size_t, QStringList> details;
        std::vector<const JudgmentRequirement*> ordered;
        for (const auto& req : plan.requirements) ordered.push_back(&req);
        std::stable_sort(ordered.begin(), ordered.end(),
            [](const auto* a, const auto* b) { return a->offset < b->offset; });
        for (const auto* req : ordered) {
            const Key key{req->note_id, req->action};
            const auto [first, last] = assignments.equal_range(key);
            for (auto it = first; it != last; ++it) {
                details[it->second].append(JudgmentText(*req));
                AddJudgment(layers_[Judgments], timeline_, *req, it->second);
            }
        }

        for (const auto& contact : plan.contacts) {
            const auto& events = contact.events;
            if (events.size() < 2) continue;
            const auto& down = events.front();
            const auto& up = events.back();
            const auto start = timeline_(down.offset, down.lane);
            const auto finish = timeline_(up.offset, up.lane);
            plan_rect_.setTop(std::min(plan_rect_.top(), finish.y()));
            plan_rect_.setBottom(std::max(plan_rect_.bottom(), start.y()));
            const auto color = ContactColor(contact.id);
            const auto& lines = details[contact.id];
            auto tip = QStringLiteral("触点 #%1  ·  持续 %2 ms  ·  %3 个移动采样\n"
                                      "按下 %4 ms（%5 轨）  →  抬起 %6 ms（%7 轨）\n承担判定 %8 个")
                           .arg(contact.id).arg((up.offset - down.offset).count()).arg(events.size() - 2)
                           .arg(down.offset.count()).arg(down.lane, 0, 'f', 2)
                           .arg(up.offset.count()).arg(up.lane, 0, 'f', 2).arg(lines.size());
            if (!lines.isEmpty()) tip += '\n' + lines.mid(0, 12).join('\n');
            if (lines.size() > 12) tip += QStringLiteral("\n其余 %1 个可在判定分配层查看").arg(lines.size() - 12);

            QPainterPath path(start);
            for (std::size_t i = 1; i < events.size(); ++i) {
                path.lineTo(timeline_(events[i].offset, events[i].lane));
            }
            const auto drawSlide = [&](const PlannedTouchEvent& first, const PlannedTouchEvent& last) {
                const double mid = (first.offset.count() + last.offset.count()) * 0.5;
                const bool vertical = first.slide_height != last.slide_height;
                const bool up = last.slide_height > first.slide_height;
                const bool right = last.lane > first.lane;
                const int angle = vertical ? (up ? 0 : 180) : (right ? 90 : -90);
                const auto direction = vertical ? (up ? QStringLiteral("上滑") : QStringLiteral("下滑"))
                                                : (right ? QStringLiteral("右滑") : QStringLiteral("左滑"));
                AddArrow(layers_[Slides], {(first.lane + last.lane) * 0.5 * kLaneWidth, timeline_.YAtTime(mid)},
                         color, QStringLiteral("%1 %2–%3 ms\n%4").arg(direction).arg(first.offset.count())
                                    .arg(last.offset.count()).arg(tip), angle);
            };
            if (const auto it = segments.find(contact.id); it != segments.end()) {
                for (const auto [first, last] : it->second) {
                    if (first < last && last < events.size()) drawSlide(events[first], events[last]);
                }
            } else {
                for (std::size_t i = 1; i < events.size(); ++i) {
                    if (events[i].slide_height <= events[i-1].slide_height) continue;
                    const auto& first = events[i-1];
                    while (i + 1 < events.size() && events[i+1].slide_height > events[i].slide_height) ++i;
                    drawSlide(first, events[i]);
                }
            }
            for (auto pen : {QPen(kOutline, 4.5), QPen(color, 2.3)}) {
                auto* trajectory = new QGraphicsPathItem(path, touch_layer_);
                pen.setCosmetic(true);
                trajectory->setPen(pen);
                trajectory->setToolTip(tip);
            }
            AddEndpoint(layers_[Endpoints], start, true, color, tip);
            AddEndpoint(layers_[Endpoints], finish, false, color, tip);
            AddContactId(layers_[Ids], start, contact.id, color, tip);
        }
    }

public:
    void SetReplayLog(const TouchLog& log) {
        replay_events_.clear();
        for (const auto& event : log.events) replay_events_[event.slot].push_back(event);
        replay_hit_line_ = log.hit_line;
        replay_begin_ = log.events.empty() ? std::min(0, log.end_ms)
            : std::min(0, log.events.front().time_ms);
        replay_end_ = log.end_ms;
        replay_y_.reset();
    }

    std::optional<int> ReplayTimeAtViewportCenter() const {
        if (!replay_y_ || repositioning_) return std::nullopt;
        const double y = mapToScene(viewport()->rect().center()).y();
        const double time = timeline_.TimeAtY(y) - replay_alignment_;
        return static_cast<int>(std::round(std::clamp(
            time, static_cast<double>(replay_begin_), static_cast<double>(replay_end_))));
    }

    QString SetReplayTime(int time_ms, int alignment_ms, bool center_view = true) {
        const QScopedValueRollback guard(repositioning_, true);
        if (replay_alignment_ != alignment_ms || !replay_y_) {
            replay_alignment_ = alignment_ms;
            UpdateSceneBounds();
        }
        replay_y_ = timeline_.YAtTime(static_cast<double>(time_ms) + alignment_ms);
        replay_points_.clear();
        QStringList details;
        for (const auto& [slot, events] : replay_events_) {
            const auto next = std::upper_bound(events.begin(), events.end(), time_ms,
                [](int time, const TouchLogEvent& event) { return time < event.time_ms; });
            if (next == events.begin() || std::prev(next)->action == TouchAction::Up) continue;
            const auto& point = std::prev(next)->pos;
            replay_points_.push_back(point);
            details << QStringLiteral("#%1 (%2, %3)").arg(slot).arg(point.x).arg(point.y);
        }
        if (center_view) centerOn(track_rect_.center().x(), *replay_y_);
        viewport()->update();
        return details.isEmpty() ? QStringLiteral("当前无触点") : details.join(QStringLiteral("   "));
    }

protected:
    void drawBackground(QPainter* painter, const QRectF& exposed) override {
        painter->fillRect(exposed, QColor(20, 24, 33));
        const auto track = exposed.intersected(VisibleTrack());
        if (track.isEmpty()) return;

        painter->fillRect(track, QColor(30, 36, 48));
        QPen grid_pen(QColor(56, 66, 83));
        grid_pen.setCosmetic(true);
        painter->setPen(grid_pen);
        for (int lane = 0; lane <= MMW::NUM_LANES; ++lane) {
            const double x = lane * kLaneWidth;
            painter->drawLine(QLineF(x, track.top(), x, track.bottom()));
        }
        const double first_beat = std::ceil(track.top() / kPixelsPerBeat) * kPixelsPerBeat;
        for (double y = first_beat; y <= track.bottom(); y += kPixelsPerBeat) {
            painter->drawLine(QLineF(track.left(), y, track.right(), y));
        }
    }

    void drawForeground(QPainter* painter, const QRectF& exposed) override {
        if (replay_y_ && *replay_y_ >= exposed.top() && *replay_y_ <= exposed.bottom()) {
            const QColor color(255, 153, 68);
            QPen cursor_pen(color, 1, Qt::DashLine);
            cursor_pen.setCosmetic(true);
            painter->setPen(cursor_pen);
            painter->drawLine(QPointF(0, *replay_y_), QPointF(kTrackWidth, *replay_y_));
            painter->setPen(QPen(QColor(20, 24, 33), 1));
            painter->setBrush(color);
            const double scale = painter->worldTransform().m22();
            for (const auto& point : replay_points_) {
                const double x = (static_cast<double>(point.x) - replay_hit_line_.pos.x) /
                    replay_hit_line_.length * kTrackWidth;
                painter->drawEllipse(QPointF(x, *replay_y_), 5, 5 / scale);
            }
        }

        const auto track = VisibleTrack();
        const double top = std::max(exposed.top(), track.top());
        const double bottom = std::min(exposed.bottom(), track.bottom());
        if (top > bottom || exposed.right() < track_rect_.right()) return;

        const double first = timeline_.TimeAtY(bottom);
        const double last = timeline_.TimeAtY(top);
        const double scale = painter->worldTransform().m22();
        const double min_spacing = painter->fontMetrics().height() + 6;
        const double interval = timeline_.LabelInterval(min_spacing / scale);
        QPen pen(QColor(170, 182, 201));
        pen.setCosmetic(true);
        painter->setPen(pen);
        for (double elapsed = std::ceil(first / interval) * interval; elapsed <= last; elapsed += interval) {
            const double y = timeline_.YAtTime(elapsed);
            painter->save();
            painter->translate(track_rect_.right(), y);
            painter->scale(1, 1 / scale);
            painter->drawLine(QPointF(0, 0), QPointF(6, 0));
            painter->drawText(QRectF(10, -min_spacing / 2, kTimeRulerWidth - 10, min_spacing),
                              Qt::AlignLeft | Qt::AlignVCenter,
                              QStringLiteral("%1 ms").arg(elapsed, 0, 'f', 0));
            painter->restore();
        }
    }

private:
    QRectF VisibleTrack() const {
        return touch_layer_ && touch_layer_->isVisible() ? plan_rect_ : track_rect_;
    }

    void UpdateSceneBounds() {
        auto bounds = VisibleTrack();
        if (replay_hit_line_.length > 0) {
            bounds.setTop(std::min(bounds.top(), timeline_.YAtTime(
                static_cast<double>(replay_end_) + replay_alignment_)));
            bounds.setBottom(std::max(bounds.bottom(), timeline_.YAtTime(
                static_cast<double>(replay_begin_) + replay_alignment_)));
        }
        const double margin = kMargin / transform().m22();
        setSceneRect(bounds.adjusted(-kMargin, -margin, kTimeRulerWidth, margin));
    }

    QRectF track_rect_;
    QRectF plan_rect_;
    std::array<QGraphicsItemGroup*, LayerCount> layers_{};
    ScoreTimeline timeline_;
    QSpinBox& zoom_;
    int zoom_wheel_delta_ = 0;
    QGraphicsItemGroup* touch_layer_ = nullptr;
    std::map<int, std::vector<TouchLogEvent>> replay_events_;
    HorizontalSegment replay_hit_line_;
    std::optional<double> replay_y_;
    std::vector<cv::Point> replay_points_;
    int replay_begin_ = 0;
    int replay_end_ = 0;
    int replay_alignment_ = 0;
    bool repositioning_ = false;
};

} // namespace

QString ShowSusScorePreview(std::shared_ptr<const SusLoader::SusResult> chart, QWidget* parent) {
    if (!chart) {
        return QStringLiteral("当前没有已加载的 SUS 谱面。");
    }

    auto window = std::make_unique<QWidget>(parent, Qt::Window);
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->setWindowTitle(QStringLiteral("谱面预览 — %1 [%2]").arg(chart->title, chart->difficulty));
    window->resize(650, 720);

    auto* scale = new QSpinBox(window.get());
    scale->setRange(10, 400);
    scale->setSingleStep(10);
    scale->setValue(100);
    scale->setSuffix(QStringLiteral("%"));
    scale->setKeyboardTracking(false);
    scale->setToolTip(QStringLiteral("在谱面上按住 Ctrl 并滚动鼠标滚轮可调整缩放"));
    auto* preview = new ScorePreview(chart->score, *scale, window.get());
    auto* label = new QLabel(QStringLiteral("缩放比例"), window.get());
    label->setBuddy(scale);
    auto* show_plan = new QCheckBox(QStringLiteral("显示触控计划"), window.get());
    show_plan->setToolTip(QStringLiteral("同色线和标记属于同一个触点。悬停查看起止时间和判定分配。"));
    auto* controls = new QHBoxLayout;
    controls->addWidget(label);
    controls->addWidget(scale);
    controls->addWidget(show_plan);
    auto* load_log = new QPushButton(QStringLiteral("加载触控日志…"), window.get());
    controls->addWidget(load_log);
    controls->addStretch();

    auto* layout = new QVBoxLayout(window.get());
    layout->addLayout(controls);
    auto* plan_options = new QWidget(window.get());
    auto* options = new QHBoxLayout(plan_options);
    options->setContentsMargins(0, 0, 0, 0);
    std::array<QCheckBox*, LayerCount> toggles{};
    const auto option = [&](PlanLayer layer, const QString& title, bool enabled, const QString& hint) {
        auto* box = new QCheckBox(title, plan_options);
        toggles[layer] = box;
        box->setChecked(enabled);
        box->setToolTip(hint);
        options->addWidget(box);
        QObject::connect(box, &QCheckBox::toggled, preview,
                         [preview, layer](bool checked) { preview->SetLayerVisible(layer, checked); });
    };
    option(Endpoints, QStringLiteral("● 按下 / ○ 抬起"), true, QStringLiteral("实心圆表示按下，空心圆表示抬起。"));
    option(Slides, QStringLiteral("↕ 滑动"), true, QStringLiteral("箭头表示实际规划的滑动方向，谱面箭头保留原方向。"));
    option(Judgments, QStringLiteral("◆ 判定分配"), false,
           QStringLiteral("方括号表示按下或抬起判定，菱形表示持续接触，带箭头的菱形表示滑动。"));
    option(Ids, QStringLiteral("触点 ID"), false, QStringLiteral("显示计划内的触点编号，与设备槽位无关。"));

    options->addStretch();
    plan_options->hide();
    layout->addWidget(plan_options);
    auto* replay_controls = new QWidget(window.get());
    auto* replay_layout = new QVBoxLayout(replay_controls);
    replay_layout->setContentsMargins(0, 0, 0, 0);
    auto* replay_row = new QHBoxLayout;
    auto* slider = new QSlider(Qt::Horizontal, replay_controls);
    auto* time = new QSpinBox(replay_controls);
    time->setSuffix(QStringLiteral(" ms"));
    time->setKeyboardTracking(false);
    auto* alignment = new QSpinBox(replay_controls);
    alignment->setRange(-600000, 600000);
    alignment->setSuffix(QStringLiteral(" ms"));
    alignment->setSingleStep(10);
    alignment->setKeyboardTracking(false);
    auto* log_info = new QLabel(replay_controls);
    log_info->setWordWrap(true);
    auto* contacts = new QLabel(replay_controls);
    contacts->setWordWrap(true);
    replay_row->addWidget(slider, 1);
    replay_row->addWidget(time);
    replay_row->addWidget(new QLabel(QStringLiteral("对齐偏移"), replay_controls));
    replay_row->addWidget(alignment);
    replay_layout->addWidget(log_info);
    replay_layout->addLayout(replay_row);
    replay_layout->addWidget(contacts);
    replay_controls->hide();
    layout->addWidget(replay_controls);
    layout->addWidget(preview);

    const auto refresh_replay = [preview, time, alignment, contacts] {
        contacts->setText(preview->SetReplayTime(time->value(), alignment->value()));
    };
    QObject::connect(slider, &QSlider::valueChanged, time, &QSpinBox::setValue);
    QObject::connect(time, &QSpinBox::valueChanged, slider, &QSlider::setValue);
    QObject::connect(time, &QSpinBox::valueChanged, preview, refresh_replay);
    QObject::connect(alignment, &QSpinBox::valueChanged, preview, refresh_replay);
    QObject::connect(preview->verticalScrollBar(), &QScrollBar::valueChanged, preview,
        [preview, slider, time, alignment, contacts] {
        const auto replay_time = preview->ReplayTimeAtViewportCenter();
        if (!replay_time) return;
        const QSignalBlocker block_slider(slider);
        const QSignalBlocker block_time(time);
        slider->setValue(*replay_time);
        time->setValue(*replay_time);
        contacts->setText(preview->SetReplayTime(*replay_time, alignment->value(), false));
    });
    QObject::connect(load_log, &QPushButton::clicked, window.get(),
        [preview, chart, replay_controls, slider, time, alignment, log_info, refresh_replay] {
        const auto path = QFileDialog::getOpenFileName(preview, QStringLiteral("加载触控日志"),
            TouchLogDirectory(), QStringLiteral("触控日志 (*.touch.json);;JSON (*.json)"));
        if (path.isEmpty()) return;
        TouchLog log;
        auto error = LoadTouchLog(path, log);
        if (error.isEmpty() && !log.chart_id.isEmpty() && log.chart_id != TouchLogChartId(chart->score)) {
            error = QStringLiteral("此日志对应的谱面与当前谱面不匹配。");
        }
        if (!error.isEmpty()) {
            QMessageBox::warning(preview, QStringLiteral("加载触控日志失败"), error);
            return;
        }
        preview->SetReplayLog(log);
        const int first = log.events.empty() ? std::min(0, log.end_ms)
            : std::min(0, log.events.front().time_ms);
        const QSignalBlocker block_slider(slider);
        const QSignalBlocker block_time(time);
        const QSignalBlocker block_alignment(alignment);
        slider->setRange(first, log.end_ms);
        time->setRange(first, log.end_ms);
        alignment->setValue(0);
        slider->setValue(0);
        time->setValue(0);
        log_info->setText(log.chart_id.isEmpty()
            ? QStringLiteral("视觉模式日志 · 以识别循环启动为零点，可用对齐偏移校准")
            : QStringLiteral("触控日志 · %1").arg(log.song.isEmpty() ? QFileInfo(path).fileName() : log.song));
        replay_controls->show();
        refresh_replay();
    });
    QObject::connect(scale, &QSpinBox::valueChanged, preview, &ScorePreview::SetZoomPercent);
    QObject::connect(show_plan, &QCheckBox::toggled, preview,
        [preview, chart, plan_options, toggles](bool visible) {
            plan_options->setVisible(visible);
            preview->SetPlanVisible(chart->touch_plan, visible);
            if (visible) {
                for (int i = 0; i < LayerCount; ++i)
                    preview->SetLayerVisible(static_cast<PlanLayer>(i), toggles[i]->isChecked());
            }
        });

    window.release()->show();
    auto* scroll_bar = preview->verticalScrollBar();
    scroll_bar->setValue(scroll_bar->maximum());
    return {};
}

} // namespace psh

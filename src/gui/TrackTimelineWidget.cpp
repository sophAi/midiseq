#include "TrackTimelineWidget.hpp"

#include "BlockFilterUtil.hpp"
#include "EventListWidget.hpp"
#include "GlobalAutomationWidget.hpp"
#include "PianoRollWidget.hpp"
#include "ScrollableToolbar.hpp"
#include "SongOverviewWidget.hpp"
#include "TrackerEditorWidget.hpp"
#include "UiThemeManager.hpp"
#include "UndoCommands.hpp"
#include "midiseq/MidiProcessor.hpp"

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QPolygonF>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <limits>
#include <vector>

namespace midiseq::gui {

namespace {

constexpr const char* kBlockMimeType = "application/x-midiseq-block-id";
constexpr int kRulerHeight = 28;
constexpr int kTrackRowHeight = 28;
constexpr int kResizeHandlePx = 8;
constexpr Tick kBarTicks = 4 * kPPQ;

enum TrackColumn {
    ColCh = 0,
    ColStatus = 1,
    ColLaneOp = 2,
    ColName = 3,
    ColVol = 4,
    ColPan = 5,
    ColCount
};

QIcon makeSpeakerIcon(const QColor& color, int px_size = 16) {
    const int sz = std::clamp(px_size, 12, 32);
    QPixmap pm(sz, sz);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale(static_cast<double>(sz) / 16.0, static_cast<double>(sz) / 16.0);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    QPolygonF cone;
    cone << QPointF(2.0, 5.5) << QPointF(5.2, 5.5) << QPointF(9.0, 2.5)
         << QPointF(9.0, 13.5) << QPointF(5.2, 10.5) << QPointF(2.0, 10.5);
    p.drawPolygon(cone);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap));
    p.drawArc(QRectF(7.2, 4.8, 4.6, 6.4), -60 * 16, 120 * 16);
    p.drawArc(QRectF(8.0, 2.6, 6.2, 10.8), -58 * 16, 116 * 16);
    return QIcon(pm);
}

enum DrawerFilter {
    DrawerFilterAll = 0,
    DrawerFilterBlock,
    DrawerFilterAlg,
    DrawerFilterMelody,
};

constexpr std::array<uint32_t, 6> kMarkerPresetColors = {
    0xFFB74D,  // Amber
    0x4DD0E1,  // Cyan
    0x66BB6A,  // Green
    0xEF5350,  // Coral
    0xAB47BC,  // Violet
    0xECEFF1,  // White
};
constexpr std::array<const char*, 6> kMarkerPresetColorNames = {
    "Amber", "Cyan", "Green", "Coral", "Violet", "White"
};

class MarkerFilterProxyModel final : public QSortFilterProxyModel {
public:
    explicit MarkerFilterProxyModel(QObject* parent = nullptr)
        : QSortFilterProxyModel(parent) {
        setFilterCaseSensitivity(Qt::CaseInsensitive);
        setDynamicSortFilter(false);
    }

    void setSearchFilter(const QString& text) {
        filter_text_ = text.trimmed();
        invalidate();
        sort(0, Qt::AscendingOrder);
    }

protected:
    bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override {
        if (filter_text_.isEmpty()) {
            return true;
        }
        const QModelIndex idx = sourceModel()->index(source_row, 0, source_parent);
        const QString display = idx.data(Qt::DisplayRole).toString();
        const QString pure_name = idx.data(Qt::UserRole + 2).toString();
        return display.contains(filter_text_, Qt::CaseInsensitive) ||
               pure_name.contains(filter_text_, Qt::CaseInsensitive);
    }

    bool lessThan(const QModelIndex& source_left, const QModelIndex& source_right) const override {
        if (!filter_text_.isEmpty()) {
            auto rankFor = [this](const QModelIndex& idx) -> int {
                const QString pure_name = idx.data(Qt::UserRole + 2).toString();
                if (pure_name.startsWith(filter_text_, Qt::CaseInsensitive)) {
                    return 0;
                }
                const QString display = idx.data(Qt::DisplayRole).toString();
                if (display.startsWith(filter_text_, Qt::CaseInsensitive)) {
                    return 1;
                }
                return 2;
            };
            const int rl = rankFor(source_left);
            const int rr = rankFor(source_right);
            if (rl != rr) {
                return rl < rr;
            }
        }
        const Tick tl = source_left.data(Qt::UserRole + 1).toLongLong();
        const Tick tr = source_right.data(Qt::UserRole + 1).toLongLong();
        return tl < tr;
    }

private:
    QString filter_text_;
};

class MarkerSearchComboBox final : public QComboBox {
public:
    std::function<void()> on_show_popup;
    std::function<void()> on_hide_popup;
    std::function<bool(QKeyEvent*)> on_key_press;

    explicit MarkerSearchComboBox(QWidget* parent = nullptr) : QComboBox(parent) {}

    void showPopup() override {
        if (on_show_popup) {
            on_show_popup();
        }
    }

    void hidePopup() override {
        if (on_hide_popup) {
            on_hide_popup();
        }
    }

protected:
    void keyPressEvent(QKeyEvent* ev) override {
        if (on_key_press && on_key_press(ev)) {
            return;
        }
        QComboBox::keyPressEvent(ev);
    }
};

class MarkerPopupItemDelegate final : public QStyledItemDelegate {
public:
    explicit MarkerPopupItemDelegate(QObject* parent = nullptr) : QStyledItemDelegate(parent) {}

    void setActiveRow(int row) { active_row_ = row; }
    int activeRow() const noexcept { return active_row_; }

    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override {
        p->save();
        p->setRenderHint(QPainter::Antialiasing, false);
        const bool is_active = (idx.row() == active_row_);
        const bool is_hover = (opt.state & QStyle::State_MouseOver) != 0;

        if (is_active) {
            const QRect box = opt.rect.adjusted(1, 1, -1, -1);
            p->fillRect(box, QColor(37, 99, 166));
            p->setPen(QPen(QColor(255, 213, 79), 1.5));
            p->setBrush(Qt::NoBrush);
            p->drawRect(box.adjusted(0, 0, -1, -1));
        } else if (is_hover) {
            p->fillRect(opt.rect, QColor(38, 56, 77));
        } else {
            p->fillRect(opt.rect, QColor(30, 38, 48));
        }

        int tx = opt.rect.left() + 6;
        const QVariant deco = idx.data(Qt::DecorationRole);
        if (deco.canConvert<QIcon>()) {
            const QIcon icon = deco.value<QIcon>();
            const int sz = 10;
            icon.paint(p, tx, opt.rect.top() + (opt.rect.height() - sz) / 2, sz, sz);
            tx += sz + 6;
        }

        QFont f = opt.font;
        f.setBold(is_active);
        p->setFont(f);
        p->setPen(is_active ? QColor(255, 255, 255)
                            : (is_hover ? QColor(240, 244, 248) : QColor(220, 228, 238)));
        const int avail_w = std::max(8, opt.rect.right() - tx - 6);
        const QString elided = QFontMetrics(f).elidedText(
            idx.data(Qt::DisplayRole).toString(), Qt::ElideRight, avail_w);
        p->drawText(tx, opt.rect.top(), avail_w, opt.rect.height(),
                    Qt::AlignLeft | Qt::AlignVCenter, elided);
        p->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem& opt, const QModelIndex&) const override {
        return QSize(opt.rect.width(), std::max(24, opt.fontMetrics.height() + 8));
    }

private:
    int active_row_ = 0;
};

}  // namespace

// ===========================================================================
// Draggable Block Drawer List
// ===========================================================================
class BlockDragListWidget : public QListWidget {
public:
    std::function<void(int)> on_font_zoom_delta;

    explicit BlockDragListWidget(QWidget* parent = nullptr) : QListWidget(parent) {
        setDragEnabled(true);
        setSelectionMode(QAbstractItemView::SingleSelection);
        applyFontPixelSize(TrackTimelineWidget::kDefaultDrawerFontPx);
    }

    void applyFontPixelSize(int px) {
        QFont f(QStringLiteral("monospace"));
        f.setStyleHint(QFont::Monospace);
        f.setPixelSize(px);
        setFont(f);
        doItemsLayout();
    }

protected:
    void wheelEvent(QWheelEvent* ev) override {
        if ((ev->modifiers() & Qt::ControlModifier) && ev->angleDelta().y() != 0 && on_font_zoom_delta) {
            on_font_zoom_delta(ev->angleDelta().y() > 0 ? 1 : -1);
            ev->accept();
            return;
        }
        QListWidget::wheelEvent(ev);
    }

    void startDrag(Qt::DropActions) override {
        auto* item = currentItem();
        if (!item) return;
        const QString bid = item->data(Qt::UserRole).toString();
        if (bid.isEmpty()) return;

        auto* mime = new QMimeData();
        mime->setData(QString::fromLatin1(kBlockMimeType), bid.toUtf8());
        mime->setText(bid);

        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->exec(Qt::CopyAction);
    }
};

// ===========================================================================
// Custom QPainter 16-Track Clip Timeline Canvas
// ===========================================================================
class ClipTimelineCanvas : public QWidget {
public:
    explicit ClipTimelineCanvas(TrackTimelineWidget* owner, QWidget* parent = nullptr)
        : QWidget(parent), owner_(owner) {
        setAcceptDrops(true);
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
    }

    QSize sizeHint() const override {
        const Tick total_ticks = owner_->timelineTotalTicks();
        const int w = static_cast<int>(std::ceil(total_ticks * owner_->pixelsPerTick())) + 80;
        const int vw = (owner_->timeline_scroll_ && owner_->timeline_scroll_->viewport())
                           ? owner_->timeline_scroll_->viewport()->width()
                           : 600;
        const int rows = std::max<int>(kNumChannels, static_cast<int>(owner_->visual_rows_.size()));
        const int h = owner_->rulerHeightPx() + rows * owner_->trackRowHeight();
        return {std::max({600, vw, w}), h};
    }

protected:
    void paintEvent(QPaintEvent* ev) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);

        const QRect dirty = ev ? ev->rect() : rect();
        const int row_h = owner_->trackRowHeight();
        const double ppt = owner_->pixelsPerTick();
        const int w = width();
        const int h = height();
        const int ruler_y = (owner_->timeline_scroll_ && owner_->timeline_scroll_->verticalScrollBar())
                                ? owner_->timeline_scroll_->verticalScrollBar()->value()
                                : 0;
        const QColor accent = UiThemeManager::instance().focusAccentColor();
        const Tick max_tick = std::min<Tick>(xToTick(w) + kBarTicks, xToTick(dirty.right()) + kBarTicks);
        const Tick min_tick = std::max<Tick>(0, xToTick(dirty.left()) - kBarTicks);

        // Build block_id -> 1-based display ID lookup once per paint (O(B) instead of O(C*B)).
        std::unordered_map<std::string, int> disp_id_map;
        disp_id_map.reserve(owner_->song_.block_order.size() + 4);
        int next_disp = 1;
        for (const auto& bid : owner_->song_.block_order) {
            if (owner_->song_.findBlock(bid) != nullptr && disp_id_map.find(bid) == disp_id_map.end()) {
                disp_id_map.emplace(bid, next_disp++);
            }
        }
        auto lookupDispId = [&](const std::string& bid) -> int {
            auto it = disp_id_map.find(bid);
            return (it != disp_id_map.end()) ? it->second : 0;
        };

        // 1. Track & Sub-Lane row backgrounds (clipped to dirty rect)
        const int num_rows = static_cast<int>(owner_->visual_rows_.size());
        for (int vrow = 0; vrow < num_rows; ++vrow) {
            const int y = visualRowToY(vrow);
            if (y + row_h < dirty.top() || y > dirty.bottom()) continue;
            const auto& vr = owner_->visual_rows_[static_cast<size_t>(vrow)];
            QColor bg = vr.is_sub_lane
                            ? QColor(24, 30, 38)
                            : ((vr.channel % 2 == 0) ? QColor(34, 38, 46) : QColor(29, 33, 40));
            if (vr.channel == owner_->selected_track_ && vr.lane == owner_->selected_lane_) {
                bg = vr.is_sub_lane ? QColor(38, 52, 70) : QColor(46, 56, 74);
            }
            p.fillRect(0, y, w, row_h, bg);
            if (vr.is_sub_lane) {
                p.fillRect(0, y, 3, row_h, QColor(96, 165, 200));
            }
            p.setPen(QColor(48, 54, 64));
            p.drawLine(0, y + row_h - 1, w, y + row_h - 1);
        }

        // 2. Vertical snap / beat / bar grid lines (clipped to dirty rect)
        const Tick snap = owner_->snapGridTicks();
        if (owner_->isSnapEnabled() && snap > 0 && snap < kBarTicks) {
            const int step_px = static_cast<int>(std::llround(snap * ppt));
            if (step_px >= 6) {
                p.setPen(QColor(42, 47, 56));
                const Tick snap_start = (min_tick / snap) * snap;
                for (Tick t = snap_start; t <= max_tick; t += snap) {
                    if (t % kBarTicks == 0) continue;
                    const int x = tickToX(t);
                    p.drawLine(x, owner_->rulerHeightPx(), x, h);
                }
            }
        }
        p.setPen(QColor(68, 76, 90));
        const Tick bar_start = (min_tick / kBarTicks) * kBarTicks;
        for (Tick t = bar_start; t <= max_tick; t += kBarTicks) {
            const int x = tickToX(t);
            p.drawLine(x, owner_->rulerHeightPx(), x, h);
        }

        // 3a. Collapsed sub-lane clip indicator strips on Main row bottom edge
        for (const auto& clip : owner_->song_.clips) {
            if (clip.lane == 0 || owner_->isChannelExpanded(clip.track)) {
                continue;
            }
            const int main_vrow = owner_->visualRowFor(clip.track, 0);
            if (main_vrow < 0) continue;
            const MidiBlock* blk = owner_->song_.findBlock(clip.block_id);
            const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
            const Tick eff = (clip.length_ticks > 0) ? clip.length_ticks : nat;
            const int x = tickToX(clip.start_tick);
            const int cw = std::max(8, static_cast<int>(std::llround(eff * ppt)));
            const int y = visualRowToY(main_vrow) + row_h - 6;
            const bool muted = owner_->song_.isLaneMuted(clip.track, clip.lane);
            p.fillRect(x, y, cw, 5, muted ? QColor(120, 120, 128, 120) : QColor(255, 193, 7, 175));
        }

        // 3b. Draw visible Clips (Main + expanded Sub-Lanes)
        Tick r_lo_t = 0;
        Tick r_hi_t = 0;
        int r_lo_vr = 0;
        int r_hi_vr = 0;
        const bool has_range = owner_->timelineRangeBounds(r_lo_t, r_hi_t, r_lo_vr, r_hi_vr);
        const QString hl_bid = owner_->highlighted_block_id_;
        for (const auto& clip : owner_->song_.clips) {
            const int vrow = owner_->visualRowFor(clip.track, clip.lane);
            if (vrow < 0) {
                continue;
            }
            const MidiBlock* blk = owner_->song_.findBlock(clip.block_id);
            const Tick natural_len = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
            const Tick eff_len = (clip.length_ticks > 0) ? clip.length_ticks : natural_len;
            const int x = tickToX(clip.start_tick);
            const int cw = std::max(8, static_cast<int>(std::llround(eff_len * ppt)));
            const int y = visualRowToY(vrow) + 2;
            const int ch = row_h - 4;
            const QRect rect(x, y, cw, ch);

            const bool is_sel = (clip.id == owner_->selected_clip_id_);
            const QString qbid = QString::fromStdString(clip.block_id);
            const bool is_hl = (!hl_bid.isEmpty() && qbid == hl_bid);
            const bool is_drum = (clip.track == 9) || (blk && blk->default_channel == 9);
            const bool is_mel = blk && blk->is_melody;
            const bool is_alg = blk && !blk->processors().empty();
            const bool lane_muted = owner_->song_.isLaneMuted(clip.track, clip.lane);
            const bool is_moving = (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::ClipMove &&
                                    owner_->isClipInLockedMove(clip.id));
            const Tick clip_end = clip.start_tick + std::max<Tick>(1, eff_len);
            const bool in_marquee = !is_moving &&
                                    owner_->tl_kbd_mode_ != TrackTimelineWidget::TimelineKbdMode::ClipMove &&
                                    has_range && vrow >= r_lo_vr && vrow <= r_hi_vr &&
                                    clip.start_tick < r_hi_t && clip_end > r_lo_t;

            QColor fill(36, 102, 100);
            QColor edge(77, 208, 225);
            if (!blk) {
                fill = QColor(120, 44, 44);
                edge = QColor(239, 83, 80);
            } else if (is_mel) {
                fill = QColor(78, 62, 128);
                edge = QColor(179, 157, 219);
            } else if (is_drum) {
                fill = QColor(138, 72, 54);
                edge = QColor(224, 142, 121);
            } else if (is_alg) {
                fill = QColor(45, 86, 128);
                edge = QColor(100, 181, 246);
            }
            if (is_moving) {
                fill = QColor(255, 248, 225);
                edge = QColor(255, 193, 7);
            } else if (lane_muted) {
                fill = fill.darker(155);
                edge = QColor(140, 146, 156);
            } else if (is_sel || in_marquee) {
                fill = fill.lighter(125);
            }

            p.fillRect(rect, fill);

            // Loop-tile vertical seam lines
            if (blk && natural_len > 0 && eff_len > natural_len) {
                QPen seam(is_moving ? QColor(30, 30, 30, 80) : QColor(255, 255, 255, 95), 1, Qt::DashLine);
                p.setPen(seam);
                for (Tick tile = natural_len; tile < eff_len; tile += natural_len) {
                    const int sx = tickToX(clip.start_tick + tile);
                    p.drawLine(sx, y + 1, sx, y + ch - 1);
                }
            }

            // Border: moving > marquee > selection > shared-block highlight > normal
            if (is_moving) {
                p.setPen(QPen(QColor(255, 193, 7), 2));
            } else if (in_marquee) {
                p.setPen(QPen(accent, 2));
            } else if (is_sel) {
                p.setPen(QPen(QColor(255, 255, 255), 2));
            } else if (is_hl) {
                p.setPen(QPen(QColor(255, 213, 79), 2));
            } else {
                p.setPen(QPen(edge, 1));
            }
            p.drawRect(rect.adjusted(0, 0, -1, -1));

            // Simplified single-line clip label: "<ID>: <Block_name>"
            const int disp_id = lookupDispId(clip.block_id);
            const QString bname = (blk && !blk->name.empty()) ? QString::fromStdString(blk->name) : qbid;
            QString label = (disp_id > 0)
                                ? QStringLiteral("%1: %2").arg(disp_id).arg(bname)
                                : bname;
            if (lane_muted) {
                label += QStringLiteral(" [M]");
            }
            QFont lf = p.font();
            lf.setPixelSize(std::clamp(owner_->trackTableFontSizePx(), 10, 20));
            lf.setBold(is_sel || is_hl || is_moving || in_marquee);
            p.setFont(lf);
            p.setPen(is_moving ? QColor(22, 26, 34)
                               : (lane_muted ? QColor(180, 186, 196) : QColor(245, 248, 252)));
            p.drawText(rect.adjusted(5, 0, -4, 0), Qt::AlignLeft | Qt::AlignVCenter, label);
        }

        // 3b. Full-height Marker & Vertical Divider guide lines (controlled independently per Marker)
        if (!owner_->song_.markers.empty()) {
            for (const auto& m : owner_->song_.markers) {
                if (!m.show_vertical_line) continue;
                const int mx = tickToX(m.tick);
                QColor mc = (m.color_rgb != 0)
                                ? QColor((m.color_rgb >> 16) & 0xFF,
                                         (m.color_rgb >> 8) & 0xFF,
                                         m.color_rgb & 0xFF)
                                : (m.name.empty() ? QColor(77, 208, 225) : QColor(255, 183, 77));
                mc.setAlpha(m.name.empty() ? 195 : 210);
                p.setPen(QPen(mc, m.name.empty() ? 1.5 : 1.5,
                              m.name.empty() ? Qt::DashLine : Qt::SolidLine));
                p.drawLine(mx, owner_->rulerHeightPx(), mx, h);
            }
        }

        // 3c. Range marquee + Keyboard cursor box (Navigate / NumericInput / ClipMove)
        if (has_range && !owner_->visual_rows_.empty()) {
            const int max_vr = static_cast<int>(owner_->visual_rows_.size()) - 1;
            const int ry1 = visualRowToY(std::clamp(r_lo_vr, 0, max_vr));
            const int ry2 = visualRowToY(std::clamp(r_hi_vr, 0, max_vr)) + row_h;
            const int rx1 = tickToX(r_lo_t);
            const int rx2 = tickToX(r_hi_t);
            const QRect mrect(rx1, ry1, std::max(16, rx2 - rx1), std::max(row_h, ry2 - ry1));
            if (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::ClipMove) {
                p.fillRect(mrect, QColor(255, 213, 79, 28));
                p.setPen(QPen(QColor(255, 213, 79, 230), 2, Qt::DashLine));
            } else {
                QColor m_fill = accent;
                m_fill.setAlpha(40);
                p.fillRect(mrect, m_fill);
                p.setPen(QPen(accent, 2, Qt::DashLine));
            }
            p.drawRect(mrect.adjusted(0, 0, -1, -1));
        }
        if (!owner_->visual_rows_.empty() && !owner_->tl_cursor_on_ruler_) {
            const int cvrow = std::clamp(owner_->tl_cursor_vrow_, 0,
                                         static_cast<int>(owner_->visual_rows_.size()) - 1);
            const Tick cstep = owner_->timelineKbdStepTicks();
            const int cx = tickToX(owner_->tl_cursor_tick_);
            const int cw = std::max(28, static_cast<int>(std::llround(static_cast<double>(cstep) * ppt)));
            const int cy = visualRowToY(cvrow) + 1;
            const QRect crect(cx, cy, cw, row_h - 2);
            if (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::NumericInput) {
                p.fillRect(crect, QColor(27, 32, 40, 235));
                p.setPen(QPen(QColor(255, 213, 79), 2));
                p.drawRect(crect.adjusted(0, 0, -1, -1));
                QFont nf = p.font();
                nf.setPixelSize(std::clamp(owner_->trackTableFontSizePx(), 10, 20));
                nf.setBold(true);
                p.setFont(nf);
                p.setPen(QColor(255, 224, 130));
                p.drawText(crect, Qt::AlignCenter, owner_->tl_num_buf_ + QStringLiteral("_"));
            } else if (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::ClipMove) {
                QColor c_edge = accent;
                c_edge.setAlpha(220);
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(c_edge, 1, Qt::DashLine));
                p.drawRect(crect.adjusted(0, 0, -1, -1));
            } else {
                const bool focused = hasFocus();
                QColor c_fill = accent;
                c_fill.setAlpha(focused ? 42 : 16);
                QColor c_edge = accent;
                c_edge.setAlpha(focused ? 255 : 120);
                p.fillRect(crect, c_fill);
                p.setPen(QPen(c_edge, 2));
                p.drawRect(crect.adjusted(0, 0, -1, -1));
            }
        }

        // 4. Drag-drop ghost preview
        if (drop_preview_active_) {
            const int dvrow = owner_->visualRowFor(drop_preview_track_, drop_preview_lane_);
            if (dvrow >= 0) {
                const Tick len = owner_->defaultClipLengthForBlock(drop_preview_block_id_);
                const int x = tickToX(drop_preview_tick_);
                const int gw = std::max(10, static_cast<int>(std::llround(len * ppt)));
                const int y = visualRowToY(dvrow) + 2;
                p.fillRect(x, y, gw, row_h - 4, QColor(100, 181, 246, 90));
                p.setPen(QPen(QColor(255, 224, 130), 2, Qt::DashLine));
                p.drawRect(x, y, gw - 1, row_h - 5);
            }
        }

        // 5. Sticky top bar ruler (Layout M1: dynamic height >= 28px, pinned to vertical scroll offset)
        const int rh = owner_->rulerHeightPx();
        p.fillRect(0, ruler_y, w, rh, QColor(24, 28, 34));
        if (owner_->song_.loop_range_enabled &&
            owner_->song_.loop_end_tick > owner_->song_.loop_start_tick) {
            const int lx1 = tickToX(owner_->song_.loop_start_tick);
            const int lx2 = tickToX(owner_->song_.loop_end_tick);
            p.fillRect(lx1, ruler_y, std::max(2, lx2 - lx1), 6, QColor(46, 204, 113));
            p.fillRect(lx1, ruler_y + 6, std::max(2, lx2 - lx1), rh - 6, QColor(46, 204, 113, 36));
        }
        if (has_range) {
            const int rx1 = tickToX(r_lo_t);
            const int rx2 = tickToX(r_hi_t);
            QColor rcol = accent;
            rcol.setAlpha(72);
            p.fillRect(rx1, ruler_y, std::max(4, rx2 - rx1), rh - 1, rcol);
        }

        QFont rf = p.font();
        rf.setPointSize(8);
        rf.setBold(false);
        p.setFont(rf);
        const Tick pos_grid = std::max<Tick>(1, owner_->snapGridTicks());
        if (pos_grid < kBarTicks && static_cast<int>(std::llround(pos_grid * ppt)) >= 6) {
            p.setPen(QColor(86, 96, 112));
            for (Tick t = 0; t <= max_tick; t += pos_grid) {
                if (t % kBarTicks == 0) continue;
                const int x = tickToX(t);
                p.drawLine(x, ruler_y + rh - 7, x, ruler_y + rh);
            }
        }
        for (Tick t = 0; t <= max_tick; t += kBarTicks) {
            const int x = tickToX(t);
            const int bar_num = static_cast<int>(t / kBarTicks) + 1;
            p.setPen(QColor(150, 162, 178));
            p.drawLine(x, ruler_y + 6, x, ruler_y + rh);
            p.setPen(QColor(224, 230, 238));
            p.drawText(x + 4, ruler_y + rh - 4, QString::number(bar_num));
        }

        // 5b. Markers & Vertical Line diamonds inside top half of ruler (Scheme MF1 + Extend B2)
        if (!owner_->song_.markers.empty()) {
            QFont mf = p.font();
            mf.setPixelSize(owner_->markerFontSizePx());
            mf.setBold(true);
            p.setFont(mf);
            const QFontMetrics mfm(mf);
            const int pill_h = std::clamp(mfm.height() + 3, 13, std::max(13, rh - 13));
            const bool extend_pills = owner_->showMarkerExtend();
            for (size_t mi = 0; mi < owner_->song_.markers.size(); ++mi) {
                const auto& m = owner_->song_.markers[mi];
                const int mx = tickToX(m.tick);
                QColor mc = (m.color_rgb != 0)
                                ? QColor((m.color_rgb >> 16) & 0xFF,
                                         (m.color_rgb >> 8) & 0xFF,
                                         m.color_rgb & 0xFF)
                                : (m.name.empty() ? QColor(77, 208, 225) : QColor(255, 183, 77));
                if (m.name.empty()) {
                    p.setPen(Qt::NoPen);
                    p.setBrush(mc);
                    QPolygon dmd;
                    dmd << QPoint(mx, ruler_y) << QPoint(mx + 4, ruler_y + 4)
                        << QPoint(mx, ruler_y + 8) << QPoint(mx - 4, ruler_y + 4);
                    p.drawPolygon(dmd);
                } else {
                    const QString txt = QString::fromStdString(m.name);
                    int next_mx = w - 1;
                    bool has_next_named = false;
                    for (size_t mj = mi + 1; mj < owner_->song_.markers.size(); ++mj) {
                        if (!owner_->song_.markers[mj].name.empty()) {
                            next_mx = tickToX(owner_->song_.markers[mj].tick);
                            has_next_named = true;
                            break;
                        }
                    }
                    int pill_w = 14;
                    if (extend_pills) {
                        pill_w = std::max(14, next_mx - mx - (has_next_named ? 1 : 0));
                    } else {
                        int max_pill_w = mfm.horizontalAdvance(txt) + 10;
                        if (has_next_named) {
                            max_pill_w = std::min(max_pill_w, std::max(16, next_mx - mx - 2));
                        }
                        pill_w = std::max(14, max_pill_w);
                    }
                    const QRect pill(mx, ruler_y + 1, pill_w, pill_h);
                    const int fill_a = UiThemeManager::instance().markerFillAlpha();
                    QColor pill_bg = mc;
                    pill_bg.setAlpha(fill_a);
                    p.fillRect(pill, pill_bg);
                    QColor top_edge = mc;
                    top_edge.setAlpha(std::clamp(std::max(fill_a, 215), 0, 255));
                    p.fillRect(pill.x(), pill.y(), pill.width(), 2, top_edge);
                    const double a = static_cast<double>(fill_a) / 255.0;
                    const int br = static_cast<int>(std::llround(24.0 * (1.0 - a) + mc.red() * a));
                    const int bg = static_cast<int>(std::llround(28.0 * (1.0 - a) + mc.green() * a));
                    const int bb = static_cast<int>(std::llround(34.0 * (1.0 - a) + mc.blue() * a));
                    const int blended_lum = (br * 299 + bg * 587 + bb * 114) / 1000;
                    p.setPen(blended_lum > 145 ? QColor(20, 24, 30) : QColor(248, 250, 252));
                    const QString elided = mfm.elidedText(txt, Qt::ElideRight, std::max(6, pill_w - 6));
                    p.drawText(pill.adjusted(3, 0, -2, 0), Qt::AlignLeft | Qt::AlignVCenter, elided);
                }
            }
        }

        // 5c. Scheme K1: Keyboard control box on Bar ruler
        if (owner_->tl_cursor_on_ruler_) {
            const Tick cstep = owner_->timelineKbdStepTicks();
            const int rcx = tickToX(owner_->tl_cursor_tick_);
            const int rcw = std::max(28, static_cast<int>(std::llround(static_cast<double>(cstep) * ppt)));
            const QRect rcrect(rcx, ruler_y + 1, rcw, rh - 2);
            const bool focused = hasFocus();
            QColor r_fill(255, 213, 79, focused ? 54 : 24);
            QColor r_edge(255, 213, 79, focused ? 255 : 150);
            p.fillRect(rcrect, r_fill);
            p.setPen(QPen(r_edge, 2));
            p.drawRect(rcrect.adjusted(0, 0, -1, -1));
        }

        p.setPen(QColor(82, 92, 108));
        p.drawLine(0, ruler_y + rh - 1, w, ruler_y + rh - 1);

        // 6. Always-visible red Position line + sticky ruler marker triangle
        if (owner_->playhead_tick_ >= 0) {
            const int px = tickToX(owner_->playhead_tick_);
            p.setPen(QPen(QColor(255, 82, 82), 2));
            p.drawLine(px, ruler_y, px, h);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(255, 82, 82));
            QPolygon marker;
            marker << QPoint(px - 5, ruler_y) << QPoint(px + 5, ruler_y) << QPoint(px, ruler_y + 8);
            p.drawPolygon(marker);
        }
    }

    void dragEnterEvent(QDragEnterEvent* ev) override {
        if (ev->mimeData()->hasFormat(QString::fromLatin1(kBlockMimeType))) {
            ev->acceptProposedAction();
        }
    }

    void dragMoveEvent(QDragMoveEvent* ev) override {
        if (!ev->mimeData()->hasFormat(QString::fromLatin1(kBlockMimeType))) {
            return;
        }
        const QString bid = QString::fromUtf8(ev->mimeData()->data(QString::fromLatin1(kBlockMimeType)));
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        const int vrow = std::clamp(yToVisualRow(my), 0, std::max(0, static_cast<int>(owner_->visual_rows_.size()) - 1));
        const auto vr = owner_->visual_rows_[static_cast<size_t>(vrow)];
        drop_preview_active_ = true;
        drop_preview_block_id_ = bid;
        drop_preview_track_ = vr.channel;
        drop_preview_lane_ = vr.lane;
        drop_preview_tick_ = owner_->snapTick(xToTick(mx));
        update();
        ev->acceptProposedAction();
    }

    void dragLeaveEvent(QDragLeaveEvent*) override {
        drop_preview_active_ = false;
        update();
    }

    void dropEvent(QDropEvent* ev) override {
        drop_preview_active_ = false;
        if (!ev->mimeData()->hasFormat(QString::fromLatin1(kBlockMimeType))) {
            update();
            return;
        }
        const QString bid = QString::fromUtf8(ev->mimeData()->data(QString::fromLatin1(kBlockMimeType)));
        const int vrow = std::clamp(yToVisualRow(static_cast<int>(ev->position().y())),
                                    0, std::max(0, static_cast<int>(owner_->visual_rows_.size()) - 1));
        const auto vr = owner_->visual_rows_[static_cast<size_t>(vrow)];
        const Tick start = owner_->snapTick(xToTick(static_cast<int>(ev->position().x())));
        owner_->addClipProgrammatic(vr.channel, bid, start, 0, vr.lane);
        ev->acceptProposedAction();
        update();
    }

    void mousePressEvent(QMouseEvent* ev) override {
        setFocus();
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());

        // Ruler interaction: Left=Scrub Pos, Shift+Left=Full-Track Time Range Select, Right=Marker Menu
        const int ruler_y = (owner_->timeline_scroll_ && owner_->timeline_scroll_->verticalScrollBar())
                                ? owner_->timeline_scroll_->verticalScrollBar()->value()
                                : 0;
        if (my < ruler_y + owner_->rulerHeightPx()) {
            const Tick bar_tick = owner_->snapTick(xToTick(mx));
            if (ev->button() == Qt::RightButton) {
                owner_->tl_cursor_on_ruler_ = true;
                owner_->tl_cursor_tick_ = bar_tick;
                owner_->syncMarkerComboToCursor();
                update();
                owner_->showRulerContextMenu(bar_tick, ev->globalPosition().toPoint());
                return;
            }
            if (ev->button() == Qt::LeftButton) {
                if ((ev->modifiers() & Qt::ShiftModifier) != 0) {
                    const int max_vr = std::max(0, static_cast<int>(owner_->visual_rows_.size()) - 1);
                    owner_->tl_cursor_on_ruler_ = true;
                    owner_->tl_has_range_sel_ = true;
                    owner_->tl_sel_anchor_tick_ = bar_tick;
                    owner_->tl_sel_anchor_vrow_ = 0;
                    owner_->tl_cursor_tick_ = bar_tick;
                    owner_->tl_cursor_vrow_ = max_vr;
                    owner_->syncMarkerComboToCursor();
                    drag_mode_ = DragMode::SelectRulerRange;
                    update();
                    return;
                }
                owner_->tl_cursor_on_ruler_ = false;
                drag_mode_ = DragMode::ScrubRuler;
                const Tick seek_tick = owner_->snapPositionTick(xToTick(mx));
                emit owner_->seekRequested(seek_tick);
            }
            return;
        }
        owner_->tl_cursor_on_ruler_ = false;

        const int vrow = std::clamp(yToVisualRow(my), 0, std::max(0, static_cast<int>(owner_->visual_rows_.size()) - 1));
        const auto vr = owner_->visual_rows_[static_cast<size_t>(vrow)];
        bool on_right_edge = false;
        const uint64_t hit_id = hitTestClip(mx, my, on_right_edge);

        if (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::ClipMove) {
            owner_->commitTimelineClipMove();
        } else if (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::NumericInput) {
            owner_->tl_kbd_mode_ = TrackTimelineWidget::TimelineKbdMode::Navigate;
            owner_->tl_num_buf_.clear();
        }
        const Tick prev_cursor_tick = owner_->tl_cursor_tick_;
        const int prev_cursor_vrow = owner_->tl_cursor_vrow_;
        const Tick snapped_click_tick = owner_->snapTick(xToTick(mx));
        owner_->tl_cursor_vrow_ = vrow;
        owner_->tl_cursor_tick_ = snapped_click_tick;

        if (ev->button() == Qt::RightButton) {
            owner_->clearTimelineRangeSelection();
            owner_->selectTrack(vr.channel, vr.lane);
            if (hit_id != 0) {
                owner_->selectClip(hit_id);
                owner_->showClipContextMenu(hit_id, ev->globalPosition().toPoint());
            }
            return;
        }

        if (ev->button() != Qt::LeftButton) {
            return;
        }

        // Paint mode click on empty space places currently selected drawer block
        if (hit_id == 0 && owner_->isPaintModeActive()) {
            owner_->clearTimelineRangeSelection();
            const QString bid = owner_->currentDrawerBlockId();
            if (!bid.isEmpty()) {
                owner_->addClipProgrammatic(vr.channel, bid, snapped_click_tick, 0, vr.lane);
                return;
            }
        }

        if (hit_id == 0) {
            if ((ev->modifiers() & Qt::ShiftModifier) != 0) {
                if (!owner_->tl_has_range_sel_) {
                    owner_->tl_sel_anchor_tick_ = prev_cursor_tick;
                    owner_->tl_sel_anchor_vrow_ = prev_cursor_vrow;
                    owner_->tl_has_range_sel_ = true;
                }
                drag_mode_ = DragMode::MarqueeSelect;
                owner_->syncActiveClipToCell(vr.channel, vr.lane, snapped_click_tick);
                update();
                return;
            }
            owner_->clearTimelineRangeSelection();
            owner_->syncActiveClipToCell(vr.channel, vr.lane, snapped_click_tick);
            emit owner_->clipSelected(0, vr.channel, QString());
            drag_anchor_mx_ = mx;
            drag_anchor_my_ = my;
            drag_anchor_tick_ = snapped_click_tick;
            drag_anchor_vrow_ = vrow;
            drag_mode_ = DragMode::EmptyPending;
            update();
            return;
        }

        owner_->clearTimelineRangeSelection();
        owner_->selectClip(hit_id);
        auto* clip = owner_->song_.findClip(hit_id);
        if (!clip) return;

        before_clips_ = owner_->song_.clips;
        drag_clip_id_ = hit_id;
        drag_start_tick_ = clip->start_tick;
        drag_start_track_ = clip->track;
        drag_start_lane_ = clip->lane;
        const MidiBlock* blk = owner_->song_.findBlock(clip->block_id);
        const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
        drag_start_len_ = (clip->length_ticks > 0) ? clip->length_ticks : nat;
        drag_anchor_tick_ = xToTick(mx);
        drag_copied_ = false;
        drag_moved_ = false;

        if (on_right_edge) {
            drag_mode_ = DragMode::Resize;
        } else if ((ev->modifiers() & Qt::ControlModifier) != 0) {
            // Ctrl+Drag duplicates as a linked clip sharing the same block_id
            const uint64_t copy_id = owner_->song_.addClip(
                clip->track, clip->block_id, clip->start_tick, drag_start_len_, clip->lane);
            drag_clip_id_ = copy_id;
            owner_->selected_clip_id_ = copy_id;
            drag_mode_ = DragMode::Move;
            drag_copied_ = true;
            drag_moved_ = true;
        } else {
            drag_mode_ = DragMode::Move;
        }
    }

    void mouseMoveEvent(QMouseEvent* ev) override {
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());

        if (drag_mode_ == DragMode::ScrubRuler) {
            emit owner_->seekRequested(owner_->snapPositionTick(xToTick(mx)));
            return;
        }
        if (drag_mode_ == DragMode::SelectRulerRange) {
            const int max_vr = std::max(0, static_cast<int>(owner_->visual_rows_.size()) - 1);
            owner_->tl_cursor_tick_ = owner_->snapTick(xToTick(mx));
            owner_->tl_cursor_vrow_ = max_vr;
            owner_->tl_sel_anchor_vrow_ = 0;
            owner_->syncMarkerComboToCursor();
            update();
            return;
        }

        if (drag_mode_ == DragMode::None) {
            const int ruler_y = (owner_->timeline_scroll_ && owner_->timeline_scroll_->verticalScrollBar())
                                    ? owner_->timeline_scroll_->verticalScrollBar()->value()
                                    : 0;
            bool on_edge = false;
            const uint64_t hid = (my >= ruler_y + owner_->rulerHeightPx()) ? hitTestClip(mx, my, on_edge) : 0;
            setCursor((hid != 0 && on_edge) ? Qt::SizeHorCursor : Qt::ArrowCursor);
            return;
        }

        if (drag_mode_ == DragMode::EmptyPending) {
            if (std::abs(mx - drag_anchor_mx_) + std::abs(my - drag_anchor_my_) >= 5) {
                drag_mode_ = DragMode::MarqueeSelect;
                owner_->tl_has_range_sel_ = true;
                owner_->tl_sel_anchor_tick_ = drag_anchor_tick_;
                owner_->tl_sel_anchor_vrow_ = drag_anchor_vrow_;
            } else {
                return;
            }
        }

        if (drag_mode_ == DragMode::MarqueeSelect) {
            const int max_vr = std::max(0, static_cast<int>(owner_->visual_rows_.size()) - 1);
            owner_->tl_cursor_tick_ = owner_->snapTick(xToTick(mx));
            owner_->tl_cursor_vrow_ = std::clamp(yToVisualRow(my), 0, max_vr);
            update();
            return;
        }

        auto* clip = owner_->song_.findClip(drag_clip_id_);
        if (!clip) return;

        const Tick cur_tick = xToTick(mx);
        if (drag_mode_ == DragMode::Move) {
            const Tick delta = cur_tick - drag_anchor_tick_;
            const Tick new_start = std::max<Tick>(0, owner_->snapTick(drag_start_tick_ + delta));
            const int vrow = std::clamp(yToVisualRow(my), 0, std::max(0, static_cast<int>(owner_->visual_rows_.size()) - 1));
            const auto vr = owner_->visual_rows_[static_cast<size_t>(vrow)];
            if (new_start != clip->start_tick || vr.channel != clip->track || vr.lane != clip->lane) {
                drag_moved_ = true;
            }
            clip->start_tick = new_start;
            clip->track = vr.channel;
            clip->lane = vr.lane;
            owner_->selected_track_ = clip->track;
            owner_->selected_lane_ = clip->lane;
        } else if (drag_mode_ == DragMode::Resize) {
            const Tick min_len = owner_->isSnapEnabled()
                                     ? std::max<Tick>(120, owner_->snapGridTicks())
                                     : 120;
            const Tick raw_end = std::max<Tick>(clip->start_tick + min_len, cur_tick);
            const Tick snapped_end = owner_->snapTick(raw_end);
            const Tick new_len = std::max<Tick>(min_len, snapped_end - clip->start_tick);
            if (new_len != drag_start_len_) {
                drag_moved_ = true;
            }
            clip->length_ticks = new_len;
        }
        update();
    }

    void mouseReleaseEvent(QMouseEvent*) override {
        if (drag_mode_ == DragMode::None) {
            return;
        }
        if (drag_mode_ == DragMode::ScrubRuler ||
            drag_mode_ == DragMode::SelectRulerRange ||
            drag_mode_ == DragMode::EmptyPending ||
            drag_mode_ == DragMode::MarqueeSelect) {
            drag_mode_ = DragMode::None;
            update();
            return;
        }
        const DragMode finished = drag_mode_;
        const bool was_copied = drag_copied_;
        const bool was_moved = drag_moved_;
        drag_mode_ = DragMode::None;
        drag_clip_id_ = 0;
        drag_copied_ = false;
        drag_moved_ = false;

        if (!was_moved && !was_copied) {
            before_clips_.clear();
            update();
            return;
        }

        const auto after_clips = owner_->song_.clips;
        const QString desc = (finished == DragMode::Resize)
                                 ? QStringLiteral("Resize Clip")
                                 : (was_copied ? QStringLiteral("Duplicate Linked Clip")
                                               : QStringLiteral("Move Clip"));
        owner_->commitClipsEdit(std::move(before_clips_), after_clips, desc);
    }

    void mouseDoubleClickEvent(QMouseEvent* ev) override {
        if (ev->button() != Qt::LeftButton) {
            return;
        }
        const int mx = static_cast<int>(ev->position().x());
        const int my = static_cast<int>(ev->position().y());
        const int ruler_y = (owner_->timeline_scroll_ && owner_->timeline_scroll_->verticalScrollBar())
                                ? owner_->timeline_scroll_->verticalScrollBar()->value()
                                : 0;
        if (my < ruler_y + owner_->rulerHeightPx()) {
            const Tick bar_tick = owner_->snapTick(xToTick(mx));
            owner_->setTimelineCursorOnRuler(true, bar_tick);
            owner_->openInlineMarkerEditor(bar_tick);
            ev->accept();
            return;
        }
        bool on_edge = false;
        const uint64_t hit_id = hitTestClip(mx, my, on_edge);
        if (hit_id != 0) {
            owner_->selectClip(hit_id);
            owner_->setMelodyPanelVisible(true);
            if (owner_->melody_tabs_) {
                owner_->melody_tabs_->setCurrentIndex(0);
            }
        }
    }

    bool event(QEvent* ev) override {
        if (ev->type() == QEvent::ShortcutOverride) {
            auto* ke = static_cast<QKeyEvent*>(ev);
            const auto mods = ke->modifiers();
            const bool ctrl = (mods & Qt::ControlModifier) != 0;
            const bool alt = (mods & Qt::AltModifier) != 0;
            if (!ctrl && !alt) {
                const int k = ke->key();
                const bool keypad = (mods & Qt::KeypadModifier) != 0;
                const bool claim_keypad =
                    keypad && (k == Qt::Key_0 || k == Qt::Key_Period ||
                               k == Qt::Key_Insert || k == Qt::Key_Delete ||
                               k == Qt::Key_Plus || k == Qt::Key_Minus ||
                               k == Qt::Key_Enter ||
                               k == Qt::Key_1 || k == Qt::Key_2 || k == Qt::Key_4 ||
                               k == Qt::Key_6 || k == Qt::Key_7 || k == Qt::Key_8);
                const bool claim_top_digits = !keypad && (k >= Qt::Key_0 && k <= Qt::Key_9);
                const bool claim_edit =
                    (k == Qt::Key_Up || k == Qt::Key_Down || k == Qt::Key_Left || k == Qt::Key_Right ||
                     k == Qt::Key_Home || k == Qt::Key_End ||
                     k == Qt::Key_Return || k == Qt::Key_Enter || k == Qt::Key_Escape ||
                     k == Qt::Key_Insert || k == Qt::Key_Delete || k == Qt::Key_Backspace ||
                     k == Qt::Key_Plus || k == Qt::Key_Equal || k == Qt::Key_Minus ||
                     k == Qt::Key_C || k == Qt::Key_L || k == Qt::Key_R || k == Qt::Key_V);
                if (claim_keypad || claim_top_digits || claim_edit) {
                    ke->accept();
                    return true;
                }
            }
        }
        return QWidget::event(ev);
    }

    void focusOutEvent(QFocusEvent* ev) override {
        if (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::ClipMove) {
            owner_->commitTimelineClipMove();
        } else if (owner_->tl_kbd_mode_ == TrackTimelineWidget::TimelineKbdMode::NumericInput) {
            owner_->tl_kbd_mode_ = TrackTimelineWidget::TimelineKbdMode::Navigate;
            owner_->tl_num_buf_.clear();
        }
        update();
        QWidget::focusOutEvent(ev);
    }

    void keyPressEvent(QKeyEvent* ev) override {
        if (owner_->handleTimelineKeyInput(ev->key(), ev->modifiers())) {
            ev->accept();
            return;
        }
        QWidget::keyPressEvent(ev);
    }

private:
    enum class DragMode { None, Move, Resize, ScrubRuler, SelectRulerRange, EmptyPending, MarqueeSelect };

    int tickToX(Tick tick) const noexcept {
        return static_cast<int>(std::llround(static_cast<double>(tick) * owner_->pixelsPerTick()));
    }

    Tick xToTick(int x) const noexcept {
        const double ppt = owner_->pixelsPerTick();
        if (ppt <= 0.0) return 0;
        return std::max<Tick>(0, static_cast<Tick>(std::llround(static_cast<double>(x) / ppt)));
    }

    int visualRowToY(int vrow) const noexcept {
        return owner_->rulerHeightPx() + vrow * owner_->trackRowHeight();
    }

    int yToVisualRow(int y) const noexcept {
        return (y - owner_->rulerHeightPx()) / std::max(1, owner_->trackRowHeight());
    }

    uint64_t hitTestClip(int mx, int my, bool& on_right_edge) const {
        on_right_edge = false;
        const int vrow = yToVisualRow(my);
        if (vrow < 0 || vrow >= static_cast<int>(owner_->visual_rows_.size())) return 0;
        const auto vr = owner_->visual_rows_[static_cast<size_t>(vrow)];
        const double ppt = owner_->pixelsPerTick();
        const auto& clips = owner_->song_.clips;
        auto checkMatch = [&](const TrackClip& c) -> bool {
            const MidiBlock* blk = owner_->song_.findBlock(c.block_id);
            const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
            const Tick eff_len = (c.length_ticks > 0) ? c.length_ticks : nat;
            const int x = tickToX(c.start_tick);
            const int cw = std::max(8, static_cast<int>(std::llround(eff_len * ppt)));
            if (mx >= x && mx <= x + cw) {
                on_right_edge = (mx >= x + cw - kResizeHandlePx);
                return true;
            }
            return false;
        };

        for (size_t i = clips.size(); i > 0; --i) {
            const auto& c = clips[i - 1];
            if (c.track == vr.channel && c.lane == vr.lane && checkMatch(c)) {
                return c.id;
            }
        }
        // Collapsed Main row: fall back to hidden sub-lane clip if clicked
        if (!vr.is_sub_lane && !owner_->isChannelExpanded(vr.channel)) {
            for (size_t i = clips.size(); i > 0; --i) {
                const auto& c = clips[i - 1];
                if (c.track == vr.channel && c.lane > 0 && checkMatch(c)) {
                    return c.id;
                }
            }
        }
        return 0;
    }

    TrackTimelineWidget* owner_ = nullptr;
    DragMode drag_mode_ = DragMode::None;
    bool drag_copied_ = false;
    bool drag_moved_ = false;
    uint64_t drag_clip_id_ = 0;
    Tick drag_start_tick_ = 0;
    Tick drag_start_len_ = 0;
    Tick drag_anchor_tick_ = 0;
    int drag_anchor_mx_ = 0;
    int drag_anchor_my_ = 0;
    int drag_anchor_vrow_ = 0;
    int drag_start_track_ = 0;
    int drag_start_lane_ = 0;
    std::vector<TrackClip> before_clips_;

    bool drop_preview_active_ = false;
    QString drop_preview_block_id_;
    int drop_preview_track_ = 0;
    int drop_preview_lane_ = 0;
    Tick drop_preview_tick_ = 0;
};

// ===========================================================================
// Lightweight focus border wrapper (avoids runtime setStyleSheet() repolishing)
// ===========================================================================
class FocusBorderFrame : public QWidget {
public:
    explicit FocusBorderFrame(QWidget* parent = nullptr) : QWidget(parent) {
        layout_ = new QVBoxLayout(this);
        layout_->setContentsMargins(2, 2, 2, 2);
        layout_->setSpacing(0);
        connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
                this, [this] { update(); });
    }

    void setChildWidget(QWidget* child) {
        layout_->addWidget(child, 1);
    }

    void setFocused(bool focused) {
        if (focused_ != focused) {
            focused_ = focused;
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const auto& theme = UiThemeManager::instance();
        p.fillRect(rect(), focused_ ? theme.focusAccentColor() : theme.inactiveFrameColor());
    }

private:
    QVBoxLayout* layout_ = nullptr;
    bool focused_ = false;
};

// ===========================================================================
// TrackTimelineWidget
// ===========================================================================
TrackTimelineWidget::TrackTimelineWidget(Song& song,
                                         QUndoStack* undo_stack,
                                         TimelineEditedCallback on_edited,
                                         BlockEditedCallback on_block_edited,
                                         QWidget* parent)
    : QWidget(parent),
      song_(song),
      undo_stack_(undo_stack),
      on_edited_(std::move(on_edited)),
      on_block_edited_(std::move(on_block_edited)) {
    buildUi();
    refreshAll();
}

TrackTimelineWidget::~TrackTimelineWidget() {
    destroying_ = true;
    if (qApp) {
        qApp->removeEventFilter(this);
    }
}

void TrackTimelineWidget::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    // Song overview minimap embedded inside Tracks above Global Automation & toolbar
    overview_focus_frame_ = new FocusBorderFrame(this);
    song_overview_ = new SongOverviewWidget(song_, overview_focus_frame_);
    overview_focus_frame_->setChildWidget(song_overview_);
    root->addWidget(overview_focus_frame_);

    // Expandable Global Volume (%) & Tempo (BPM) automation editor (collapsed by default)
    global_auto_focus_frame_ = new FocusBorderFrame(this);
    global_auto_widget_ = new GlobalAutomationWidget(song_, undo_stack_, global_auto_focus_frame_);
    global_auto_focus_frame_->setChildWidget(global_auto_widget_);
    global_auto_focus_frame_->hide();
    root->addWidget(global_auto_focus_frame_);

    // Top Toolbar wrapped in ScrollableToolbar so narrow windows never clip controls
    auto* top_scroll = new ScrollableToolbar(this);
    top_bar_widget_ = top_scroll;
    top_bar_widget_->setMinimumWidth(0);
    QWidget* bar_parent = top_scroll->contentWidget();
    auto* bar = top_scroll->contentLayout();
    bar->setContentsMargins(0, 0, 0, 0);
    snap_check_ = new QCheckBox(QStringLiteral("Snap"), bar_parent);
    snap_check_->setChecked(true);
    snap_check_->setToolTip(QStringLiteral("Enable or disable grid snapping for clip placement and movement"));
    bar->addWidget(snap_check_);

    snap_combo_ = new QComboBox(bar_parent);
    snap_combo_->addItem(QStringLiteral("1 Bar"), static_cast<qlonglong>(kBarTicks));
    snap_combo_->addItem(QStringLiteral("1/2 Bar"), static_cast<qlonglong>(kPPQ * 2));
    snap_combo_->addItem(QStringLiteral("1/4 Bar"), static_cast<qlonglong>(kPPQ));
    snap_combo_->addItem(QStringLiteral("1/8 Bar"), static_cast<qlonglong>(kPPQ / 2));
    snap_combo_->addItem(QStringLiteral("1/16 Bar"), static_cast<qlonglong>(kPPQ / 4));
    snap_combo_->setCurrentIndex(0);
    snap_combo_->setToolTip(QStringLiteral("Timeline grid and transport step resolution (Bar / subdivision)"));
    bar->addWidget(snap_combo_);

    bar->addWidget(new QLabel(QStringLiteral(" Zoom:"), bar_parent));
    zoom_combo_ = new QComboBox(bar_parent);
    zoom_combo_->addItem(QStringLiteral("25%"), 0.00625);
    zoom_combo_->addItem(QStringLiteral("50%"), 0.0125);
    zoom_combo_->addItem(QStringLiteral("75%"), 0.01875);
    zoom_combo_->addItem(QStringLiteral("100%"), 0.025);
    zoom_combo_->addItem(QStringLiteral("150%"), 0.0375);
    zoom_combo_->addItem(QStringLiteral("200%"), 0.05);
    zoom_combo_->addItem(QStringLiteral("300%"), 0.075);
    zoom_combo_->setCurrentIndex(3);
    zoom_combo_->setToolTip(QStringLiteral("Horizontal Clip Timeline zoom level (Ctrl+- / Ctrl+= / Ctrl+0 / Ctrl+Wheel)"));
    bar->addWidget(zoom_combo_);

    bar->addSpacing(8);
    loop_check_ = new QCheckBox(QStringLiteral("Loop(l)"), bar_parent);
    loop_check_->setToolTip(QStringLiteral("Enable playback loop between Start and End bars (l)"));
    bar->addWidget(loop_check_);
    loop_start_spin_ = new QSpinBox(bar_parent);
    loop_start_spin_->setObjectName(QStringLiteral("loopStartSpin"));
    loop_start_spin_->setRange(1, 999);
    loop_start_spin_->setKeyboardTracking(false);
    loop_start_spin_->setToolTip(QStringLiteral("Loop Start Bar ([ to jump, Enter to apply & return)"));
    loop_end_spin_ = new QSpinBox(bar_parent);
    loop_end_spin_->setObjectName(QStringLiteral("loopEndSpin"));
    loop_end_spin_->setRange(2, 1000);
    loop_end_spin_->setValue(5);
    loop_end_spin_->setKeyboardTracking(false);
    loop_end_spin_->setToolTip(QStringLiteral("Loop End Bar (] to jump, Enter to apply & return)"));
    bar->addWidget(loop_start_spin_);
    bar->addWidget(new QLabel(QStringLiteral("→"), bar_parent));
    bar->addWidget(loop_end_spin_);

    bar->addSpacing(10);
    transport_slot_layout_ = new QHBoxLayout();
    transport_slot_layout_->setContentsMargins(0, 0, 0, 0);
    transport_slot_layout_->setSpacing(4);
    bar->addLayout(transport_slot_layout_);

    bar->addSpacing(10);
    auto* marker_lbl = new QLabel(QStringLiteral("Marker(/):"), bar_parent);
    marker_lbl->setToolTip(QStringLiteral("Press / to search and jump to a timeline Marker"));
    bar->addWidget(marker_lbl);

    marker_model_ = new QStandardItemModel(this);
    marker_proxy_ = new MarkerFilterProxyModel(this);
    marker_proxy_->setSourceModel(marker_model_);

    auto* mcb = new MarkerSearchComboBox(bar_parent);
    mcb->on_show_popup = [this] { toggleMarkerPopupFromArrow(); };
    mcb->on_hide_popup = [this] { hideMarkerSearchPopup(); };
    mcb->on_key_press = [this](QKeyEvent* ev) { return handleMarkerSearchKeyEvent(ev, false); };
    marker_combo_ = mcb;
    marker_combo_->setObjectName(QStringLiteral("timelineMarkerCombo"));
    marker_combo_->setEditable(true);
    marker_combo_->setCompleter(nullptr);
    marker_combo_->setInsertPolicy(QComboBox::NoInsert);
    marker_combo_->setMinimumWidth(135);
    marker_combo_->setMaximumWidth(200);
    marker_combo_->setModel(marker_proxy_);
    if (auto* le = marker_combo_->lineEdit()) {
        le->setPlaceholderText(QStringLiteral("Search Marker (/)"));
        le->setToolTip(QStringLiteral("Search Markers by name or bar number (/). Use Up/Down + Enter or click list item to jump, Esc to cancel."));
    }
    marker_combo_->setToolTip(QStringLiteral("Active Marker following cursor ([Mark1, Mark2)); press / to filter and jump"));
    bar->addWidget(marker_combo_);

    marker_popup_view_ = new QListView(this);
    marker_popup_view_->setObjectName(QStringLiteral("timelineMarkerSearchPopup"));
    marker_popup_view_->setFrameShape(QFrame::StyledPanel);
    marker_popup_view_->setFocusPolicy(Qt::NoFocus);
    marker_popup_view_->setMouseTracking(true);
    marker_popup_view_->setModel(marker_proxy_);
    marker_popup_view_->setItemDelegate(new MarkerPopupItemDelegate(marker_popup_view_));
    marker_popup_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    marker_popup_view_->setSelectionMode(QAbstractItemView::SingleSelection);
    marker_popup_view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    marker_popup_view_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    marker_popup_view_->setStyleSheet(QStringLiteral(
        "QListView#timelineMarkerSearchPopup { background: #1e2630; color: #f0f4f8; "
        "border: 1px solid #ffd54f; border-radius: 3px; padding: 2px; }"));
    marker_popup_view_->hide();

    marker_extend_check_ = new QCheckBox(QStringLiteral("Fill"), bar_parent);
    marker_extend_check_->setObjectName(QStringLiteral("timelineMarkerExtendCheck"));
    marker_extend_check_->setChecked(show_marker_extend_);
    marker_extend_check_->setToolTip(QStringLiteral("Fill Marker color bands to the next Marker on both Clip Timeline and Song Overview bar rulers"));
    bar->addWidget(marker_extend_check_);

    auto_toggle_btn_ = new QPushButton(QStringLiteral("Auto"), bar_parent);
    auto_toggle_btn_->setObjectName(QStringLiteral("globalAutoToggleBtn"));
    auto_toggle_btn_->setCheckable(true);
    auto_toggle_btn_->setChecked(false);
    auto_toggle_btn_->setToolTip(QStringLiteral("Show or hide the Global Volume & Tempo automation strip"));

    melody_toggle_btn_ = new QPushButton(QStringLiteral("Melody"), bar_parent);
    melody_toggle_btn_->setCheckable(true);
    melody_toggle_btn_->setChecked(true);
    melody_toggle_btn_->setToolTip(QStringLiteral("Show or hide the bottom synchronized Melody editor panel"));
    drawer_toggle_btn_ = new QPushButton(QStringLiteral("Library"), bar_parent);
    drawer_toggle_btn_->setCheckable(true);
    drawer_toggle_btn_->setChecked(true);
    drawer_toggle_btn_->setToolTip(QStringLiteral("Show or hide the right-side Clip Library panel (Ctrl+6)"));

    bar->addStretch(1);
    bar->addWidget(auto_toggle_btn_);
    bar->addWidget(melody_toggle_btn_);
    bar->addWidget(drawer_toggle_btn_);
    root->addWidget(top_bar_widget_);

    // Vertical splitter: Upper 16-Track Clip Timeline | Lower Synchronized Melody Editor
    v_splitter_ = new QSplitter(Qt::Vertical, this);
    root->addWidget(v_splitter_, 1);

    // 3-pane horizontal splitter: Track Headers | Clip Timeline | Compact Block Drawer
    splitter_ = new QSplitter(Qt::Horizontal, v_splitter_);

    // Left: Cakewalk 16-Track Pane (pure-cell keyboard nav, expandable Sub-Lanes, no cellWidgets)
    track_focus_frame_ = new FocusBorderFrame(splitter_);
    track_focus_frame_->setMinimumWidth(0);
    track_table_ = new QTableWidget(kNumChannels, ColCount, track_focus_frame_);
    track_focus_frame_->setChildWidget(track_table_);
    speaker_icon_ = makeSpeakerIcon(QColor(220, 226, 236));
    speaker_dim_icon_ = makeSpeakerIcon(QColor(150, 166, 184));

    track_table_->setHorizontalHeaderLabels({
        QStringLiteral("Ch"),
        QString(),
        QStringLiteral("+"),
        QStringLiteral("Name"),
        QStringLiteral("Vol"),
        QStringLiteral("Pan"),
    });
    if (auto* hdr_status = track_table_->horizontalHeaderItem(ColStatus)) {
        hdr_status->setIcon(speaker_icon_);
        hdr_status->setToolTip(QStringLiteral("Click to cycle Play / Mute (M) / Solo (S)"));
    }
    if (auto* hdr_vol = track_table_->horizontalHeaderItem(ColVol)) {
        hdr_vol->setToolTip(QStringLiteral("Initial Track Volume CC7 ('-' = keep external synth)"));
    }
    if (auto* hdr_pan = track_table_->horizontalHeaderItem(ColPan)) {
        hdr_pan->setToolTip(QStringLiteral("Initial Track Pan CC10 ('-' = keep external synth)"));
    }
    track_table_->verticalHeader()->setVisible(false);
    track_table_->verticalHeader()->setDefaultSectionSize(track_row_height_);
    track_table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    track_table_->horizontalHeader()->setFixedHeight(rulerHeightPx());
    track_table_->setSelectionBehavior(QAbstractItemView::SelectItems);
    track_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    track_table_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    track_table_->setTabKeyNavigation(false);
    track_table_->setAlternatingRowColors(false);
    track_table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    track_table_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    track_table_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    track_table_->setStyleSheet(
        QStringLiteral(
            "QTableWidget { border: none; }"
            "QTableWidget::item:selected { background-color: %1; color: #ffffff; border: 1px solid %2; }")
            .arg(UiThemeManager::instance().selectionBgColor().name(),
                 UiThemeManager::instance().focusAccentColor().name()));
    track_table_->setColumnWidth(ColCh, 38);
    track_table_->setColumnWidth(ColStatus, 30);
    track_table_->setColumnWidth(ColLaneOp, 24);
    track_table_->setColumnWidth(ColName, 136);
    track_table_->setColumnWidth(ColVol, 40);
    track_table_->setColumnWidth(ColPan, 40);

    // Center: Scrollable Clip Timeline Canvas
    timeline_focus_frame_ = new FocusBorderFrame(splitter_);
    timeline_focus_frame_->setMinimumWidth(0);
    timeline_scroll_ = new QScrollArea(timeline_focus_frame_);
    timeline_scroll_->setFrameShape(QFrame::NoFrame);
    timeline_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    canvas_ = new ClipTimelineCanvas(this, timeline_scroll_);
    timeline_scroll_->setWidget(canvas_);
    timeline_scroll_->setWidgetResizable(false);
    timeline_focus_frame_->setChildWidget(timeline_scroll_);

    // Right: Collapsible Clip Library (Blocks + Melody Clips with 1-based reorderable IDs)
    drawer_panel_ = new QWidget(splitter_);
    drawer_panel_->setMinimumWidth(0);
    auto* d_layout = new QVBoxLayout(drawer_panel_);
    d_layout->setContentsMargins(2, 2, 2, 2);
    d_layout->setSpacing(4);
    auto* d_hdr = new QHBoxLayout();
    auto* d_title = new QLabel(QStringLiteral("Clip Library"), drawer_panel_);
    d_title->setObjectName(QStringLiteral("clipLibraryTitleLabel"));
    d_title->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 14px;"));
    d_hdr->addWidget(d_title);
    d_hdr->addStretch(1);
    d_layout->addLayout(d_hdr);

    drawer_search_ = new QLineEdit(drawer_panel_);
    drawer_search_->setPlaceholderText(QStringLiteral("Filter ID, name, desc, #tag..."));
    drawer_search_->setClearButtonEnabled(true);
    drawer_search_->setToolTip(QStringLiteral("Filter Clip Library by ID, name, description, or #tag (space-separated AND)"));
    d_layout->addWidget(drawer_search_);

    auto* d_filter_row = new QHBoxLayout();
    d_filter_row->setSpacing(4);
    drawer_filter_ = new QComboBox(drawer_panel_);
    drawer_filter_->addItem(QStringLiteral("All"), DrawerFilterAll);
    drawer_filter_->addItem(QStringLiteral("Block"), DrawerFilterBlock);
    drawer_filter_->addItem(QStringLiteral("Algorithmic"), DrawerFilterAlg);
    drawer_filter_->addItem(QStringLiteral("Melody"), DrawerFilterMelody);
    drawer_filter_->setToolTip(QStringLiteral("Filter Clip Library by type (All, Block, Algorithmic, Melody)"));
    drawer_tag_filter_ = new QComboBox(drawer_panel_);
    drawer_tag_filter_->setObjectName(QStringLiteral("clipLibraryTagFilterCombo"));
    drawer_tag_filter_->addItem(QStringLiteral("Tag: All"), QString());
    drawer_tag_filter_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    drawer_tag_filter_->setMinimumWidth(80);
    drawer_tag_filter_->setToolTip(QStringLiteral("Filter Clip Library by a specific tag"));
    d_filter_row->addWidget(drawer_filter_, 1);
    d_filter_row->addWidget(drawer_tag_filter_, 1);
    d_layout->addLayout(d_filter_row);

    auto* d_btns = new QHBoxLayout();
    paint_btn_ = new QPushButton(QStringLiteral("Paint"), drawer_panel_);
    paint_btn_->setCheckable(true);
    paint_btn_->setToolTip(QStringLiteral("Toggle Paint mode: left-click empty timeline cells to place selected Clip"));
    paint_btn_->setStyleSheet(QStringLiteral(
        "QPushButton:checked { background-color: #d4ac0d; color: #111; font-weight: bold; }"));
    auto* place_btn = new QPushButton(QStringLiteral("+ Place"), drawer_panel_);
    place_btn->setToolTip(QStringLiteral("Place selected Clip Library item on the active track at cursor (Ins / Keypad 0)"));
    auto* up_btn = new QPushButton(QStringLiteral("\u25B2"), drawer_panel_);
    up_btn->setToolTip(QStringLiteral("Move Selected Up (updates 1-based ID)"));
    up_btn->setMaximumWidth(28);
    auto* down_btn = new QPushButton(QStringLiteral("\u25BC"), drawer_panel_);
    down_btn->setToolTip(QStringLiteral("Move Selected Down (updates 1-based ID)"));
    down_btn->setMaximumWidth(28);
    d_btns->addWidget(paint_btn_);
    d_btns->addWidget(place_btn);
    d_btns->addWidget(up_btn);
    d_btns->addWidget(down_btn);
    d_layout->addLayout(d_btns);

    connect(up_btn, &QPushButton::clicked, this, [this] { moveSelectedDrawerBlock(-1); });
    connect(down_btn, &QPushButton::clicked, this, [this] { moveSelectedDrawerBlock(1); });

    drawer_focus_frame_ = new FocusBorderFrame(drawer_panel_);
    drawer_list_ = new BlockDragListWidget(drawer_focus_frame_);
    drawer_list_->installEventFilter(this);
    drawer_list_->setToolTip(QStringLiteral("Clip Library — drag or press Enter/Ins to place (Ctrl+6)"));
    drawer_list_->on_font_zoom_delta = [this](int delta) {
        setDrawerFontSizePx(drawer_font_px_ + delta, true);
    };
    loadDrawerFontSize();
    drawer_focus_frame_->setChildWidget(drawer_list_);
    d_layout->addWidget(drawer_focus_frame_, 1);

    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setStretchFactor(2, 0);
    splitter_->setSizes({316, 784, 210});

    // Lower integrated Melody / Clip Editor & MIDI Keyboard Recorder
    melody_panel_ = new QWidget(v_splitter_);
    melody_panel_->setMinimumWidth(0);
    auto* mel_layout = new QVBoxLayout(melody_panel_);
    mel_layout->setContentsMargins(0, 2, 0, 0);
    mel_layout->setSpacing(2);

    auto* rec_bar = new QHBoxLayout();
    melody_label_ = new QLabel(QStringLiteral("Melody Editor: (select a clip)"), melody_panel_);
    melody_label_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    melody_label_->setMinimumWidth(0);
    melody_label_->setStyleSheet(QStringLiteral("font-weight: bold; padding-right: 8px;"));
    rec_bar->addWidget(melody_label_);

    auto* new_mel_btn = new QPushButton(QStringLiteral("+ New Melody"), melody_panel_);
    new_mel_btn->setToolTip(QStringLiteral("Create and insert a new 1-bar Melody clip on the selected channel (0)"));
    rec_bar->addWidget(new_mel_btn);
    rec_bar->addSpacing(8);

    rec_btn_ = new QPushButton(QStringLiteral("Rec (Live) (r)"), melody_panel_);
    rec_btn_->setCheckable(true);
    rec_btn_->setToolTip(QStringLiteral("Arm live MIDI recording onto the selected channel (r)"));
    rec_btn_->setStyleSheet(QStringLiteral(
        "QPushButton { font-weight: bold; }"
        "QPushButton:checked { background-color: #c0392b; color: white; }"));
    rec_bar->addWidget(rec_btn_);

    metronome_combo_ = new QComboBox(melody_panel_);
    metronome_combo_->setObjectName(QStringLiteral("tracksMetronomeCombo"));
    metronome_combo_->addItem(QStringLiteral("Click: Off"), 0);
    metronome_combo_->addItem(QStringLiteral("Click: Audio"), 1);
    metronome_combo_->addItem(QStringLiteral("Click: Ch10 HH"), 2);
    metronome_combo_->setCurrentIndex(1);  // Default: Audio
    metronome_combo_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    metronome_combo_->setToolTip(QStringLiteral(
        "Metronome mode during Rec (Live): Off, built-in Audio click, or MIDI Ch 10 Closed Hi-Hat (volume in Settings)"));
    connect(metronome_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (metronome_combo_) {
                    emit metronomeModeChanged(metronome_combo_->currentData().toInt());
                }
            });
    rec_bar->addWidget(metronome_combo_);

    rec_mode_combo_ = new QComboBox(melody_panel_);
    rec_mode_combo_->addItem(QStringLiteral("Overdub"), 0);
    rec_mode_combo_->addItem(QStringLiteral("Replace"), 1);
    rec_mode_combo_->setToolTip(QStringLiteral("Live recording mode: Overdub (merge) or Replace existing notes"));
    rec_bar->addWidget(rec_mode_combo_);

    auto_q_check_ = new QCheckBox(QStringLiteral("Auto-Q"), melody_panel_);
    auto_q_check_->setChecked(true);
    auto_q_check_->setToolTip(QStringLiteral("Automatically quantize live-recorded notes to the current grid"));
    rec_bar->addWidget(auto_q_check_);

    rec_bar->addSpacing(8);
    step_in_btn_ = new QPushButton(QStringLiteral("Step In"), melody_panel_);
    step_in_btn_->setCheckable(true);
    step_in_btn_->setToolTip(QStringLiteral("Toggle Step Input mode: play MIDI keyboard to enter notes step-by-step"));
    step_in_btn_->setStyleSheet(QStringLiteral(
        "QPushButton { font-weight: bold; }"
        "QPushButton:checked { background-color: #1e88e5; color: white; }"));
    rec_bar->addWidget(step_in_btn_);

    auto* rest_btn = new QPushButton(QStringLiteral("Rest"), melody_panel_);
    rest_btn->setMaximumWidth(48);
    rest_btn->setToolTip(QStringLiteral("Advance Step Input cursor forward by one rest step"));
    auto* rew_step_btn = new QPushButton(QStringLiteral("|<"), melody_panel_);
    rew_step_btn->setMaximumWidth(32);
    rew_step_btn->setToolTip(QStringLiteral("Reset Step Input cursor back to the beginning of the clip"));
    rec_bar->addWidget(rest_btn);
    rec_bar->addWidget(rew_step_btn);

    rec_bar->addStretch(1);
    mel_layout->addLayout(rec_bar);

    melody_focus_frame_ = new FocusBorderFrame(melody_panel_);
    melody_editor_stack_ = new QStackedWidget(melody_focus_frame_);
    melody_editor_stack_->setObjectName(QStringLiteral("melodyEditorStack"));
    melody_empty_page_ = new QLabel(
        QStringLiteral("Empty bar — no clip selected (press 0 or '+ New Melody' to create one)"),
        melody_editor_stack_);
    melody_empty_page_->setObjectName(QStringLiteral("melodyEmptyPage"));
    melody_empty_page_->setAlignment(Qt::AlignCenter);
    melody_empty_page_->setAutoFillBackground(true);
    melody_empty_page_->setStyleSheet(
        QStringLiteral("background-color: #1c2026; color: #8c96a6; font-size: 12px;"));
    melody_editor_stack_->addWidget(melody_empty_page_);

    melody_tabs_ = new QTabWidget(melody_editor_stack_);
    melody_tabs_->setTabPosition(QTabWidget::West);
    melody_tabs_->setFocusPolicy(Qt::NoFocus);
    if (auto* tb = melody_tabs_->tabBar()) {
        tb->setFocusPolicy(Qt::NoFocus);
    }
    melody_piano_roll_ = new PianoRollWidget(
        song_, undo_stack_,
        [this](const QString& bid) {
            populateDrawerList();
            canvas_->update();
            if (melody_tracker_ && melody_tracker_->blockId() == bid) {
                melody_tracker_->refreshFromBlock();
            }
            if (melody_events_ && melody_events_->blockId() == bid) {
                melody_events_->refreshFromBlock();
            }
            if (on_block_edited_) {
                on_block_edited_(bid);
            }
        },
        melody_tabs_);
    melody_piano_roll_->setGhostNotesAllowed(false);
    melody_piano_roll_->setZoomSettingsKey(QStringLiteral("ui/tracks_piano_roll_zoom_ppt"));
    melody_tracker_ = new TrackerEditorWidget(
        song_, undo_stack_,
        [this](const QString& bid) {
            populateDrawerList();
            canvas_->update();
            if (melody_piano_roll_ && melody_piano_roll_->blockId() == bid) {
                melody_piano_roll_->refreshFromBlock();
            }
            if (melody_events_ && melody_events_->blockId() == bid) {
                melody_events_->refreshFromBlock();
            }
            if (on_block_edited_) {
                on_block_edited_(bid);
            }
        },
        melody_tabs_);
    melody_events_ = new EventListWidget(
        song_, undo_stack_,
        [this](const QString& bid) {
            populateDrawerList();
            canvas_->update();
            if (melody_piano_roll_ && melody_piano_roll_->blockId() == bid) {
                melody_piano_roll_->refreshFromBlock();
            }
            if (melody_tracker_ && melody_tracker_->blockId() == bid) {
                melody_tracker_->refreshFromBlock();
            }
            if (on_block_edited_) {
                on_block_edited_(bid);
            }
        },
        melody_tabs_);
    melody_tabs_->addTab(melody_piano_roll_, QStringLiteral("Piano Roll"));
    melody_tabs_->addTab(melody_tracker_, QStringLiteral("Tracker"));
    melody_tabs_->addTab(melody_events_, QStringLiteral("Events"));
    melody_tabs_->setTabToolTip(0, QStringLiteral("Piano Roll editor (Ctrl+3)"));
    melody_tabs_->setTabToolTip(1, QStringLiteral("Tracker editor (Ctrl+4)"));
    melody_tabs_->setTabToolTip(2, QStringLiteral("MIDI Event List editor (Ctrl+5)"));
    melody_tracker_->setFontSettingsKey(QStringLiteral("ui/tracks_tracker_font_px"));
    melody_editor_stack_->addWidget(melody_tabs_);
    melody_editor_stack_->setCurrentWidget(melody_empty_page_);
    melody_focus_frame_->setChildWidget(melody_editor_stack_);
    mel_layout->addWidget(melody_focus_frame_, 1);

    connect(melody_tabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        if (destroying_ || switching_focus_ || !hasActiveClip()) {
            return;
        }
        if (idx == 0) {
            focusPane(FocusPane::MelodyPianoRoll);
        } else if (idx == 1) {
            focusPane(FocusPane::MelodyTracker);
        } else if (idx == 2) {
            focusPane(FocusPane::MelodyEvents);
        }
    });

    v_splitter_->setStretchFactor(0, 1);
    v_splitter_->setStretchFactor(1, 1);
    v_splitter_->setSizes({340, 300});

    connect(melody_piano_roll_, &PianoRollWidget::previewNoteRequested,
            this, &TrackTimelineWidget::previewNoteRequested);
    connect(melody_piano_roll_, &PianoRollWidget::seekRequested,
            this, &TrackTimelineWidget::seekRequested);
    connect(melody_tracker_, &TrackerEditorWidget::previewNoteRequested,
            this, &TrackTimelineWidget::previewNoteRequested);
    connect(melody_events_, &EventListWidget::previewNoteRequested,
            this, &TrackTimelineWidget::previewNoteRequested);
    connect(melody_piano_roll_, &PianoRollWidget::maximizeToggled,
            this, &TrackTimelineWidget::onMelodyMaximizeToggled);
    connect(new_mel_btn, &QPushButton::clicked, this, [this] {
        createNewMelodyClipProgrammatic();
    });
    connect(rec_btn_, &QPushButton::toggled, this, [this](bool armed) {
        if (updating_) return;
        setLiveRecordArmed(armed);
    });
    connect(step_in_btn_, &QPushButton::toggled, this, [this](bool active) {
        if (updating_) return;
        setStepInputActive(active);
    });
    connect(rest_btn, &QPushButton::clicked, this, [this] {
        const Tick step = std::max<Tick>(60, melody_piano_roll_->snapGridTicks());
        const auto* blk = song_.findBlock(selectedBlockId().toStdString());
        const Tick len = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
        setStepCursorTick((step_cursor_tick_ + step) % len);
    });
    connect(rew_step_btn, &QPushButton::clicked, this, [this] {
        setStepCursorTick(0);
    });
    connect(auto_toggle_btn_, &QPushButton::toggled, this, [this](bool vis) {
        setGlobalAutoVisible(vis);
    });
    connect(global_auto_widget_, &GlobalAutomationWidget::automationChanged, this, [this] {
        populateTrackTable();
        if (song_overview_) song_overview_->refreshFromSong();
        emit songStructureChanged();
    });
    connect(global_auto_widget_, &GlobalAutomationWidget::viewportRangeChanged,
            this, [this](Tick st, Tick end, Tick total) {
                if (song_overview_ && isGlobalAutoVisible()) {
                    song_overview_->setViewportRange(st, end, total);
                }
            });
    connect(song_overview_, &SongOverviewWidget::viewportPanRequested,
            this, [this](Tick start_tick) {
                if (isGlobalAutoVisible() && global_auto_widget_) {
                    global_auto_widget_->panViewportTo(start_tick);
                } else {
                    setViewportStartTick(start_tick);
                }
            });
    connect(song_overview_, &SongOverviewWidget::viewportRangeRequested,
            this, [this](Tick start_tick, Tick end_tick) {
                if (isGlobalAutoVisible() && global_auto_widget_) {
                    global_auto_widget_->setViewportRange(start_tick, end_tick);
                } else {
                    setViewportTickRange(start_tick, end_tick);
                }
            });
    connect(song_overview_, &SongOverviewWidget::keyboardPanRequested,
            this, [this](Tick delta_ticks) {
                if (isGlobalAutoVisible() && global_auto_widget_) {
                    global_auto_widget_->panViewportBy(delta_ticks);
                } else {
                    setViewportStartTick(viewportStartTick() + delta_ticks);
                }
            });
    connect(song_overview_, &SongOverviewWidget::keyboardZoomLengthRequested,
            this, [this](int delta_sign, bool coarse) {
                if (isGlobalAutoVisible() && global_auto_widget_) {
                    global_auto_widget_->adjustViewportLength(delta_sign, coarse);
                } else {
                    stepZoom(delta_sign > 0 ? -1 : +1, false);
                }
            });
    connect(snap_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (song_overview_) {
            song_overview_->setKeyboardPanStepTicks(snapGridTicks());
        }
    });
    connect(melody_toggle_btn_, &QPushButton::toggled, this, [this](bool vis) {
        melody_panel_->setVisible(vis);
    });

    // Vertical scroll sync between track pane and timeline (+ repaint sticky ruler)
    connect(track_table_->verticalScrollBar(), &QScrollBar::valueChanged,
            timeline_scroll_->verticalScrollBar(), &QScrollBar::setValue);
    connect(timeline_scroll_->verticalScrollBar(), &QScrollBar::valueChanged,
            track_table_->verticalScrollBar(), &QScrollBar::setValue);
    connect(timeline_scroll_->verticalScrollBar(), &QScrollBar::valueChanged,
            canvas_, [this] { if (canvas_) canvas_->update(); });
    connect(&UiThemeManager::instance(), &UiThemeManager::themeChanged,
            this, [this] {
                applyTrackTableFontSize();
                if (canvas_) canvas_->update();
            });

    // Wire toolbar controls
    connect(snap_check_, &QCheckBox::toggled, this, [this] { canvas_->update(); });
    connect(snap_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { canvas_->update(); });
    connect(zoom_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] {
                custom_pixels_per_tick_ = zoom_combo_->currentData().toDouble();
                updateCanvasGeometry();
            });
    connect(zoom_combo_, QOverload<int>::of(&QComboBox::activated),
            this, [this] {
                QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                                   QStringLiteral("midiseq"), QStringLiteral("midiseq"));
                saveZoomSetting(settings);
            });
    timeline_scroll_->viewport()->installEventFilter(this);
    canvas_->installEventFilter(this);
    track_table_->viewport()->installEventFilter(this);
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        loadZoomSetting(settings);
        loadTrackTableFontSize(settings);
        loadMarkerUiSettings(settings);
    }
    connect(timeline_scroll_->horizontalScrollBar(), &QScrollBar::valueChanged,
            this, [this] { notifyViewportChanged(); });
    connect(timeline_scroll_->horizontalScrollBar(), &QScrollBar::rangeChanged,
            this, [this] { notifyViewportChanged(); });
    connect(loop_check_, &QCheckBox::toggled, this, [this] { applyLoopRangeControls(); });
    connect(loop_start_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this] { applyLoopRangeControls(); });
    connect(loop_end_spin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this] { applyLoopRangeControls(); });
    connect(marker_extend_check_, &QCheckBox::toggled,
            this, [this](bool checked) { setShowMarkerExtend(checked, true); });
    if (marker_combo_ && marker_combo_->lineEdit()) {
        connect(marker_combo_->lineEdit(), &QLineEdit::textEdited,
                this, [this](const QString& raw_text) {
                    if (!marker_proxy_) return;
                    marker_search_active_ = true;
                    marker_typed_query_ = raw_text;
                    setMarkerSearchFilter(raw_text);
                    marker_has_completion_ = false;
                    if (marker_proxy_->rowCount() > 0) {
                        const QModelIndex top = marker_proxy_->index(0, 0);
                        selectMarkerPopupRow(0);
                        const QString q = raw_text.trimmed();
                        if (!q.isEmpty()) {
                            marker_has_completion_ = true;
                            if (!marker_last_key_was_delete_) {
                                const QString top_name = top.data(Qt::UserRole + 2).toString();
                                if (top_name.startsWith(raw_text, Qt::CaseInsensitive) &&
                                    top_name.size() > raw_text.size()) {
                                    QLineEdit* le = marker_combo_->lineEdit();
                                    QSignalBlocker sb(le);
                                    le->setText(top_name);
                                    le->setSelection(static_cast<int>(raw_text.size()),
                                                     static_cast<int>(top_name.size() - raw_text.size()));
                                }
                            }
                        }
                        showMarkerSearchPopup();
                    } else {
                        hideMarkerSearchPopup();
                    }
                });
    }
    if (marker_popup_view_) {
        connect(marker_popup_view_, &QListView::entered,
                this, [this](const QModelIndex&) {
                    if (marker_popup_view_ && marker_popup_view_->viewport()) {
                        marker_popup_view_->viewport()->update();
                    }
                });
        connect(marker_popup_view_, &QListView::clicked,
                this, [this](const QModelIndex& idx) {
                    if (!idx.isValid()) return;
                    commitMarkerPopupSelection(idx.row());
                });
    }

    connect(drawer_toggle_btn_, &QPushButton::toggled, this, [this](bool vis) {
        drawer_panel_->setVisible(vis);
    });

    // Wire track table edits, cell navigation & Sub-Lane interactions
    connect(track_table_, &QTableWidget::itemChanged,
            this, &TrackTimelineWidget::onTrackItemChanged);
    connect(track_table_, &QTableWidget::currentCellChanged,
            this, &TrackTimelineWidget::onTrackCurrentCellChanged);
    connect(track_table_, &QTableWidget::cellClicked,
            this, &TrackTimelineWidget::onTrackCellClicked);
    connect(track_table_, &QTableWidget::cellDoubleClicked,
            this, &TrackTimelineWidget::onTrackCellDoubleClicked);

    // Install solely on qApp so our 4-station Ctrl+Tab / Shift+Tab cycle runs once
    // and before QMdiArea::eventFilter.
    if (qApp) {
        qApp->installEventFilter(this);
    }
    updateFocusVisuals();

    // Wire drawer controls
    connect(drawer_search_, &QLineEdit::textChanged, this, [this] { populateDrawerList(); });
    connect(drawer_filter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { populateDrawerList(); });
    connect(drawer_tag_filter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { populateDrawerList(); });
    connect(drawer_list_, &QListWidget::currentItemChanged,
            this, [this](QListWidgetItem* cur, QListWidgetItem*) {
                if (updating_ || !cur) return;
                setHighlightedBlockId(cur->data(Qt::UserRole).toString());
            });
    connect(drawer_list_, &QListWidget::itemDoubleClicked,
            this, [this](QListWidgetItem* item) {
                if (!item) return;
                emit openBlockStudioRequested(item->data(Qt::UserRole).toString());
            });
    connect(place_btn, &QPushButton::clicked, this, [this] {
        const QString bid = currentDrawerBlockId();
        if (bid.isEmpty()) return;
        const Tick start = (playhead_tick_ >= 0) ? snapTick(playhead_tick_) : 0;
        addClipProgrammatic(selected_track_, bid, start, 0, selected_lane_);
    });
}

void TrackTimelineWidget::rebuildVisualRows() {
    visual_rows_.clear();
    visual_rows_.reserve(32);
    for (int ch = 0; ch < kNumChannels; ++ch) {
        const uint8_t lane_count = std::clamp<uint8_t>(song_.tracks[static_cast<size_t>(ch)].lane_count, 1, kMaxLanesPerTrack);
        if (lane_count <= 1) {
            channel_expanded_[static_cast<size_t>(ch)] = false;
        }
        visual_rows_.push_back({static_cast<uint8_t>(ch), 0, false});
        if (channel_expanded_[static_cast<size_t>(ch)] && lane_count > 1) {
            for (uint8_t lane = 1; lane < lane_count; ++lane) {
                visual_rows_.push_back({static_cast<uint8_t>(ch), lane, true});
            }
        }
    }
}

int TrackTimelineWidget::visualRowFor(int channel, int lane) const noexcept {
    for (size_t i = 0; i < visual_rows_.size(); ++i) {
        if (visual_rows_[i].channel == channel && visual_rows_[i].lane == lane) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

QWidget* TrackTimelineWidget::timelineCanvasWidget() const noexcept {
    return canvas_;
}

void TrackTimelineWidget::refreshAll() {
    updating_ = true;
    populateTrackTable();
    syncLoopRangeFromSong();
    refreshMarkerCombo();
    populateDrawerList();
    if (song_overview_) {
        song_overview_->setKeyboardPanStepTicks(snapGridTicks());
        song_overview_->refreshFromSong();
    }
    if (global_auto_widget_) {
        global_auto_widget_->setSongTotalTicks(timelineTotalTicks());
        global_auto_widget_->refreshFromSong();
    }
    if (selected_clip_id_ != 0 && !song_.findClip(selected_clip_id_)) {
        selected_clip_id_ = 0;
    }
    if (selected_clip_id_ == 0 && !song_.clips.empty()) {
        selected_clip_id_ = song_.clips.front().id;
        selected_track_ = song_.clips.front().track;
        selected_lane_ = song_.clips.front().lane;
        highlighted_block_id_ = QString::fromStdString(song_.clips.front().block_id);
    }
    const int cur_col = std::max(0, track_table_->currentColumn());
    int target_vrow = visualRowFor(selected_track_, selected_lane_);
    if (target_vrow < 0) {
        selected_lane_ = 0;
        target_vrow = std::max(0, visualRowFor(selected_track_, 0));
    }
    track_table_->setCurrentCell(target_vrow, cur_col);
    updating_ = false;
    refreshMelodyEditor();
    updateCanvasGeometry();
    emit selectedTrackChanged(selected_track_);
}

void TrackTimelineWidget::refreshBlocksDrawer() {
    populateDrawerList();
    canvas_->update();
}

void TrackTimelineWidget::populateTrackTable() {
    QSignalBlocker sb(track_table_);
    const bool prev_updating = updating_;
    updating_ = true;
    const int prev_col = std::clamp(track_table_->currentColumn(), 0, ColCount - 1);

    rebuildVisualRows();
    track_table_->clearContents();
    track_table_->setRowCount(static_cast<int>(visual_rows_.size()));

    for (int vrow = 0; vrow < static_cast<int>(visual_rows_.size()); ++vrow) {
        const auto& vr = visual_rows_[static_cast<size_t>(vrow)];
        const int ch = vr.channel;
        const auto& tr = song_.tracks[static_cast<size_t>(ch)];
        track_table_->setRowHeight(vrow, track_row_height_);

        const QColor row_bg = vr.is_sub_lane
                                  ? QColor(28, 34, 42)
                                  : ((ch % 2 == 0) ? QColor(36, 40, 48) : QColor(32, 36, 44));

        if (!vr.is_sub_lane) {
            const bool has_sub = tr.lane_count > 1;
            const QString ch_txt = has_sub
                                       ? QStringLiteral("%1%2")
                                             .arg(channel_expanded_[static_cast<size_t>(ch)] ? QStringLiteral("▾") : QStringLiteral("▸"))
                                             .arg(tr.channel + 1)
                                       : QString::number(tr.channel + 1);
            auto* ch_item = new QTableWidgetItem(ch_txt);
            ch_item->setFlags(ch_item->flags() & ~Qt::ItemIsEditable);
            ch_item->setTextAlignment(Qt::AlignCenter);
            ch_item->setBackground(row_bg);
            ch_item->setForeground(has_sub ? QColor(144, 202, 249) : QColor(220, 226, 236));
            ch_item->setToolTip(QStringLiteral("Double-click or press Enter to expand/collapse Sub-Lanes (PgDn/PgUp)"));
            track_table_->setItem(vrow, ColCh, ch_item);

            auto* status_item = new QTableWidgetItem(QString());
            status_item->setFlags(status_item->flags() & ~Qt::ItemIsEditable);
            status_item->setTextAlignment(Qt::AlignCenter);
            QFont bf = status_item->font();
            bf.setBold(true);
            status_item->setFont(bf);
            status_item->setToolTip(QStringLiteral("Click to cycle Play / Mute (M) / Solo (S)"));
            track_table_->setItem(vrow, ColStatus, status_item);
            updateStatusCellVisual(vrow);

            auto* add_item = new QTableWidgetItem(QStringLiteral("+"));
            add_item->setFlags(add_item->flags() & ~Qt::ItemIsEditable);
            add_item->setTextAlignment(Qt::AlignCenter);
            add_item->setFont(bf);
            add_item->setBackground(QColor(42, 62, 82));
            add_item->setForeground(QColor(179, 229, 252));
            add_item->setToolTip(QStringLiteral("Add Sub-Lane (Click / Enter / Insert)"));
            track_table_->setItem(vrow, ColLaneOp, add_item);

            auto* name_item = new QTableWidgetItem(QString::fromStdString(tr.name));
            name_item->setBackground(row_bg);
            name_item->setForeground(QColor(232, 236, 244));
            track_table_->setItem(vrow, ColName, name_item);

            auto* vol_item = new QTableWidgetItem(
                tr.initial_volume >= 0 ? QString::number(tr.initial_volume) : QStringLiteral("-"));
            vol_item->setTextAlignment(Qt::AlignCenter);
            vol_item->setBackground(row_bg);
            vol_item->setForeground(tr.initial_volume >= 0 ? QColor(129, 236, 200) : QColor(140, 150, 165));
            vol_item->setToolTip(QStringLiteral("Initial CC7 Volume (Enter to edit 0-127, +/- adjust, Del clears to '-')"));
            track_table_->setItem(vrow, ColVol, vol_item);

            auto* pan_item = new QTableWidgetItem(
                tr.initial_pan >= 0 ? QString::number(tr.initial_pan) : QStringLiteral("-"));
            pan_item->setTextAlignment(Qt::AlignCenter);
            pan_item->setBackground(row_bg);
            pan_item->setForeground(tr.initial_pan >= 0 ? QColor(129, 212, 250) : QColor(140, 150, 165));
            pan_item->setToolTip(QStringLiteral("Initial CC10 Pan (Enter to edit 0-127, +/- adjust, Del clears to '-')"));
            track_table_->setItem(vrow, ColPan, pan_item);
        } else {
            auto* ch_item = new QTableWidgetItem(QStringLiteral("└L%1").arg(vr.lane));
            ch_item->setFlags(ch_item->flags() & ~Qt::ItemIsEditable);
            ch_item->setTextAlignment(Qt::AlignCenter);
            ch_item->setBackground(row_bg);
            ch_item->setForeground(QColor(129, 184, 214));
            ch_item->setToolTip(QStringLiteral("Sub-Lane %1 of Ch %2 (double-click to collapse)").arg(vr.lane).arg(ch + 1));
            track_table_->setItem(vrow, ColCh, ch_item);

            auto* status_item = new QTableWidgetItem(QString());
            status_item->setFlags(status_item->flags() & ~Qt::ItemIsEditable);
            status_item->setTextAlignment(Qt::AlignCenter);
            QFont bf = status_item->font();
            bf.setBold(true);
            status_item->setFont(bf);
            status_item->setToolTip(QStringLiteral("Sub-Lane Play / Mute (Click / Enter / M)"));
            track_table_->setItem(vrow, ColStatus, status_item);
            updateStatusCellVisual(vrow);

            auto* del_item = new QTableWidgetItem(QStringLiteral("×"));
            del_item->setFlags(del_item->flags() & ~Qt::ItemIsEditable);
            del_item->setTextAlignment(Qt::AlignCenter);
            del_item->setFont(bf);
            del_item->setBackground(QColor(92, 43, 43));
            del_item->setForeground(QColor(255, 205, 210));
            del_item->setToolTip(QStringLiteral("Remove Sub-Lane (Click / Enter / Delete)"));
            track_table_->setItem(vrow, ColLaneOp, del_item);

            auto* name_item = new QTableWidgetItem(QStringLiteral("Sub %1").arg(vr.lane));
            name_item->setFlags(name_item->flags() & ~Qt::ItemIsEditable);
            QFont itf = name_item->font();
            itf.setItalic(true);
            name_item->setFont(itf);
            name_item->setBackground(row_bg);
            name_item->setForeground(QColor(160, 174, 190));
            track_table_->setItem(vrow, ColName, name_item);

            for (int mc : {ColVol, ColPan}) {
                auto* blank = new QTableWidgetItem(QString());
                blank->setFlags(blank->flags() & ~Qt::ItemIsEditable);
                blank->setBackground(row_bg);
                track_table_->setItem(vrow, mc, blank);
            }
        }
    }

    int target_vrow = visualRowFor(selected_track_, selected_lane_);
    if (target_vrow < 0) {
        target_vrow = std::max(0, visualRowFor(selected_track_, 0));
    }
    if (target_vrow < track_table_->rowCount()) {
        track_table_->setCurrentCell(target_vrow, prev_col);
    }
    updating_ = prev_updating;
}

void TrackTimelineWidget::refreshDrawerTagFilterCombo() {
    if (!drawer_tag_filter_) return;
    const QString prev_tag = drawer_tag_filter_->currentData().toString();
    const QStringList all_tags = collectSongBlockTags(song_);
    QSignalBlocker sb(drawer_tag_filter_);
    drawer_tag_filter_->clear();
    drawer_tag_filter_->addItem(QStringLiteral("Tag: All"), QString());
    int restore_idx = 0;
    for (const QString& t : all_tags) {
        drawer_tag_filter_->addItem(QLatin1Char('#') + t, t);
        if (!prev_tag.isEmpty() && t.compare(prev_tag, Qt::CaseInsensitive) == 0) {
            restore_idx = drawer_tag_filter_->count() - 1;
        }
    }
    drawer_tag_filter_->setCurrentIndex(restore_idx);
}

void TrackTimelineWidget::populateDrawerList() {
    refreshDrawerTagFilterCombo();
    QSignalBlocker sb(drawer_list_);
    const QString prev_id = currentDrawerBlockId();
    const QString query = drawer_search_ ? drawer_search_->text().trimmed() : QString();
    const int filter = drawer_filter_ ? drawer_filter_->currentData().toInt() : DrawerFilterAll;
    const QString selected_tag = drawer_tag_filter_ ? drawer_tag_filter_->currentData().toString() : QString();

    song_.ensureBlockOrderConsistent();

    drawer_list_->clear();
    int restore_row = -1;
    for (size_t i = 0; i < song_.block_order.size(); ++i) {
        const std::string& id = song_.block_order[i];
        const MidiBlock* blk = song_.findBlock(id);
        if (!blk) continue;
        const bool is_alg = !blk->processors().empty();
        const bool is_mel = blk->is_melody;
        if (filter == DrawerFilterBlock && (is_alg || is_mel)) continue;
        if (filter == DrawerFilterAlg && !is_alg) continue;
        if (filter == DrawerFilterMelody && !is_mel) continue;
        const QString qid = QString::fromStdString(id);
        const QString qname = blk->name.empty() ? qid : QString::fromStdString(blk->name);
        if (!matchesBlockFilter(*blk, qid, query, selected_tag)) {
            continue;
        }
        const int disp_id = static_cast<int>(i) + 1;
        const int bars = std::max(1, static_cast<int>(blk->length_ticks / kBarTicks));
        const size_t usage = song_.countBlockUsage(id);
        QString badge_flags;
        if (is_mel) badge_flags += QStringLiteral(" [Mel]");
        if (is_alg) badge_flags += QStringLiteral(" [Alg]");
        badge_flags += formatTagsBadge(blk->tags);
        auto* item = new QListWidgetItem(
            QStringLiteral("%1: %2 (%3b, ×%4)%5").arg(disp_id).arg(qname).arg(bars).arg(usage).arg(badge_flags),
            drawer_list_);
        item->setData(Qt::UserRole, qid);
        item->setToolTip(buildBlockItemTooltip(
            disp_id, qid, *blk,
            QStringLiteral("Drag onto timeline or type ID on Clip Timeline.")));
        if (qid == prev_id) {
            restore_row = drawer_list_->count() - 1;
        }
    }
    if (restore_row >= 0) {
        drawer_list_->setCurrentRow(restore_row);
    } else if (drawer_list_->count() > 0) {
        drawer_list_->setCurrentRow(0);
    }
}

bool TrackTimelineWidget::moveSelectedDrawerBlock(int delta) {
    const QString bid = currentDrawerBlockId();
    if (bid.isEmpty() || delta == 0) {
        return false;
    }
    const auto before_order = song_.block_order;
    song_.ensureBlockOrderConsistent();
    if (!song_.moveBlockOrder(bid.toStdString(), delta)) {
        song_.block_order = before_order;
        return false;
    }
    const auto after_order = song_.block_order;
    song_.block_order = before_order;
    pushBlockOrderEdit(undo_stack_, song_, before_order, after_order,
                       QStringLiteral("Reorder Library"),
                       [this] {
                           populateDrawerList();
                           if (canvas_) canvas_->update();
                           refreshMelodyEditor();
                           emit songStructureChanged();
                       });
    return true;
}

void TrackTimelineWidget::stepDrawerSelection(int delta) {
    if (!drawer_list_ || drawer_list_->count() == 0) {
        return;
    }
    const int cur = std::max(0, drawer_list_->currentRow());
    const int next = std::clamp(cur + delta, 0, drawer_list_->count() - 1);
    drawer_list_->setCurrentRow(next);
    if (auto* item = drawer_list_->item(next)) {
        drawer_list_->scrollToItem(item);
        setHighlightedBlockId(item->data(Qt::UserRole).toString());
    }
}

int TrackTimelineWidget::drawerCount() const {
    return drawer_list_ ? drawer_list_->count() : 0;
}

void TrackTimelineWidget::setDrawerFontSizePx(int px, bool persist) {
    drawer_font_px_ = std::clamp(px, kMinDrawerFontPx, kMaxDrawerFontPx);
    if (drawer_list_) {
        drawer_list_->applyFontPixelSize(drawer_font_px_);
    }
    if (persist) {
        saveDrawerFontSize();
    }
}

void TrackTimelineWidget::saveDrawerFontSize() const {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    saveDrawerFontSize(settings);
}

void TrackTimelineWidget::loadDrawerFontSize() {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    loadDrawerFontSize(settings);
}

void TrackTimelineWidget::saveDrawerFontSize(QSettings& settings) const {
    settings.setValue(QStringLiteral("ui/clip_library_font_px"), drawer_font_px_);
    settings.sync();
}

void TrackTimelineWidget::loadDrawerFontSize(QSettings& settings) {
    const int px = settings.value(QStringLiteral("ui/clip_library_font_px"),
                                  kDefaultDrawerFontPx).toInt();
    setDrawerFontSizePx(px, false);
}

void TrackTimelineWidget::applyTrackTableFontSize() {
    track_row_height_ = std::max(24, track_table_font_px_ + 16);
    const int icon_sz = std::clamp(track_table_font_px_ + 4, 14, 24);
    speaker_icon_ = makeSpeakerIcon(QColor(220, 226, 236), icon_sz);
    speaker_dim_icon_ = makeSpeakerIcon(QColor(150, 166, 184), icon_sz);
    if (track_table_) {
        QFont f = track_table_->font();
        f.setPixelSize(track_table_font_px_);
        track_table_->setFont(f);
        track_table_->setIconSize(QSize(icon_sz, icon_sz));
        track_table_->setStyleSheet(
            QStringLiteral(
                "QTableWidget { border: none; font-size: %1px; }"
                "QTableWidget::item:selected { background-color: %2; color: #ffffff; border: 1px solid %3; }")
                .arg(track_table_font_px_)
                .arg(UiThemeManager::instance().selectionBgColor().name(),
                     UiThemeManager::instance().focusAccentColor().name()));
        track_table_->verticalHeader()->setDefaultSectionSize(track_row_height_);
        for (int r = 0; r < track_table_->rowCount(); ++r) {
            track_table_->setRowHeight(r, track_row_height_);
        }
        const QFontMetrics fm(f);
        const double scale = static_cast<double>(track_table_font_px_) / 12.0;
        track_table_->setColumnWidth(ColCh, std::max(38, fm.horizontalAdvance(QStringLiteral("Sub 8")) + 14));
        track_table_->setColumnWidth(ColStatus, std::max(30, icon_sz + 14));
        track_table_->setColumnWidth(ColLaneOp, std::max(24, fm.horizontalAdvance(QStringLiteral("+")) + 16));
        track_table_->setColumnWidth(ColName, std::max(136, static_cast<int>(std::lround(136.0 * scale))));
        track_table_->setColumnWidth(ColVol, std::max(38, fm.horizontalAdvance(QStringLiteral("127")) + 14));
        track_table_->setColumnWidth(ColPan, std::max(38, fm.horizontalAdvance(QStringLiteral("127")) + 14));
        if (auto* hdr_status = track_table_->horizontalHeaderItem(ColStatus)) {
            hdr_status->setIcon(speaker_icon_);
        }
        for (int r = 0; r < static_cast<int>(visual_rows_.size()); ++r) {
            updateStatusCellVisual(r);
        }
    }
    updateCanvasGeometry();
}

void TrackTimelineWidget::setTrackTableFontSizePx(int px, bool persist) {
    track_table_font_px_ = std::clamp(px, kMinTrackFontPx, kMaxTrackFontPx);
    applyTrackTableFontSize();
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveTrackTableFontSize(settings);
    }
}

void TrackTimelineWidget::resetTrackTableFontSize(bool persist) {
    setTrackTableFontSizePx(kDefaultTrackFontPx, persist);
}

void TrackTimelineWidget::saveTrackTableFontSize(QSettings& settings) const {
    settings.setValue(QStringLiteral("ui/tracks_table_font_px"), track_table_font_px_);
}

void TrackTimelineWidget::loadTrackTableFontSize(QSettings& settings) {
    const int saved = settings.value(QStringLiteral("ui/tracks_table_font_px"), kDefaultTrackFontPx).toInt();
    track_table_font_px_ = std::clamp(saved, kMinTrackFontPx, kMaxTrackFontPx);
    applyTrackTableFontSize();
}

int TrackTimelineWidget::zoomLevelCount() const noexcept {
    return zoom_combo_ ? zoom_combo_->count() : 0;
}

void TrackTimelineWidget::setZoomPixelsPerTick(double ppt, bool persist) {
    if (!zoom_combo_ || zoom_combo_->count() == 0) {
        return;
    }
    int best_idx = 0;
    double best_diff = std::fabs(zoom_combo_->itemData(0).toDouble() - ppt);
    for (int i = 1; i < zoom_combo_->count(); ++i) {
        const double diff = std::fabs(zoom_combo_->itemData(i).toDouble() - ppt);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = i;
        }
    }
    {
        QSignalBlocker sb(zoom_combo_);
        zoom_combo_->setCurrentIndex(best_idx);
    }
    custom_pixels_per_tick_ = zoom_combo_->itemData(best_idx).toDouble();
    updateCanvasGeometry();
    if (persist) {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("midiseq"), QStringLiteral("midiseq"));
        saveZoomSetting(settings);
    }
}

void TrackTimelineWidget::stepZoom(int delta, bool persist) {
    if (!zoom_combo_ || zoom_combo_->count() == 0) {
        return;
    }
    const int next_idx = std::clamp(zoom_combo_->currentIndex() + delta, 0, zoom_combo_->count() - 1);
    setZoomPixelsPerTick(zoom_combo_->itemData(next_idx).toDouble(), persist);
}

void TrackTimelineWidget::resetZoom(bool persist) {
    setZoomPixelsPerTick(kDefaultZoomPpt, persist);
}

void TrackTimelineWidget::saveZoomSetting(QSettings& settings) const {
    settings.setValue(QStringLiteral("ui/timeline_zoom_ppt"), pixelsPerTick());
}

void TrackTimelineWidget::loadZoomSetting(QSettings& settings) {
    const double saved = settings.value(QStringLiteral("ui/timeline_zoom_ppt"), kDefaultZoomPpt).toDouble();
    setZoomPixelsPerTick(saved > 0.0 ? saved : kDefaultZoomPpt, false);
}

void TrackTimelineWidget::updateLiveTelemetry(uint16_t active_channel_mask, Tick playhead_tick) {
    if (active_channel_mask != last_active_mask_) {
        QSignalBlocker sb(track_table_);
        const bool prev_updating = updating_;
        updating_ = true;
        for (int ch = 0; ch < kNumChannels; ++ch) {
            const bool active = (active_channel_mask & (1u << ch)) != 0;
            const bool was_active = (last_active_mask_ & (1u << ch)) != 0;
            if (active != was_active) {
                const int vrow = visualRowFor(ch, 0);
                if (vrow >= 0) {
                    const auto& tr = song_.tracks[static_cast<size_t>(ch)];
                    if (!tr.mute && !tr.solo) {
                        if (auto* item = track_table_->item(vrow, ColStatus)) {
                            item->setBackground(active ? QColor(46, 204, 113) : QColor(46, 50, 56));
                        }
                    }
                }
            }
        }
        updating_ = prev_updating;
        last_active_mask_ = active_channel_mask;
    }

    if (playhead_tick != playhead_tick_) {
        playhead_tick_ = playhead_tick;
    if (global_auto_widget_) {
        global_auto_widget_->setPlayheadTick(playhead_tick);
    }
        canvas_->update();
        syncMelodyPlayhead();
    }
}

void TrackTimelineWidget::syncMelodyPlayhead() {
    Tick local_tick = -1;
    if (playhead_tick_ >= 0 && selected_clip_id_ != 0) {
        if (const auto* c = song_.findClip(selected_clip_id_);
            c && c->track == selected_track_ && c->lane == selected_lane_) {
            if (const auto* blk = song_.findBlock(c->block_id)) {
                const Tick nat = (blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
                const Tick eff = (c->length_ticks > 0) ? c->length_ticks : nat;
                if (playhead_tick_ >= c->start_tick && playhead_tick_ < c->start_tick + eff) {
                    local_tick = (playhead_tick_ - c->start_tick) % nat;
                }
            }
        }
    }
    if (melody_piano_roll_) {
        melody_piano_roll_->setPlayheadTick(local_tick);
    }
    if (melody_tracker_) {
        melody_tracker_->setPlayheadTick(local_tick);
    }
    if (melody_events_) {
        melody_events_->setPlayheadTick(local_tick);
    }
}

void TrackTimelineWidget::updateCanvasGeometry() {
    if (!canvas_) {
        return;
    }
    const QSize sz = canvas_->sizeHint();
    if (canvas_->minimumSize() != sz) {
        canvas_->setMinimumSize(sz);
    }
    if (canvas_->size() != sz) {
        canvas_->resize(sz);
    }
    canvas_->update();
    notifyViewportChanged();
}

void TrackTimelineWidget::applyLoopRangeControls() {
    if (updating_) return;
    song_.loop_range_enabled = loop_check_->isChecked();
    int start_bar = loop_start_spin_->value();
    int end_bar = loop_end_spin_->value();
    if (end_bar <= start_bar) {
        end_bar = start_bar + 1;
        QSignalBlocker sb(loop_end_spin_);
        loop_end_spin_->setValue(end_bar);
    }
    song_.loop_start_tick = static_cast<Tick>(start_bar - 1) * kBarTicks;
    song_.loop_end_tick = static_cast<Tick>(end_bar - 1) * kBarTicks;
    canvas_->update();
    emit loopRangeChanged(song_.loop_range_enabled, song_.loop_start_tick, song_.loop_end_tick);
}

void TrackTimelineWidget::syncLoopRangeFromSong() {
    QSignalBlocker b1(loop_check_);
    QSignalBlocker b2(loop_start_spin_);
    QSignalBlocker b3(loop_end_spin_);
    loop_check_->setChecked(song_.loop_range_enabled);
    const int max_sb = loop_start_spin_->maximum();
    const int max_eb = loop_end_spin_->maximum();
    const int sb = std::clamp(static_cast<int>(song_.loop_start_tick / kBarTicks) + 1, 1, max_sb);
    const int eb = std::clamp(static_cast<int>(song_.loop_end_tick / kBarTicks) + 1, sb + 1, max_eb);
    loop_start_spin_->setValue(sb);
    loop_end_spin_->setValue(eb);
}

int TrackTimelineWidget::trackRowCount() const {
    return track_table_->rowCount();
}

int TrackTimelineWidget::trackColumnCount() const {
    return track_table_->columnCount();
}

QString TrackTimelineWidget::trackColumnHeader(int col) const {
    if (auto* item = track_table_->horizontalHeaderItem(col)) {
        return item->text();
    }
    return {};
}

QString TrackTimelineWidget::selectedBlockId() const {
    if (const auto* c = song_.findClip(selected_clip_id_)) {
        return QString::fromStdString(c->block_id);
    }
    return {};
}

void TrackTimelineWidget::selectClip(uint64_t clip_id) {
    if (rec_dirty_ && clip_id != selected_clip_id_) {
        finalizeActiveLiveRecording();
    }
    const auto* c = song_.findClip(clip_id);
    if (!c) return;
    selected_clip_id_ = clip_id;
    selected_track_ = c->track;
    selected_lane_ = c->lane;
    highlighted_block_id_ = QString::fromStdString(c->block_id);
    if (c->lane > 0 && !channel_expanded_[static_cast<size_t>(c->track)]) {
        channel_expanded_[static_cast<size_t>(c->track)] = true;
        populateTrackTable();
        updateCanvasGeometry();
    }
    if (track_table_) {
        const int vrow = visualRowFor(selected_track_, selected_lane_);
        const int col = std::clamp(track_table_->currentColumn(), 0, ColCount - 1);
        if (vrow >= 0) {
            const bool prev = updating_;
            updating_ = true;
            QSignalBlocker sb(track_table_);
            track_table_->setCurrentCell(vrow, col);
            updating_ = prev;
        }
    }
    refreshMelodyEditor();
    emit selectedTrackChanged(selected_track_);
    canvas_->update();
    emit clipSelected(clip_id, c->track, highlighted_block_id_);
}

void TrackTimelineWidget::selectTrack(int track_idx, int lane) {
    const int next_tr = std::clamp(track_idx, 0, kNumChannels - 1);
    const int max_l = std::max(0, static_cast<int>(song_.tracks[static_cast<size_t>(next_tr)].lane_count) - 1);
    const int next_ln = std::clamp(lane, 0, max_l);
    if (rec_dirty_ && (next_tr != selected_track_ || next_ln != selected_lane_)) {
        finalizeActiveLiveRecording();
    }
    selected_track_ = next_tr;
    const int max_lane = std::max(0, static_cast<int>(song_.tracks[static_cast<size_t>(selected_track_)].lane_count) - 1);
    selected_lane_ = std::clamp(lane, 0, max_lane);
    if (selected_lane_ > 0 && !channel_expanded_[static_cast<size_t>(selected_track_)]) {
        channel_expanded_[static_cast<size_t>(selected_track_)] = true;
        populateTrackTable();
        updateCanvasGeometry();
    }
    if (track_table_) {
        const int vrow = visualRowFor(selected_track_, selected_lane_);
        const int col = std::clamp(track_table_->currentColumn(), 0, ColCount - 1);
        if (vrow >= 0) {
            const bool prev = updating_;
            updating_ = true;
            QSignalBlocker sb(track_table_);
            track_table_->setCurrentCell(vrow, col);
            updating_ = prev;
        }
    }
    updateActiveClipForSelectedTrack();
    refreshMelodyEditor();
    emit selectedTrackChanged(selected_track_);
    canvas_->update();
}

void TrackTimelineWidget::onTrackCurrentCellChanged(int cur_row, int, int, int) {
    if (updating_ || cur_row < 0 || cur_row >= static_cast<int>(visual_rows_.size())) {
        return;
    }
    const auto vr = visual_rows_[static_cast<size_t>(cur_row)];
    if (vr.channel == selected_track_ && vr.lane == selected_lane_) {
        return;
    }
    selected_track_ = vr.channel;
    selected_lane_ = vr.lane;
    updateActiveClipForSelectedTrack();
    refreshMelodyEditor();
    emit selectedTrackChanged(selected_track_);
    canvas_->update();
}

void TrackTimelineWidget::onTrackCellClicked(int row, int col) {
    if (row < 0 || row >= static_cast<int>(visual_rows_.size())) return;
    const auto vr = visual_rows_[static_cast<size_t>(row)];
    if (col == ColLaneOp) {
        if (!vr.is_sub_lane) {
            addSubLaneForChannel(vr.channel);
        } else {
            removeSubLaneForChannel(vr.channel, vr.lane);
        }
    } else if (col == ColStatus) {
        cycleStatusAtVisualRow(row);
    }
}

void TrackTimelineWidget::onTrackCellDoubleClicked(int row, int col) {
    if (row < 0 || row >= static_cast<int>(visual_rows_.size())) return;
    // Only double-clicking Ch expands/collapses Sub-Lanes (ColStatus cycles Play/M/S).
    if (col != ColCh) {
        return;
    }
    const auto vr = visual_rows_[static_cast<size_t>(row)];
    if (!vr.is_sub_lane) {
        toggleChannelExpanded(vr.channel);
    } else {
        setChannelExpanded(vr.channel, false);
    }
}

void TrackTimelineWidget::activateCellAt(int vrow, int col) {
    if (vrow < 0 || vrow >= static_cast<int>(visual_rows_.size())) return;
    const auto vr = visual_rows_[static_cast<size_t>(vrow)];
    switch (col) {
        case ColCh:
            if (!vr.is_sub_lane) {
                toggleChannelExpanded(vr.channel);
            } else {
                setChannelExpanded(vr.channel, false);
            }
            break;
        case ColStatus:
            cycleStatusAtVisualRow(vrow);
            break;
        case ColLaneOp:
            if (!vr.is_sub_lane) {
                addSubLaneForChannel(vr.channel);
            } else {
                removeSubLaneForChannel(vr.channel, vr.lane);
            }
            break;
        case ColName:
        case ColVol:
        case ColPan:
            if (!vr.is_sub_lane) {
                if (auto* item = track_table_->item(vrow, col)) {
                    track_table_->editItem(item);
                }
            }
            break;
        default:
            break;
    }
}

void TrackTimelineWidget::updateStatusCellVisual(int vrow) {
    if (!track_table_ || vrow < 0 || vrow >= static_cast<int>(visual_rows_.size())) return;
    auto* item = track_table_->item(vrow, ColStatus);
    if (!item) return;

    const auto vr = visual_rows_[static_cast<size_t>(vrow)];
    QSignalBlocker sb(track_table_);
    const bool prev = updating_;
    updating_ = true;

    if (!vr.is_sub_lane) {
        const auto& tr = song_.tracks[vr.channel];
        if (tr.mute) {
            item->setIcon(QIcon());
            item->setText(QStringLiteral("M"));
            item->setBackground(QColor(192, 57, 43));
            item->setForeground(Qt::white);
        } else if (tr.solo) {
            item->setIcon(QIcon());
            item->setText(QStringLiteral("S"));
            item->setBackground(QColor(212, 172, 13));
            item->setForeground(Qt::white);
        } else {
            item->setText(QString());
            item->setIcon(speaker_icon_);
            item->setBackground((last_active_mask_ & (1u << vr.channel))
                                    ? QColor(46, 204, 113)
                                    : QColor(46, 50, 56));
            item->setForeground(QColor(220, 226, 236));
        }
    } else {
        const bool lane_muted = song_.isLaneMuted(vr.channel, vr.lane);
        if (lane_muted) {
            item->setIcon(QIcon());
            item->setText(QStringLiteral("M"));
            item->setBackground(QColor(184, 74, 57));
            item->setForeground(Qt::white);
        } else {
            item->setText(QString());
            item->setIcon(speaker_dim_icon_);
            item->setBackground(QColor(28, 34, 42));
            item->setForeground(QColor(160, 174, 190));
        }
    }
    updating_ = prev;
}

void TrackTimelineWidget::cycleStatusAtVisualRow(int vrow) {
    if (vrow < 0 || vrow >= static_cast<int>(visual_rows_.size())) return;
    const auto vr = visual_rows_[static_cast<size_t>(vrow)];
    if (!vr.is_sub_lane) {
        auto& tr = song_.tracks[vr.channel];
        if (!tr.mute && !tr.solo) {
            tr.mute = true;
            tr.solo = false;
        } else if (tr.mute) {
            tr.mute = false;
            tr.solo = true;
        } else {
            tr.mute = false;
            tr.solo = false;
        }
        updateStatusCellVisual(vrow);
        emit trackMuteToggled(vr.channel, tr.mute);
        emit trackSoloToggled(vr.channel, tr.solo);
    } else {
        toggleMuteAtVisualRow(vrow);
    }
}

void TrackTimelineWidget::toggleMuteAtVisualRow(int vrow) {
    if (vrow < 0 || vrow >= static_cast<int>(visual_rows_.size())) return;
    const auto vr = visual_rows_[static_cast<size_t>(vrow)];
    if (!vr.is_sub_lane) {
        auto& tr = song_.tracks[vr.channel];
        tr.mute = !tr.mute;
        bool cleared_solo = false;
        if (tr.mute && tr.solo) {
            tr.solo = false;
            cleared_solo = true;
        }
        updateStatusCellVisual(vrow);
        if (cleared_solo) {
            emit trackSoloToggled(vr.channel, false);
        }
        emit trackMuteToggled(vr.channel, tr.mute);
    } else {
        const bool next = !song_.isLaneMuted(vr.channel, vr.lane);
        song_.setLaneMuted(vr.channel, vr.lane, next);
        updateStatusCellVisual(vrow);
        canvas_->update();
        emit songStructureChanged();
    }
}

void TrackTimelineWidget::toggleSoloAtVisualRow(int vrow) {
    if (vrow < 0 || vrow >= static_cast<int>(visual_rows_.size())) return;
    const auto vr = visual_rows_[static_cast<size_t>(vrow)];
    if (vr.is_sub_lane) return;
    auto& tr = song_.tracks[vr.channel];
    tr.solo = !tr.solo;
    bool cleared_mute = false;
    if (tr.solo && tr.mute) {
        tr.mute = false;
        cleared_mute = true;
    }
    updateStatusCellVisual(vrow);
    if (cleared_mute) {
        emit trackMuteToggled(vr.channel, false);
    }
    emit trackSoloToggled(vr.channel, tr.solo);
}

uint8_t TrackTimelineWidget::addSubLaneForChannel(int channel) {
    if (channel < 0 || channel >= kNumChannels) return 0;
    const auto before_tracks = song_.tracks;
    const auto before_clips = song_.clips;
    const uint8_t new_lane = song_.addSubLane(static_cast<uint8_t>(channel));
    if (new_lane == 0) {
        return 0;
    }
    const auto after_tracks = song_.tracks;
    const auto after_clips = song_.clips;
    song_.tracks = before_tracks;
    song_.clips = before_clips;

    channel_expanded_[static_cast<size_t>(channel)] = true;
    selected_track_ = channel;
    selected_lane_ = new_lane;
    selected_clip_id_ = 0;
    highlighted_block_id_.clear();
    commitTracksClipsEdit(before_tracks, before_clips, after_tracks, after_clips,
                          QStringLiteral("Add Sub-Lane Ch %1").arg(channel + 1));
    return new_lane;
}

bool TrackTimelineWidget::removeSubLaneForChannel(int channel, int lane) {
    if (channel < 0 || channel >= kNumChannels || lane < 1) return false;
    const auto before_tracks = song_.tracks;
    const auto before_clips = song_.clips;
    if (!song_.removeSubLane(static_cast<uint8_t>(channel), static_cast<uint8_t>(lane))) {
        return false;
    }
    const auto after_tracks = song_.tracks;
    const auto after_clips = song_.clips;
    song_.tracks = before_tracks;
    song_.clips = before_clips;

    if (selected_track_ == channel) {
        selected_lane_ = std::max(0, std::min<int>(selected_lane_, static_cast<int>(after_tracks[static_cast<size_t>(channel)].lane_count) - 1));
    }
    pushTimelineTracksClipsEdit(
        undo_stack_, song_,
        before_tracks, before_clips,
        after_tracks, after_clips,
        QStringLiteral("Remove Sub-Lane Ch %1 L%2").arg(channel + 1).arg(lane),
        [this, channel, orig_count = before_tracks[static_cast<size_t>(channel)].lane_count] {
            if (song_.tracks[static_cast<size_t>(channel)].lane_count >= orig_count &&
                song_.tracks[static_cast<size_t>(channel)].lane_count > 1) {
                channel_expanded_[static_cast<size_t>(channel)] = true;
            }
            onUndoRedoApplied();
        });
    return true;
}

bool TrackTimelineWidget::isChannelExpanded(int channel) const noexcept {
    if (channel < 0 || channel >= kNumChannels) return false;
    return channel_expanded_[static_cast<size_t>(channel)] &&
           song_.tracks[static_cast<size_t>(channel)].lane_count > 1;
}

void TrackTimelineWidget::setChannelExpanded(int channel, bool expanded) {
    if (channel < 0 || channel >= kNumChannels) return;
    if (expanded && song_.tracks[static_cast<size_t>(channel)].lane_count <= 1) {
        return;
    }
    if (channel_expanded_[static_cast<size_t>(channel)] == expanded) {
        return;
    }
    channel_expanded_[static_cast<size_t>(channel)] = expanded;
    if (!expanded && selected_track_ == channel && selected_lane_ > 0) {
        selected_lane_ = 0;
        updateActiveClipForSelectedTrack();
        refreshMelodyEditor();
    }
    populateTrackTable();
    updateCanvasGeometry();
}

void TrackTimelineWidget::toggleChannelExpanded(int channel) {
    setChannelExpanded(channel, !isChannelExpanded(channel));
}

QListWidget* TrackTimelineWidget::drawerListWidget() const noexcept {
    return drawer_list_;
}

bool TrackTimelineWidget::isGlobalAutoVisible() const noexcept {
    return auto_toggle_btn_ && auto_toggle_btn_->isChecked();
}

void TrackTimelineWidget::setGlobalAutoVisible(bool visible) {
    if (auto_toggle_btn_ && auto_toggle_btn_->isChecked() != visible) {
        QSignalBlocker sb(auto_toggle_btn_);
        auto_toggle_btn_->setChecked(visible);
    }
    if (global_auto_focus_frame_) {
        global_auto_focus_frame_->setVisible(visible && !melody_maximized_);
    }
    if (!song_overview_) {
        return;
    }
    if (visible && global_auto_widget_) {
        global_auto_widget_->setSongTotalTicks(timelineTotalTicks());
        global_auto_widget_->refreshFromSong();
        song_overview_->setOverviewTarget(OverviewTarget::GlobalAutomation);
        song_overview_->setViewportRange(
            global_auto_widget_->viewportStartTick(),
            global_auto_widget_->viewportEndTick(),
            global_auto_widget_->totalTicks());
    } else {
        if (active_focus_pane_ == FocusPane::GlobalAutomation) {
            focusPane(FocusPane::SongOverview);
        }
        song_overview_->setOverviewTarget(OverviewTarget::ClipTimeline);
        notifyViewportChanged();
    }
}

void TrackTimelineWidget::focusPane(FocusPane pane) {
    if (destroying_) {
        return;
    }
    if (marker_search_active_) {
        marker_search_active_ = false;
        marker_has_completion_ = false;
        marker_typed_query_.clear();
        setMarkerSearchFilter(QString());
        hideMarkerSearchPopup();
        syncMarkerComboToCursor();
    }
    const bool prev_switching = switching_focus_;
    switching_focus_ = true;
    active_focus_pane_ = pane;
    if (pane == FocusPane::TrackTable || pane == FocusPane::ClipTimeline || pane == FocusPane::ClipLibrary) {
        last_middle_pane_ = pane;
    } else if (pane == FocusPane::MelodyPianoRoll || pane == FocusPane::MelodyTracker || pane == FocusPane::MelodyEvents) {
        last_melody_pane_ = pane;
    }
    switch (pane) {
        case FocusPane::SongOverview:
            if (song_overview_) {
                song_overview_->setFocus(Qt::TabFocusReason);
            }
            break;
        case FocusPane::GlobalAutomation:
            setGlobalAutoVisible(true);
            if (global_auto_widget_ && global_auto_widget_->canvasWidget()) {
                global_auto_widget_->canvasWidget()->setFocus(Qt::TabFocusReason);
            }
            break;
        case FocusPane::TrackTable:
            if (track_table_) {
                track_table_->setFocus(Qt::TabFocusReason);
            }
            break;
        case FocusPane::ClipTimeline:
            if (canvas_) {
                canvas_->setFocus(Qt::TabFocusReason);
            }
            break;
        case FocusPane::MelodyPianoRoll:
            setMelodyPanelVisible(true);
            if (melody_tabs_) {
                melody_tabs_->setCurrentIndex(0);
            }
            if (hasActiveClip()) {
                if (melody_editor_stack_ && melody_tabs_) {
                    melody_editor_stack_->setCurrentWidget(melody_tabs_);
                }
                if (melody_piano_roll_) {
                    melody_piano_roll_->focusCanvas();
                }
            } else if (melody_editor_stack_ && melody_empty_page_) {
                melody_editor_stack_->setCurrentWidget(melody_empty_page_);
            }
            break;
        case FocusPane::MelodyTracker:
            setMelodyPanelVisible(true);
            if (melody_tabs_) {
                melody_tabs_->setCurrentIndex(1);
            }
            if (hasActiveClip()) {
                if (melody_editor_stack_ && melody_tabs_) {
                    melody_editor_stack_->setCurrentWidget(melody_tabs_);
                }
                if (melody_tracker_) {
                    melody_tracker_->focusCanvas();
                }
            } else if (melody_editor_stack_ && melody_empty_page_) {
                melody_editor_stack_->setCurrentWidget(melody_empty_page_);
            }
            break;
        case FocusPane::MelodyEvents:
            setMelodyPanelVisible(true);
            if (melody_tabs_) {
                melody_tabs_->setCurrentIndex(2);
            }
            if (hasActiveClip()) {
                if (melody_editor_stack_ && melody_tabs_) {
                    melody_editor_stack_->setCurrentWidget(melody_tabs_);
                }
                if (melody_events_) {
                    melody_events_->focusTable();
                }
            } else if (melody_editor_stack_ && melody_empty_page_) {
                melody_editor_stack_->setCurrentWidget(melody_empty_page_);
            }
            break;
        case FocusPane::ClipLibrary:
            setDrawerVisible(true);
            if (drawer_list_) {
                if (drawer_list_->count() > 0 && drawer_list_->currentRow() < 0) {
                    drawer_list_->setCurrentRow(0);
                }
                drawer_list_->setFocus(Qt::TabFocusReason);
            }
            break;
    }
    switching_focus_ = prev_switching;
    updateFocusVisuals();
}

bool TrackTimelineWidget::navigateFocusSpatial(int dx, int dy) {
    if (destroying_ || (dx == 0 && dy == 0)) {
        return false;
    }
    const FocusPane prev = active_focus_pane_;
    if (dy != 0) {
        const FocusPane middle_target =
            (last_middle_pane_ == FocusPane::ClipLibrary && !isDrawerVisible())
                ? FocusPane::ClipTimeline
                : last_middle_pane_;
        std::vector<FocusPane> tiers;
        tiers.reserve(4);
        tiers.push_back(FocusPane::SongOverview);
        if (isGlobalAutoVisible()) {
            tiers.push_back(FocusPane::GlobalAutomation);
        }
        if (!melody_maximized_) {
            tiers.push_back(middle_target);
        }
        if (hasActiveClip()) {
            tiers.push_back(last_melody_pane_);
        }
        int cur_tier = 0;
        const bool in_middle = (prev == FocusPane::TrackTable ||
                                prev == FocusPane::ClipTimeline ||
                                prev == FocusPane::ClipLibrary);
        const bool in_melody = (prev == FocusPane::MelodyPianoRoll ||
                                prev == FocusPane::MelodyTracker ||
                                prev == FocusPane::MelodyEvents);
        for (int i = 0; i < static_cast<int>(tiers.size()); ++i) {
            const FocusPane t = tiers[static_cast<size_t>(i)];
            if (t == prev ||
                (in_middle && t == middle_target) ||
                (in_melody && t == last_melody_pane_)) {
                cur_tier = i;
                break;
            }
        }
        const int next_tier = std::clamp(cur_tier + (dy > 0 ? 1 : -1),
                                         0,
                                         static_cast<int>(tiers.size()) - 1);
        const FocusPane target = tiers[static_cast<size_t>(next_tier)];
        if (target == prev) {
            return false;
        }
        focusPane(target);
        return true;
    }

    // Horizontal movement (dx != 0)
    std::vector<FocusPane> cols;
    if (prev == FocusPane::TrackTable ||
        prev == FocusPane::ClipTimeline ||
        prev == FocusPane::ClipLibrary) {
        cols.push_back(FocusPane::TrackTable);
        cols.push_back(FocusPane::ClipTimeline);
        if (isDrawerVisible()) {
            cols.push_back(FocusPane::ClipLibrary);
        }
    } else if (prev == FocusPane::MelodyPianoRoll ||
               prev == FocusPane::MelodyTracker ||
               prev == FocusPane::MelodyEvents) {
        cols.push_back(FocusPane::MelodyPianoRoll);
        cols.push_back(FocusPane::MelodyTracker);
        cols.push_back(FocusPane::MelodyEvents);
    } else {
        return false;
    }
    int cur_col = 0;
    for (int i = 0; i < static_cast<int>(cols.size()); ++i) {
        if (cols[static_cast<size_t>(i)] == prev) {
            cur_col = i;
            break;
        }
    }
    const int next_col = std::clamp(cur_col + (dx > 0 ? 1 : -1),
                                    0,
                                    static_cast<int>(cols.size()) - 1);
    const FocusPane target = cols[static_cast<size_t>(next_col)];
    if (target == prev) {
        return false;
    }
    focusPane(target);
    return true;
}

void TrackTimelineWidget::updateFocusVisuals() {
    if (overview_focus_frame_) {
        overview_focus_frame_->setFocused(active_focus_pane_ == FocusPane::SongOverview);
    }
    if (global_auto_focus_frame_) {
        global_auto_focus_frame_->setFocused(active_focus_pane_ == FocusPane::GlobalAutomation);
    }
    if (track_focus_frame_) {
        track_focus_frame_->setFocused(active_focus_pane_ == FocusPane::TrackTable);
    }
    if (timeline_focus_frame_) {
        timeline_focus_frame_->setFocused(active_focus_pane_ == FocusPane::ClipTimeline);
    }
    if (melody_focus_frame_) {
        const bool mel_focused = (active_focus_pane_ == FocusPane::MelodyPianoRoll ||
                                  active_focus_pane_ == FocusPane::MelodyTracker ||
                                  active_focus_pane_ == FocusPane::MelodyEvents);
        melody_focus_frame_->setFocused(mel_focused);
    }
    if (drawer_focus_frame_) {
        drawer_focus_frame_->setFocused(active_focus_pane_ == FocusPane::ClipLibrary);
    }
}

QWidget* TrackTimelineWidget::activeFocusTargetWidget() const noexcept {
    switch (active_focus_pane_) {
        case FocusPane::SongOverview:
            return overview_focus_frame_;
        case FocusPane::GlobalAutomation:
            return (global_auto_focus_frame_ && global_auto_focus_frame_->isVisible())
                       ? global_auto_focus_frame_
                       : static_cast<FocusBorderFrame*>(overview_focus_frame_);
        case FocusPane::TrackTable:
            return track_focus_frame_;
        case FocusPane::ClipTimeline:
            return timeline_focus_frame_;
        case FocusPane::MelodyPianoRoll:
        case FocusPane::MelodyTracker:
        case FocusPane::MelodyEvents:
            return melody_focus_frame_;
        case FocusPane::ClipLibrary:
            return drawer_focus_frame_;
    }
    return nullptr;
}

QString TrackTimelineWidget::activeFocusPaneLabel() const {
    switch (active_focus_pane_) {
        case FocusPane::SongOverview:
            return QStringLiteral("Tracks — Song Overview");
        case FocusPane::GlobalAutomation:
            return QStringLiteral("Tracks — Global Automation");
        case FocusPane::TrackTable:
            return QStringLiteral("Tracks — Channel Table (Ctrl+1)");
        case FocusPane::ClipTimeline:
            return QStringLiteral("Tracks — Clip Timeline (Ctrl+2)");
        case FocusPane::MelodyPianoRoll:
            return QStringLiteral("Tracks — Melody Piano Roll (Ctrl+3)");
        case FocusPane::MelodyTracker:
            return QStringLiteral("Tracks — Melody Tracker (Ctrl+4)");
        case FocusPane::MelodyEvents:
            return QStringLiteral("Tracks — Melody Events (Ctrl+5)");
        case FocusPane::ClipLibrary:
            return QStringLiteral("Tracks — Clip Library (Ctrl+6)");
    }
    return QStringLiteral("Tracks");
}

bool TrackTimelineWidget::eventFilter(QObject* obj, QEvent* ev) {
    if (destroying_) {
        return false;
    }
    if (ev->type() == QEvent::FocusIn) {
        if (switching_focus_) {
            return false;
        }
        FocusPane next = active_focus_pane_;
        bool matched = false;
        if (obj == song_overview_) {
            next = FocusPane::SongOverview;
            matched = true;
        } else if (global_auto_widget_ && obj == global_auto_widget_->canvasWidget()) {
            next = FocusPane::GlobalAutomation;
            matched = true;
        } else if (obj == track_table_) {
            next = FocusPane::TrackTable;
            matched = true;
        } else if (obj == canvas_) {
            next = FocusPane::ClipTimeline;
            matched = true;
        } else if (melody_piano_roll_ && obj == melody_piano_roll_->canvasWidget()) {
            next = FocusPane::MelodyPianoRoll;
            matched = true;
        } else if (melody_tracker_ && obj == melody_tracker_->canvasWidget()) {
            next = FocusPane::MelodyTracker;
            matched = true;
        } else if (melody_events_ && obj == melody_events_->tableWidget()) {
            next = FocusPane::MelodyEvents;
            matched = true;
        } else if (obj == drawer_list_) {
            next = FocusPane::ClipLibrary;
            matched = true;
        }
        if (matched && next != active_focus_pane_) {
            active_focus_pane_ = next;
            if (next == FocusPane::TrackTable || next == FocusPane::ClipTimeline || next == FocusPane::ClipLibrary) {
                last_middle_pane_ = next;
            } else if (next == FocusPane::MelodyPianoRoll || next == FocusPane::MelodyTracker || next == FocusPane::MelodyEvents) {
                last_melody_pane_ = next;
            }
            updateFocusVisuals();
        }
        return false;
    }

    if (ev->type() == QEvent::Resize && timeline_scroll_ && obj == timeline_scroll_->viewport()) {
        updateCanvasGeometry();
        return false;
    }

    if (ev->type() == QEvent::Wheel) {
        auto* we = static_cast<QWheelEvent*>(ev);
        if ((we->modifiers() & Qt::ControlModifier) != 0 && we->angleDelta().y() != 0) {
            const int delta = (we->angleDelta().y() > 0) ? 1 : -1;
            if ((timeline_scroll_ && obj == timeline_scroll_->viewport()) || obj == canvas_) {
                const int ruler_y = (obj == canvas_ && timeline_scroll_ && timeline_scroll_->verticalScrollBar())
                                        ? timeline_scroll_->verticalScrollBar()->value()
                                        : 0;
                if (we->position().y() < ruler_y + rulerHeightPx()) {
                    setMarkerFontSizePx(marker_font_px_ + delta, true);
                } else {
                    stepZoom(delta, true);
                }
                we->accept();
                return true;
            }
            if (track_table_ && obj == track_table_->viewport()) {
                setTrackTableFontSizePx(track_table_font_px_ + delta, true);
                we->accept();
                return true;
            }
        }
    }

    // Handle click-outside to commit the inline floating Marker editor.
    if (isInlineMarkerEditorVisible() && ev->type() == QEvent::MouseButtonPress) {
        if (auto* w = qobject_cast<QWidget*>(obj)) {
            if (w != marker_inline_frame_ && !marker_inline_frame_->isAncestorOf(w)) {
                closeInlineMarkerEditor(true, false);
            }
        }
    }

    // Handle inline floating Marker editor controls (2-row layout, full keyboard nav, Option E1).
    if (isInlineMarkerEditorVisible() || obj == marker_inline_edit_ ||
        obj == marker_inline_line_check_) {
        int row2_idx = -1;
        if (obj == marker_inline_line_check_) {
            row2_idx = 0;
        } else {
            for (int i = 0; i < static_cast<int>(marker_inline_swatches_.size()); ++i) {
                if (marker_inline_swatches_[static_cast<size_t>(i)] == obj) {
                    row2_idx = 1 + i;
                    break;
                }
            }
        }
        const bool is_inline_edit = (marker_inline_edit_ && obj == marker_inline_edit_);
        if (is_inline_edit || row2_idx >= 0) {
            if (ev->type() == QEvent::FocusIn || ev->type() == QEvent::FocusOut) {
                if (ev->type() == QEvent::FocusIn && row2_idx >= 0) {
                    marker_inline_row2_idx_ = row2_idx;
                }
                updateInlineMarkerEditorVisuals();
                return false;
            }
            if (ev->type() == QEvent::ShortcutOverride) {
                auto* ke = static_cast<QKeyEvent*>(ev);
                const int k = ke->key();
                if (is_inline_edit) {
                    if (k == Qt::Key_Down || k == Qt::Key_Return || k == Qt::Key_Enter ||
                        k == Qt::Key_Escape || k == Qt::Key_Space) {
                        ke->accept();
                        return true;
                    }
                } else {
                    if (k == Qt::Key_Up || k == Qt::Key_Down || k == Qt::Key_Left ||
                        k == Qt::Key_Right || k == Qt::Key_Space || k == Qt::Key_Return ||
                        k == Qt::Key_Enter || k == Qt::Key_Escape) {
                        ke->accept();
                        return true;
                    }
                }
                return false;
            }
            if (ev->type() == QEvent::KeyPress) {
                auto* ke = static_cast<QKeyEvent*>(ev);
                const int k = ke->key();
                if (k == Qt::Key_Return || k == Qt::Key_Enter) {
                    closeInlineMarkerEditor(true, true);
                    ke->accept();
                    return true;
                }
                if (k == Qt::Key_Escape) {
                    closeInlineMarkerEditor(false, true);
                    ke->accept();
                    return true;
                }
                if (is_inline_edit) {
                    if (k == Qt::Key_Down) {
                        if (QWidget* target = inlineMarkerRow2Widget(marker_inline_row2_idx_)) {
                            target->setFocus(Qt::TabFocusReason);
                        }
                        updateInlineMarkerEditorVisuals();
                        ke->accept();
                        return true;
                    }
                    return false;
                }
                // Row 2: [Line checkbox (0), Swatches (1..6)]
                if (k == Qt::Key_Up) {
                    if (marker_inline_edit_) {
                        marker_inline_edit_->setFocus(Qt::BacktabFocusReason);
                    }
                    updateInlineMarkerEditorVisuals();
                    ke->accept();
                    return true;
                }
                if (k == Qt::Key_Left || k == Qt::Key_Right) {
                    const int next_idx = (row2_idx + (k == Qt::Key_Right ? 1 : 6)) % 7;
                    marker_inline_row2_idx_ = next_idx;
                    if (QWidget* target = inlineMarkerRow2Widget(next_idx)) {
                        target->setFocus(Qt::TabFocusReason);
                    }
                    updateInlineMarkerEditorVisuals();
                    ke->accept();
                    return true;
                }
                if (k == Qt::Key_Space) {
                    if (row2_idx == 0 && marker_inline_line_check_) {
                        marker_inline_line_check_->toggle();
                    } else if (row2_idx >= 1 && row2_idx <= static_cast<int>(kMarkerPresetColors.size())) {
                        marker_inline_color_ = kMarkerPresetColors[static_cast<size_t>(row2_idx - 1)];
                        updateInlineMarkerEditorVisuals();
                    }
                    ke->accept();
                    return true;
                }
                return false;
            }
        }
    }
    if (obj == this && ev->type() == QEvent::Hide) {
        hideMarkerSearchPopup();
    }
    // Unified single popup on Marker combo arrow click (prevents native QComboBox popup)
    if (marker_combo_ && obj == marker_combo_ && ev->type() == QEvent::MouseButtonPress) {
        auto* me = static_cast<QMouseEvent*>(ev);
        const bool on_line_edit = marker_combo_->lineEdit() &&
                                  marker_combo_->lineEdit()->geometry().contains(me->position().toPoint());
        if (!on_line_edit) {
            toggleMarkerPopupFromArrow();
            me->accept();
            return true;
        }
    }
    if (marker_combo_ &&
        (obj == marker_combo_ || obj == marker_combo_->lineEdit() || obj == marker_popup_view_)) {
        if (ev->type() == QEvent::ShortcutOverride) {
            auto* ke = static_cast<QKeyEvent*>(ev);
            if (handleMarkerSearchKeyEvent(ke, true)) {
                return true;
            }
        } else if (ev->type() == QEvent::KeyPress) {
            auto* ke = static_cast<QKeyEvent*>(ev);
            if (handleMarkerSearchKeyEvent(ke, false)) {
                return true;
            }
        }
    }
    if (marker_combo_ && obj == marker_combo_->lineEdit()) {
        if (ev->type() == QEvent::MouseButtonPress) {
            if (!marker_search_active_) {
                QWidget* fw = QApplication::focusWidget();
                if (fw && fw != marker_combo_->lineEdit() && fw != marker_combo_) {
                    marker_return_focus_widget_ = fw;
                }
                marker_search_active_ = true;
                marker_has_completion_ = false;
                marker_typed_query_.clear();
                setMarkerSearchFilter(QString());
                selectMarkerPopupRow(0);
                showMarkerSearchPopup();
                marker_combo_->lineEdit()->selectAll();
            }
            // Option C2: if already searching/completed, single-click keeps normal text caret editing (no jump).
            return false;
        }
        if (ev->type() == QEvent::MouseButtonDblClick) {
            // Option C2: double-click on completed search input confirms & jumps.
            if (marker_search_active_ && marker_has_completion_ && marker_proxy_ &&
                marker_proxy_->rowCount() > 0) {
                commitMarkerPopupSelection(marker_popup_active_row_);
                ev->accept();
                return true;
            }
            return false;
        }
        if (ev->type() == QEvent::FocusOut) {
            hideMarkerSearchPopup();
            marker_search_active_ = false;
            marker_has_completion_ = false;
            marker_typed_query_.clear();
            setMarkerSearchFilter(QString());
            syncMarkerComboToCursor();
        }
    }

    if (ev->type() == QEvent::ShortcutOverride || ev->type() == QEvent::KeyPress) {
        if (QApplication::activeModalWidget() != nullptr ||
            QApplication::activePopupWidget() != nullptr) {
            return false;
        }
        const bool is_station_obj =
            (obj == track_table_) || (obj == canvas_) || (obj == drawer_list_) ||
            (melody_piano_roll_ && obj == melody_piano_roll_->canvasWidget()) ||
            (melody_tracker_ && obj == melody_tracker_->canvasWidget()) ||
            (melody_events_ && obj == melody_events_->tableWidget());
        auto* obj_widget = qobject_cast<QWidget*>(obj);
        const bool in_timeline = isVisible() && obj_widget != nullptr &&
                                 (is_station_obj || obj == melody_tabs_ ||
                                  obj_widget == this || isAncestorOf(obj_widget));
        if (!in_timeline) {
            return false;
        }

        auto* ke = static_cast<QKeyEvent*>(ev);
        QWidget* fw = QApplication::focusWidget();
        const bool in_text_input = qobject_cast<QLineEdit*>(fw) != nullptr ||
                                   qobject_cast<QAbstractSpinBox*>(fw) != nullptr;
        const bool editing_table =
            (track_table_ && fw != nullptr && track_table_->viewport()->isAncestorOf(fw)) ||
            (melody_events_ && melody_events_->tableWidget() && fw != nullptr &&
             melody_events_->tableWidget()->viewport()->isAncestorOf(fw));

        // 1b. Global Tracks Loop toggle (L) — zero conflict across all Tracks panes
        if (!editing_table && !in_text_input &&
            !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) &&
            ke->key() == Qt::Key_L) {
            if (ev->type() == QEvent::ShortcutOverride) {
                ke->accept();
                return true;
            }
            if (loop_check_) {
                loop_check_->toggle();
            }
            ke->accept();
            return true;
        }

        // 1c. Rec (Live) toggle (R) — skip when inside Tracker so QWERTY note R (F+1) stays intact
        const bool in_tracker =
            melody_tracker_ &&
            (obj == melody_tracker_ || melody_tracker_->isAncestorOf(qobject_cast<QWidget*>(obj)));
        if (!editing_table && !in_text_input && !in_tracker &&
            !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) &&
            ke->key() == Qt::Key_R) {
            if (ev->type() == QEvent::ShortcutOverride) {
                ke->accept();
                return true;
            }
            if (rec_btn_) {
                rec_btn_->toggle();
            }
            ke->accept();
            return true;
        }

        // 2. Track Table & Clip Library keyboard operations (only when not editing text)
        if (obj == drawer_list_ && !editing_table &&
            !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
            const bool keypad = (ke->modifiers() & Qt::KeypadModifier) != 0;
            const bool is_home = (ke->key() == Qt::Key_Home) || (keypad && ke->key() == Qt::Key_7);
            const bool is_end = (ke->key() == Qt::Key_End) || (keypad && ke->key() == Qt::Key_1);
            if (is_home || is_end) {
                if (ev->type() == QEvent::ShortcutOverride) {
                    ke->accept();
                    return true;
                }
                if (drawer_list_->count() > 0) {
                    const int target = is_home ? 0 : (drawer_list_->count() - 1);
                    drawer_list_->setCurrentRow(target);
                    if (auto* it = drawer_list_->item(target)) {
                        drawer_list_->scrollToItem(it);
                        setHighlightedBlockId(it->data(Qt::UserRole).toString());
                    }
                }
                ke->accept();
                return true;
            }
        }
        if (obj == track_table_ && !editing_table &&
            !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
            const bool keypad = (ke->modifiers() & Qt::KeypadModifier) != 0;
            const bool is_home = (ke->key() == Qt::Key_Home) || (keypad && ke->key() == Qt::Key_7);
            const bool is_end = (ke->key() == Qt::Key_End) || (keypad && ke->key() == Qt::Key_1);
            if (is_home || is_end) {
                if (ev->type() == QEvent::ShortcutOverride) {
                    ke->accept();
                    return true;
                }
                if (track_table_->rowCount() > 0) {
                    const int target_row = is_home ? 0 : (track_table_->rowCount() - 1);
                    const int cur_col = std::clamp(track_table_->currentColumn(), 0, ColCount - 1);
                    track_table_->setCurrentCell(target_row, cur_col);
                    if (auto* it = track_table_->item(target_row, cur_col)) {
                        track_table_->scrollToItem(it);
                    }
                }
                ke->accept();
                return true;
            }
        }
        if (ev->type() == QEvent::KeyPress && obj == track_table_ && !editing_table) {
            const int cur_row = track_table_->currentRow();
            const int cur_col = track_table_->currentColumn();
            if (cur_row >= 0 && cur_row < static_cast<int>(visual_rows_.size())) {
                const auto vr = visual_rows_[static_cast<size_t>(cur_row)];
                switch (ke->key()) {
                    case Qt::Key_Return:
                    case Qt::Key_Enter:
                        activateCellAt(cur_row, cur_col);
                        ke->accept();
                        return true;
                    case Qt::Key_Insert:
                        addSubLaneForChannel(vr.channel);
                        ke->accept();
                        return true;
                    case Qt::Key_Delete:
                    case Qt::Key_Backspace:
                        if (!vr.is_sub_lane && (cur_col == ColVol || cur_col == ColPan)) {
                            const bool is_vol = (cur_col == ColVol);
                            auto before = GlobalAutomationSnapshot::capture(song_);
                            auto after = before;
                            if (is_vol) after.tracks[vr.channel].initial_volume = -1;
                            else after.tracks[vr.channel].initial_pan = -1;
                            pushGlobalAutomationEdit(
                                undo_stack_, song_, std::move(before), std::move(after),
                                is_vol ? QStringLiteral("Clear Track Volume") : QStringLiteral("Clear Track Pan"),
                                [this] {
                                    populateTrackTable();
                                    emit songStructureChanged();
                                });
                            ke->accept();
                            return true;
                        }
                        if (vr.is_sub_lane && ke->key() == Qt::Key_Delete) {
                            removeSubLaneForChannel(vr.channel, vr.lane);
                            ke->accept();
                            return true;
                        }
                        break;
                    case Qt::Key_Plus:
                    case Qt::Key_Equal:
                    case Qt::Key_Minus:
                        if (!vr.is_sub_lane && (cur_col == ColVol || cur_col == ColPan) &&
                            !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
                            const bool is_vol = (cur_col == ColVol);
                            const bool inc = (ke->key() != Qt::Key_Minus);
                            const int step = (ke->modifiers() & Qt::ShiftModifier) ? 1 : 5;
                            const int cur_v = is_vol ? song_.tracks[vr.channel].initial_volume
                                                     : song_.tracks[vr.channel].initial_pan;
                            const int base_v = (cur_v >= 0) ? cur_v : (is_vol ? 100 : 64);
                            const int next_v = std::clamp(base_v + (inc ? step : -step), 0, 127);
                            auto before = GlobalAutomationSnapshot::capture(song_);
                            auto after = before;
                            if (is_vol) after.tracks[vr.channel].initial_volume = static_cast<int8_t>(next_v);
                            else after.tracks[vr.channel].initial_pan = static_cast<int8_t>(next_v);
                            pushGlobalAutomationEdit(
                                undo_stack_, song_, std::move(before), std::move(after),
                                is_vol ? QStringLiteral("Adjust Track Volume") : QStringLiteral("Adjust Track Pan"),
                                [this] {
                                    populateTrackTable();
                                    emit songStructureChanged();
                                });
                            emit trackMixImmediateRequested(
                                static_cast<uint8_t>(vr.channel & 0x0F),
                                is_vol ? uint8_t{7} : uint8_t{10},
                                static_cast<uint8_t>(next_v));
                            ke->accept();
                            return true;
                        }
                        break;
                    case Qt::Key_PageDown:
                        setChannelExpanded(vr.channel, true);
                        ke->accept();
                        return true;
                    case Qt::Key_PageUp:
                        setChannelExpanded(vr.channel, false);
                        ke->accept();
                        return true;
                    case Qt::Key_M:
                        if (!(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
                            toggleMuteAtVisualRow(cur_row);
                            ke->accept();
                            return true;
                        }
                        break;
                    case Qt::Key_S:
                        if (!(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
                            toggleSoloAtVisualRow(cur_row);
                            ke->accept();
                            return true;
                        }
                        break;
                    default:
                        break;
                }
            }
        }
    }

    return QWidget::eventFilter(obj, ev);
}

void TrackTimelineWidget::updateActiveClipForSelectedTrack() {
    if (const auto* cur = song_.findClip(selected_clip_id_)) {
        if (cur->track == selected_track_ && cur->lane == selected_lane_) {
            return;
        }
    }

    const TrackClip* best = nullptr;
    for (const auto& c : song_.clips) {
        if (c.track != selected_track_ || c.lane != selected_lane_) {
            continue;
        }
        const auto* blk = song_.findBlock(c.block_id);
        const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
        const Tick eff = (c.length_ticks > 0) ? c.length_ticks : nat;
        if (playhead_tick_ >= 0 &&
            playhead_tick_ >= c.start_tick &&
            playhead_tick_ < c.start_tick + eff) {
            best = &c;
            break;
        }
        if (!best || c.start_tick < best->start_tick) {
            best = &c;
        }
    }

    if (best) {
        selected_clip_id_ = best->id;
        highlighted_block_id_ = QString::fromStdString(best->block_id);
    } else {
        selected_clip_id_ = 0;
        highlighted_block_id_.clear();
    }
}

void TrackTimelineWidget::onMelodyMaximizeToggled(bool maximized) {
    melody_maximized_ = maximized;
    if (maximized) {
        saved_v_splitter_sizes_ = v_splitter_->sizes();
        if (saved_v_splitter_sizes_.size() == 2) {
            const int sum = saved_v_splitter_sizes_[0] + saved_v_splitter_sizes_[1];
            if (sum > 0) {
                saved_v_splitter_ratio_ = std::clamp(
                    static_cast<double>(saved_v_splitter_sizes_[0]) / static_cast<double>(sum),
                    0.15, 0.85);
            }
        }
        if (overview_focus_frame_) overview_focus_frame_->hide();
        if (global_auto_focus_frame_) global_auto_focus_frame_->hide();
        if (top_bar_widget_) top_bar_widget_->hide();
        if (splitter_) splitter_->hide();
        if (melody_panel_) melody_panel_->show();
    } else {
        if (overview_focus_frame_) overview_focus_frame_->show();
        if (global_auto_focus_frame_) global_auto_focus_frame_->setVisible(isGlobalAutoVisible());
        if (top_bar_widget_) top_bar_widget_->show();
        if (splitter_) splitter_->show();
        const int total_h = v_splitter_ ? v_splitter_->height() : 0;
        if (total_h > 100) {
            const int top_h = static_cast<int>(std::llround(static_cast<double>(total_h) * saved_v_splitter_ratio_));
            const int bot_h = std::max(80, total_h - top_h);
            v_splitter_->setSizes({std::max(80, top_h), bot_h});
        } else if (saved_v_splitter_sizes_.size() == 2 &&
                   saved_v_splitter_sizes_[0] > 0 && saved_v_splitter_sizes_[1] > 0) {
            v_splitter_->setSizes(saved_v_splitter_sizes_);
        } else {
            v_splitter_->setSizes({340, 300});
        }
        QTimer::singleShot(0, this, [this] {
            if (!destroying_) {
                syncLayoutAfterResize();
            }
        });
    }
}

void TrackTimelineWidget::setSnapEnabled(bool enabled) {
    snap_check_->setChecked(enabled);
}

bool TrackTimelineWidget::isSnapEnabled() const noexcept {
    return snap_check_ && snap_check_->isChecked();
}

void TrackTimelineWidget::setSnapGridTicks(Tick ticks) {
    const int idx = snap_combo_->findData(static_cast<qlonglong>(ticks));
    if (idx >= 0) {
        snap_combo_->setCurrentIndex(idx);
    }
}

Tick TrackTimelineWidget::snapGridTicks() const noexcept {
    return snap_combo_ ? snap_combo_->currentData().toLongLong() : kBarTicks;
}

Tick TrackTimelineWidget::snapTick(Tick raw_tick) const noexcept {
    const Tick t = std::max<Tick>(0, raw_tick);
    if (!isSnapEnabled()) {
        return t;
    }
    const Tick g = snapGridTicks();
    if (g <= 1) {
        return t;
    }
    return (t / g) * g;
}

Tick TrackTimelineWidget::snapPositionTick(Tick raw_tick) const noexcept {
    const Tick t = std::max<Tick>(0, raw_tick);
    const Tick g = std::max<Tick>(1, snapGridTicks());
    return ((t + g / 2) / g) * g;
}

double TrackTimelineWidget::pixelsPerTick() const noexcept {
    return custom_pixels_per_tick_;
}

Tick TrackTimelineWidget::timelineTotalTicks() const noexcept {
    const Tick song_len = song_.totalLengthTicks();
    const Tick loop_end = song_.loop_range_enabled ? song_.loop_end_tick : 0;
    const Tick min_ticks = 16 * kBarTicks;
    return std::max({min_ticks, song_len + 4 * kBarTicks, loop_end + 4 * kBarTicks});
}

Tick TrackTimelineWidget::viewportStartTick() const noexcept {
    if (!timeline_scroll_ || custom_pixels_per_tick_ <= 0.0) {
        return 0;
    }
    const int sx = timeline_scroll_->horizontalScrollBar()->value();
    return std::clamp<Tick>(
        static_cast<Tick>(std::llround(static_cast<double>(sx) / custom_pixels_per_tick_)),
        0, timelineTotalTicks());
}

Tick TrackTimelineWidget::viewportEndTick() const noexcept {
    if (!timeline_scroll_ || custom_pixels_per_tick_ <= 0.0) {
        return timelineTotalTicks();
    }
    const int sx = timeline_scroll_->horizontalScrollBar()->value();
    const int vw = std::max(1, timeline_scroll_->viewport()->width());
    return std::clamp<Tick>(
        static_cast<Tick>(std::llround(static_cast<double>(sx + vw) / custom_pixels_per_tick_)),
        viewportStartTick(), timelineTotalTicks());
}

void TrackTimelineWidget::setViewportStartTick(Tick start_tick) {
    if (!timeline_scroll_ || custom_pixels_per_tick_ <= 0.0) {
        return;
    }
    const int sx = static_cast<int>(
        std::llround(static_cast<double>(std::max<Tick>(0, start_tick)) * custom_pixels_per_tick_));
    auto* hbar = timeline_scroll_->horizontalScrollBar();
    hbar->setValue(std::clamp(sx, hbar->minimum(), hbar->maximum()));
    notifyViewportChanged();
}

void TrackTimelineWidget::setViewportTickRange(Tick start_tick, Tick end_tick) {
    if (!timeline_scroll_) {
        return;
    }
    const Tick total = timelineTotalTicks();
    const Tick safe_start = std::clamp<Tick>(start_tick, 0, total);
    const Tick safe_end = std::clamp<Tick>(end_tick, safe_start + kBarTicks, total);
    const Tick span = std::max<Tick>(kBarTicks, safe_end - safe_start);
    const int vw = std::max(120, timeline_scroll_->viewport()->width());
    const double next_ppt = std::clamp(static_cast<double>(vw) / static_cast<double>(span), 0.004, 0.20);

    custom_pixels_per_tick_ = next_ppt;
    const QSize sz = canvas_->sizeHint();
    canvas_->setMinimumSize(sz);
    canvas_->resize(sz);
    canvas_->update();

    const int sx = static_cast<int>(
        std::llround(static_cast<double>(safe_start) * custom_pixels_per_tick_));
    auto* hbar = timeline_scroll_->horizontalScrollBar();
    hbar->setValue(std::clamp(sx, hbar->minimum(), hbar->maximum()));
    notifyViewportChanged();
}

void TrackTimelineWidget::notifyViewportChanged() {
    emit viewportChanged(viewportStartTick(), viewportEndTick(), timelineTotalTicks());
}

void TrackTimelineWidget::syncLayoutAfterResize() {
    if (destroying_) {
        return;
    }
    updateCanvasGeometry();
    notifyViewportChanged();
}

void TrackTimelineWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    notifyViewportChanged();
    QTimer::singleShot(0, this, [this] {
        if (!destroying_) {
            syncLayoutAfterResize();
        }
    });
}

void TrackTimelineWidget::setHighlightedBlockId(const QString& block_id) {
    if (highlighted_block_id_ != block_id) {
        highlighted_block_id_ = block_id;
        canvas_->update();
    }
}

void TrackTimelineWidget::setDrawerVisible(bool visible) {
    drawer_toggle_btn_->setChecked(visible);
    drawer_panel_->setVisible(visible);
}

bool TrackTimelineWidget::isDrawerVisible() const noexcept {
    return drawer_panel_ && drawer_panel_->isVisible();
}

QString TrackTimelineWidget::currentDrawerBlockId() const {
    if (auto* item = drawer_list_->currentItem()) {
        return item->data(Qt::UserRole).toString();
    }
    return {};
}

bool TrackTimelineWidget::isPaintModeActive() const noexcept {
    return paint_btn_ && paint_btn_->isChecked();
}

Tick TrackTimelineWidget::defaultClipLengthForBlock(const QString& block_id) const noexcept {
    if (const MidiBlock* blk = song_.findBlock(block_id.toStdString())) {
        if (blk->length_ticks > 0) return blk->length_ticks;
    }
    return kBarTicks;
}

void TrackTimelineWidget::commitClipsEdit(std::vector<TrackClip> before,
                                          std::vector<TrackClip> after,
                                          const QString& description) {
    pushTimelineClipsEdit(undo_stack_, song_, std::move(before), std::move(after),
                          description, [this] { onUndoRedoApplied(); });
}

void TrackTimelineWidget::commitTracksClipsEdit(std::array<TrackConfig, kNumChannels> before_tracks,
                                                std::vector<TrackClip> before_clips,
                                                std::array<TrackConfig, kNumChannels> after_tracks,
                                                std::vector<TrackClip> after_clips,
                                                const QString& description) {
    pushTimelineTracksClipsEdit(undo_stack_, song_,
                                std::move(before_tracks), std::move(before_clips),
                                std::move(after_tracks), std::move(after_clips),
                                description, [this] { onUndoRedoApplied(); });
}

void TrackTimelineWidget::commitFullEdit(std::vector<TrackClip> before_clips,
                                         std::unordered_map<std::string, MidiBlock> before_blocks,
                                         std::vector<TrackClip> after_clips,
                                         std::unordered_map<std::string, MidiBlock> after_blocks,
                                         const QString& description,
                                         std::vector<std::string> before_order,
                                         std::vector<std::string> after_order) {
    pushTimelineFullEdit(undo_stack_, song_, std::move(before_clips), std::move(before_blocks),
                         std::move(after_clips), std::move(after_blocks),
                         description, [this] { onUndoRedoApplied(); },
                         std::move(before_order), std::move(after_order));
}

Tick TrackTimelineWidget::timelineKbdStepTicks() const noexcept {
    const Tick g = snapGridTicks();
    return (g > 1) ? g : kPPQ;
}

uint64_t TrackTimelineWidget::findClipAtCell(int channel, int lane, Tick tick) const noexcept {
    uint64_t hit = 0;
    for (const auto& c : song_.clips) {
        if (c.track != channel || c.lane != lane) {
            continue;
        }
        const MidiBlock* blk = song_.findBlock(c.block_id);
        const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
        const Tick eff = (c.length_ticks > 0) ? c.length_ticks : nat;
        if (tick >= c.start_tick && tick < c.start_tick + eff) {
            hit = c.id;
        }
    }
    return hit;
}

void TrackTimelineWidget::ensureTimelineCursorVisible() {
    if (!timeline_scroll_) {
        return;
    }
    const double ppt = pixelsPerTick();
    const Tick step = timelineKbdStepTicks();
    const int cx = static_cast<int>(std::llround(static_cast<double>(tl_cursor_tick_) * ppt));
    const int cw = std::max(12, static_cast<int>(std::llround(static_cast<double>(step) * ppt)));
    const int cy = rulerHeightPx() + tl_cursor_vrow_ * track_row_height_;
    timeline_scroll_->ensureVisible(cx + cw / 2, cy + track_row_height_ / 2, std::max(48, cw), track_row_height_ * 2);
}

bool TrackTimelineWidget::hasActiveClip() const noexcept {
    if (selected_clip_id_ == 0) {
        return false;
    }
    const auto* c = song_.findClip(selected_clip_id_);
    return c != nullptr && c->track == selected_track_ && c->lane == selected_lane_;
}

void TrackTimelineWidget::syncActiveClipToCell(int channel, int lane, Tick tick) {
    const int next_tr = std::clamp(channel, 0, kNumChannels - 1);
    const int max_l = std::max(0, static_cast<int>(song_.tracks[static_cast<size_t>(next_tr)].lane_count) - 1);
    const int next_ln = std::clamp(lane, 0, max_l);
    const bool tr_changed = (next_tr != selected_track_ || next_ln != selected_lane_);
    if (rec_dirty_ && tr_changed) {
        finalizeActiveLiveRecording();
    }
    selected_track_ = next_tr;
    selected_lane_ = next_ln;
    if (selected_lane_ > 0 && !channel_expanded_[static_cast<size_t>(selected_track_)]) {
        channel_expanded_[static_cast<size_t>(selected_track_)] = true;
        populateTrackTable();
        updateCanvasGeometry();
    }
    if (tr_changed && track_table_) {
        const int vrow = visualRowFor(selected_track_, selected_lane_);
        const int col = std::clamp(track_table_->currentColumn(), 0, ColCount - 1);
        if (vrow >= 0) {
            const bool prev = updating_;
            updating_ = true;
            QSignalBlocker sb(track_table_);
            track_table_->setCurrentCell(vrow, col);
            updating_ = prev;
        }
    }

    const uint64_t hit_id = findClipAtCell(selected_track_, selected_lane_, std::max<Tick>(0, tick));
    const bool clip_changed = (hit_id != selected_clip_id_);
    selected_clip_id_ = hit_id;
    if (hit_id != 0) {
        if (const auto* c = song_.findClip(hit_id)) {
            highlighted_block_id_ = QString::fromStdString(c->block_id);
        } else {
            highlighted_block_id_.clear();
        }
    } else {
        highlighted_block_id_.clear();
    }

    refreshMelodyEditor();
    if (tr_changed) {
        emit selectedTrackChanged(selected_track_);
    }
    if (clip_changed) {
        emit clipSelected(selected_clip_id_, selected_track_, highlighted_block_id_);
    }
    if (canvas_) {
        canvas_->update();
    }
}

void TrackTimelineWidget::setTimelineCursor(Tick tick, int visual_row) {
    if (visual_rows_.empty()) {
        rebuildVisualRows();
    }
    const int max_vrow = std::max(0, static_cast<int>(visual_rows_.size()) - 1);
    tl_cursor_vrow_ = std::clamp(visual_row, 0, max_vrow);
    const Tick step = timelineKbdStepTicks();
    tl_cursor_tick_ = std::max<Tick>(0, (tick / step) * step);
    const auto vr = visual_rows_[static_cast<size_t>(tl_cursor_vrow_)];
    syncActiveClipToCell(vr.channel, vr.lane, tl_cursor_tick_);
    ensureTimelineCursorVisible();
    syncMarkerComboToCursor();
    if (canvas_) {
        canvas_->update();
    }
}

void TrackTimelineWidget::moveSelectionCursorToSongTick(Tick song_tick) {
    const Tick safe_tick = std::max<Tick>(0, song_tick);
    if (visual_rows_.empty()) {
        rebuildVisualRows();
    }
    int vrow = visualRowFor(selected_track_, selected_lane_);
    if (vrow < 0) {
        vrow = std::clamp(tl_cursor_vrow_, 0, std::max(0, static_cast<int>(visual_rows_.size()) - 1));
    }
    tl_cursor_vrow_ = std::clamp(vrow, 0, std::max(0, static_cast<int>(visual_rows_.size()) - 1));
    const Tick step = timelineKbdStepTicks();
    tl_cursor_tick_ = std::max<Tick>(0, (safe_tick / step) * step);
    const auto vr = visual_rows_[static_cast<size_t>(tl_cursor_vrow_)];
    syncActiveClipToCell(vr.channel, vr.lane, safe_tick);
    ensureTimelineCursorVisible();
    syncMarkerComboToCursor();

    if (const auto* c = song_.findClip(selected_clip_id_);
        c && c->track == selected_track_ && c->lane == selected_lane_) {
        const MidiBlock* blk = song_.findBlock(c->block_id);
        const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
        const Tick eff = (c->length_ticks > 0) ? c->length_ticks : nat;
        const Tick local_tick = (safe_tick >= c->start_tick && safe_tick < c->start_tick + eff)
                                    ? ((safe_tick - c->start_tick) % nat)
                                    : 0;
        if (melody_piano_roll_) {
            melody_piano_roll_->setKeyboardCursor(local_tick, melody_piano_roll_->cursorPitch());
        }
        if (melody_tracker_) {
            melody_tracker_->setCursorFromTick(local_tick);
        }
        if (melody_events_) {
            melody_events_->setCursorFromTick(local_tick);
        }
    }
}

void TrackTimelineWidget::clearTimelineRangeSelection() {
    if (!tl_has_range_sel_) {
        return;
    }
    tl_has_range_sel_ = false;
    if (canvas_) {
        canvas_->update();
    }
}

void TrackTimelineWidget::setTimelineRangeSelection(Tick anchor_tick, int anchor_vrow,
                                                    Tick cursor_tick, int cursor_vrow) {
    if (visual_rows_.empty()) {
        rebuildVisualRows();
    }
    const int max_vr = std::max(0, static_cast<int>(visual_rows_.size()) - 1);
    tl_sel_anchor_tick_ = std::max<Tick>(0, snapTick(anchor_tick));
    tl_sel_anchor_vrow_ = std::clamp(anchor_vrow, 0, max_vr);
    tl_cursor_tick_ = std::max<Tick>(0, snapTick(cursor_tick));
    tl_cursor_vrow_ = std::clamp(cursor_vrow, 0, max_vr);
    tl_has_range_sel_ = true;
    ensureTimelineCursorVisible();
    if (canvas_) {
        canvas_->update();
    }
}

bool TrackTimelineWidget::timelineRangeBounds(Tick& lo_tick, Tick& hi_tick_excl,
                                              int& lo_vrow, int& hi_vrow) const noexcept {
    if (!tl_has_range_sel_) {
        return false;
    }
    const Tick step = timelineKbdStepTicks();
    lo_tick = std::min(tl_sel_anchor_tick_, tl_cursor_tick_);
    hi_tick_excl = std::max(tl_sel_anchor_tick_, tl_cursor_tick_) + step;
    lo_vrow = std::min(tl_sel_anchor_vrow_, tl_cursor_vrow_);
    hi_vrow = std::max(tl_sel_anchor_vrow_, tl_cursor_vrow_);
    return true;
}

std::vector<uint64_t> TrackTimelineWidget::findClipsInTimelineRange() const {
    std::vector<uint64_t> out;
    Tick lo_t = 0;
    Tick hi_t = 0;
    int lo_vr = 0;
    int hi_vr = 0;
    if (!timelineRangeBounds(lo_t, hi_t, lo_vr, hi_vr)) {
        return out;
    }
    for (const auto& c : song_.clips) {
        const int vr = visualRowFor(c.track, c.lane);
        if (vr < lo_vr || vr > hi_vr) {
            continue;
        }
        const MidiBlock* blk = song_.findBlock(c.block_id);
        const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
        const Tick eff = (c.length_ticks > 0) ? c.length_ticks : nat;
        const Tick c_end = c.start_tick + std::max<Tick>(1, eff);
        if (c.start_tick < hi_t && c_end > lo_t) {
            out.push_back(c.id);
        }
    }
    return out;
}

bool TrackTimelineWidget::isClipInLockedMove(uint64_t id) const noexcept {
    return std::find(tl_move_clip_ids_.begin(), tl_move_clip_ids_.end(), id) !=
           tl_move_clip_ids_.end();
}

void TrackTimelineWidget::commitTimelineClipMove() {
    if (tl_kbd_mode_ != TimelineKbdMode::ClipMove) {
        return;
    }
    const bool dirty = tl_move_dirty_;
    const bool multi = tl_move_clip_ids_.size() > 1;
    tl_kbd_mode_ = TimelineKbdMode::Navigate;
    tl_move_dirty_ = false;
    tl_move_clip_ids_.clear();
    tl_has_range_sel_ = false;
    if (dirty) {
        const auto after_clips = song_.clips;
        song_.clips = tl_move_before_clips_;
        commitClipsEdit(std::move(tl_move_before_clips_), after_clips,
                        multi ? QStringLiteral("Move Clips") : QStringLiteral("Move Clip"));
    }
    tl_move_before_clips_.clear();
    if (canvas_) {
        canvas_->update();
    }
}

void TrackTimelineWidget::cancelTimelineClipMove() {
    if (tl_kbd_mode_ != TimelineKbdMode::ClipMove) {
        return;
    }
    const bool dirty = tl_move_dirty_;
    tl_kbd_mode_ = TimelineKbdMode::Navigate;
    tl_move_dirty_ = false;
    tl_move_clip_ids_.clear();
    tl_has_range_sel_ = false;
    if (dirty) {
        song_.clips = std::move(tl_move_before_clips_);
        if (const auto* c = song_.findClip(selected_clip_id_)) {
            tl_cursor_tick_ = c->start_tick;
            const int vr = visualRowFor(c->track, c->lane);
            if (vr >= 0) {
                tl_cursor_vrow_ = vr;
            }
            selectTrack(c->track, c->lane);
        }
        updateCanvasGeometry();
    }
    tl_move_before_clips_.clear();
    if (canvas_) {
        canvas_->update();
    }
}

bool TrackTimelineWidget::placeBlockIdAtCell(const QString& block_id,
                                             int channel,
                                             int lane,
                                             Tick start_tick,
                                             bool overwrite_covered) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return false;
    }
    const uint8_t tr = static_cast<uint8_t>(std::clamp(channel, 0, kNumChannels - 1));
    const uint8_t ln = static_cast<uint8_t>(std::clamp(lane, 0, static_cast<int>(kMaxLanesPerTrack - 1)));
    const Tick st = std::max<Tick>(0, start_tick);

    auto before = song_.clips;
    if (overwrite_covered) {
        const uint64_t existing_id = findClipAtCell(tr, ln, st);
        if (existing_id != 0) {
            song_.removeClip(existing_id);
        }
    }
    // Natural length (length_ticks = 0) so resizing the block stays synced live.
    const uint64_t new_id = song_.addClip(tr, block_id.toStdString(), st, 0, ln);
    selected_clip_id_ = new_id;
    selected_track_ = tr;
    selected_lane_ = ln;
    if (ln > 0) {
        channel_expanded_[tr] = true;
    }
    highlighted_block_id_ = block_id;

    auto after = song_.clips;
    song_.clips = before;
    commitClipsEdit(std::move(before), std::move(after),
                    QStringLiteral("Place Clip %1").arg(block_id));
    emit clipSelected(new_id, tr, block_id);
    return true;
}

bool TrackTimelineWidget::handleTimelineKeyInput(int qt_key, Qt::KeyboardModifiers modifiers) {
    const bool ctrl = (modifiers & Qt::ControlModifier) != 0;
    const bool alt = (modifiers & Qt::AltModifier) != 0;
    if (ctrl || alt) {
        return false;
    }
    if (visual_rows_.empty()) {
        rebuildVisualRows();
    }
    if (visual_rows_.empty()) {
        return false;
    }
    tl_cursor_vrow_ = std::clamp(tl_cursor_vrow_, 0, static_cast<int>(visual_rows_.size()) - 1);
    const auto vr = visual_rows_[static_cast<size_t>(tl_cursor_vrow_)];
    const Tick step = timelineKbdStepTicks();

    const bool keypad = (modifiers & Qt::KeypadModifier) != 0;
    const bool shift = (modifiers & Qt::ShiftModifier) != 0;
    const bool is_top_digit = !keypad && (qt_key >= Qt::Key_0 && qt_key <= Qt::Key_9);
    const int top_digit = is_top_digit ? (qt_key - Qt::Key_0) : -1;
    const bool is_enter = (qt_key == Qt::Key_Return || qt_key == Qt::Key_Enter);
    const bool is_ins = (qt_key == Qt::Key_Insert) || (qt_key == Qt::Key_0 && keypad);
    const bool is_del_key = (qt_key == Qt::Key_Delete) || (qt_key == Qt::Key_Period && keypad);
    const bool is_backspace = (qt_key == Qt::Key_Backspace);
    const bool is_plus = (qt_key == Qt::Key_Plus) || (qt_key == Qt::Key_Equal);
    const bool is_minus = (qt_key == Qt::Key_Minus);
    const bool nav_up = (qt_key == Qt::Key_Up) || (keypad && qt_key == Qt::Key_8);
    const bool nav_dn = (qt_key == Qt::Key_Down) || (keypad && qt_key == Qt::Key_2);
    const bool nav_lt = (qt_key == Qt::Key_Left) || (keypad && qt_key == Qt::Key_4);
    const bool nav_rt = (qt_key == Qt::Key_Right) || (keypad && qt_key == Qt::Key_6);

    // -----------------------------------------------------------------------
    // Mode 1: NumericInput (multi-digit 1-based Block/Melody ID entry)
    // -----------------------------------------------------------------------
    if (tl_kbd_mode_ == TimelineKbdMode::NumericInput) {
        if (is_top_digit) {
            if (tl_num_buf_.size() < 4) {
                tl_num_buf_.append(QLatin1Char('0' + top_digit));
                if (canvas_) canvas_->update();
            }
            return true;
        }
        if (qt_key == Qt::Key_Backspace) {
            if (!tl_num_buf_.isEmpty()) {
                tl_num_buf_.chop(1);
            }
            if (tl_num_buf_.isEmpty()) {
                tl_kbd_mode_ = TimelineKbdMode::Navigate;
            }
            if (canvas_) canvas_->update();
            return true;
        }
        if (qt_key == Qt::Key_Escape) {
            tl_num_buf_.clear();
            tl_kbd_mode_ = TimelineKbdMode::Navigate;
            if (canvas_) canvas_->update();
            return true;
        }
        if (is_enter) {
            const QString buf = tl_num_buf_;
            tl_num_buf_.clear();
            tl_kbd_mode_ = TimelineKbdMode::Navigate;
            if (!buf.isEmpty()) {
                bool ok = false;
                const int disp_id = buf.toInt(&ok);
                if (ok && disp_id == 0) {
                    createNewMelodyClipAtCursor(vr.channel, vr.lane, tl_cursor_tick_, true);
                } else if (ok && disp_id >= 1) {
                    const std::string bid = song_.blockIdForDisplayId(disp_id);
                    if (!bid.empty()) {
                        placeBlockIdAtCell(QString::fromStdString(bid),
                                           vr.channel, vr.lane, tl_cursor_tick_, true);
                    }
                }
            }
            if (canvas_) canvas_->update();
            return true;
        }
        return false;
    }

    // -----------------------------------------------------------------------
    // Mode 2: ClipMove (move locked clip(s) via arrows or Keypad 8/2/4/6)
    // -----------------------------------------------------------------------
    if (tl_kbd_mode_ == TimelineKbdMode::ClipMove) {
        tl_move_clip_ids_.erase(
            std::remove_if(tl_move_clip_ids_.begin(), tl_move_clip_ids_.end(),
                           [this](uint64_t id) { return song_.findClip(id) == nullptr; }),
            tl_move_clip_ids_.end());
        if (tl_move_clip_ids_.empty()) {
            tl_kbd_mode_ = TimelineKbdMode::Navigate;
            tl_move_dirty_ = false;
            tl_has_range_sel_ = false;
            tl_move_before_clips_.clear();
            if (canvas_) canvas_->update();
            return true;
        }
        if (is_enter) {
            commitTimelineClipMove();
            return true;
        }
        if (qt_key == Qt::Key_Escape) {
            cancelTimelineClipMove();
            return true;
        }
        if (!ctrl && !alt && qt_key == Qt::Key_C) {
            cloneTargetClipsUnique();
            return true;
        }
        if (is_backspace) {
            const bool multi = tl_move_clip_ids_.size() > 1;
            const auto to_remove = tl_move_clip_ids_;
            for (uint64_t id : to_remove) {
                song_.removeClip(id);
            }
            const auto after_clips = song_.clips;
            auto before_clips = std::move(tl_move_before_clips_);
            tl_kbd_mode_ = TimelineKbdMode::Navigate;
            tl_move_dirty_ = false;
            tl_move_clip_ids_.clear();
            tl_has_range_sel_ = false;
            selected_clip_id_ = 0;
            song_.clips = before_clips;
            commitClipsEdit(std::move(before_clips), after_clips,
                            multi ? QStringLiteral("Delete Selected Clips")
                                  : QStringLiteral("Delete Clip"));
            return true;
        }
        if (is_ins) {
            bool changed = false;
            for (uint64_t id : tl_move_clip_ids_) {
                if (auto* c = song_.findClip(id)) {
                    const MidiBlock* blk = song_.findBlock(c->block_id);
                    const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
                    const Tick cur_len = (c->length_ticks > 0) ? c->length_ticks : nat;
                    if (cur_len < nat) {
                        const Tick new_len = std::min<Tick>(nat, cur_len + step);
                        c->length_ticks = (new_len >= nat) ? 0 : new_len;
                        changed = true;
                    }
                }
            }
            if (changed) {
                tl_move_dirty_ = true;
                if (canvas_) canvas_->update();
            }
            return true;
        }
        if (is_del_key) {
            bool changed = false;
            for (uint64_t id : tl_move_clip_ids_) {
                if (auto* c = song_.findClip(id)) {
                    const MidiBlock* blk = song_.findBlock(c->block_id);
                    const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
                    const Tick cur_len = (c->length_ticks > 0) ? c->length_ticks : nat;
                    const Tick min_len = std::min<Tick>(kBarTicks, nat);
                    const Tick new_len = std::max<Tick>(min_len, cur_len - step);
                    if (new_len != cur_len) {
                        c->length_ticks = (new_len >= nat) ? 0 : new_len;
                        changed = true;
                    }
                }
            }
            if (changed) {
                tl_move_dirty_ = true;
                if (canvas_) canvas_->update();
            }
            return true;
        }
        if (nav_up || nav_dn) {
            const int max_vrow = static_cast<int>(visual_rows_.size()) - 1;
            int min_vr = max_vrow;
            int max_vr = 0;
            for (uint64_t id : tl_move_clip_ids_) {
                if (const auto* c = song_.findClip(id)) {
                    const int cvr = visualRowFor(c->track, c->lane);
                    if (cvr >= 0) {
                        min_vr = std::min(min_vr, cvr);
                        max_vr = std::max(max_vr, cvr);
                    }
                }
            }
            const int req = nav_dn ? 1 : -1;
            if (min_vr + req >= 0 && max_vr + req <= max_vrow) {
                for (uint64_t id : tl_move_clip_ids_) {
                    if (auto* c = song_.findClip(id)) {
                        const int cvr = visualRowFor(c->track, c->lane);
                        if (cvr >= 0) {
                            const auto nvr = visual_rows_[static_cast<size_t>(cvr + req)];
                            c->track = nvr.channel;
                            c->lane = nvr.lane;
                        }
                    }
                }
                tl_cursor_vrow_ = std::clamp(tl_cursor_vrow_ + req, 0, max_vrow);
                if (tl_has_range_sel_) {
                    tl_sel_anchor_vrow_ = std::clamp(tl_sel_anchor_vrow_ + req, 0, max_vrow);
                }
                tl_move_dirty_ = true;
                const auto cur_vr = visual_rows_[static_cast<size_t>(tl_cursor_vrow_)];
                selectTrack(cur_vr.channel, cur_vr.lane);
                ensureTimelineCursorVisible();
                if (canvas_) canvas_->update();
            }
            return true;
        }
        if (nav_lt || nav_rt) {
            Tick min_t = std::numeric_limits<Tick>::max();
            for (uint64_t id : tl_move_clip_ids_) {
                if (const auto* c = song_.findClip(id)) {
                    min_t = std::min(min_t, c->start_tick);
                }
            }
            const Tick req = nav_rt ? step : -step;
            const Tick delta = (req < 0) ? std::max<Tick>(req, -min_t) : req;
            if (delta != 0) {
                for (uint64_t id : tl_move_clip_ids_) {
                    if (auto* c = song_.findClip(id)) {
                        c->start_tick = std::max<Tick>(0, c->start_tick + delta);
                    }
                }
                tl_cursor_tick_ = std::max<Tick>(0, tl_cursor_tick_ + delta);
                if (tl_has_range_sel_) {
                    tl_sel_anchor_tick_ = std::max<Tick>(0, tl_sel_anchor_tick_ + delta);
                }
                tl_move_dirty_ = true;
                ensureTimelineCursorVisible();
                if (canvas_) canvas_->update();
            }
            return true;
        }
        return false;
    }

    // -----------------------------------------------------------------------
    // Mode 3: Navigate / RangeSelect / Scheme K1 Bar Ruler Control Box
    // -----------------------------------------------------------------------
    const bool is_home = (qt_key == Qt::Key_Home) || (keypad && qt_key == Qt::Key_7);
    const bool is_end = (qt_key == Qt::Key_End) || (keypad && qt_key == Qt::Key_1);
    const int max_vrow = static_cast<int>(visual_rows_.size()) - 1;

    if (tl_cursor_on_ruler_) {
        if (nav_dn && !shift) {
            tl_cursor_on_ruler_ = false;
            tl_cursor_vrow_ = 0;
            tl_has_range_sel_ = false;
            setTimelineCursor(tl_cursor_tick_, 0);
            return true;
        }
        if (nav_lt || nav_rt || is_home || is_end) {
            Tick next_tick = tl_cursor_tick_;
            if (nav_lt) {
                next_tick = std::max<Tick>(0, tl_cursor_tick_ - step);
            } else if (nav_rt) {
                next_tick = tl_cursor_tick_ + step;
            } else if (is_home) {
                next_tick = 0;
            } else if (is_end) {
                const Tick total = song_.totalLengthTicks();
                next_tick = (total > step) ? ((total - 1) / step) * step : 0;
            }
            if (shift) {
                if (!tl_has_range_sel_) {
                    tl_sel_anchor_tick_ = tl_cursor_tick_;
                    tl_has_range_sel_ = true;
                }
                tl_sel_anchor_vrow_ = 0;
                tl_cursor_vrow_ = max_vrow;
                tl_cursor_tick_ = next_tick;
            } else {
                tl_has_range_sel_ = false;
                tl_cursor_tick_ = next_tick;
            }
            ensureTimelineCursorVisible();
            syncMarkerComboToCursor();
            if (canvas_) canvas_->update();
            return true;
        }
        if (qt_key == Qt::Key_Escape) {
            if (tl_has_range_sel_) {
                clearTimelineRangeSelection();
                return true;
            }
            return false;
        }
        if (qt_key == Qt::Key_V) {
            toggleVerticalLineProgrammatic(tl_cursor_tick_);
            return true;
        }
        if (qt_key == Qt::Key_L) {
            if (loop_check_) loop_check_->toggle();
            return true;
        }
        if (qt_key == Qt::Key_R) {
            if (rec_btn_) rec_btn_->toggle();
            return true;
        }
        if (qt_key == Qt::Key_C) {
            if (tl_has_range_sel_) {
                cloneTargetClipsUnique();
            }
            return true;
        }
        if (is_del_key || is_backspace) {
            if (tl_has_range_sel_) {
                const auto ids = findClipsInTimelineRange();
                tl_has_range_sel_ = false;
                if (!ids.empty()) {
                    auto before = song_.clips;
                    for (uint64_t id : ids) {
                        song_.removeClip(id);
                        if (selected_clip_id_ == id) selected_clip_id_ = 0;
                    }
                    auto after = song_.clips;
                    song_.clips = before;
                    commitClipsEdit(std::move(before), std::move(after),
                                    ids.size() > 1 ? QStringLiteral("Delete Selected Clips")
                                                   : QStringLiteral("Delete Clip"));
                } else if (canvas_) {
                    canvas_->update();
                }
            } else {
                removeMarkerAtTickProgrammatic(tl_cursor_tick_);
            }
            return true;
        }
        if (is_enter) {
            if (tl_has_range_sel_) {
                auto ids = findClipsInTimelineRange();
                if (!ids.empty()) {
                    tl_cursor_on_ruler_ = false;
                    tl_move_before_clips_ = song_.clips;
                    tl_move_clip_ids_ = std::move(ids);
                    tl_move_dirty_ = false;
                    tl_kbd_mode_ = TimelineKbdMode::ClipMove;
                    selected_clip_id_ = tl_move_clip_ids_.front();
                    if (canvas_) canvas_->update();
                }
                return true;
            }
            openInlineMarkerEditor(tl_cursor_tick_);
            return true;
        }
        return false;
    }

    if (nav_up && !shift && tl_cursor_vrow_ == 0) {
        tl_cursor_on_ruler_ = true;
        tl_has_range_sel_ = false;
        ensureTimelineCursorVisible();
        syncMarkerComboToCursor();
        if (canvas_) canvas_->update();
        return true;
    }

    if (nav_up || nav_dn || nav_lt || nav_rt || is_home || is_end) {
        Tick next_tick = tl_cursor_tick_;
        int next_vrow = tl_cursor_vrow_;
        if (nav_up) {
            next_vrow = tl_cursor_vrow_ - 1;
        } else if (nav_dn) {
            next_vrow = tl_cursor_vrow_ + 1;
        } else if (nav_lt) {
            next_tick = std::max<Tick>(0, tl_cursor_tick_ - step);
        } else if (nav_rt) {
            next_tick = tl_cursor_tick_ + step;
        } else if (is_home) {
            next_tick = 0;
        } else if (is_end) {
            const Tick total = song_.totalLengthTicks();
            next_tick = (total > step) ? ((total - 1) / step) * step : 0;
        }
        next_vrow = std::clamp(next_vrow, 0, max_vrow);
        if (shift) {
            if (!tl_has_range_sel_) {
                tl_sel_anchor_tick_ = tl_cursor_tick_;
                tl_sel_anchor_vrow_ = tl_cursor_vrow_;
                tl_has_range_sel_ = true;
            }
            tl_cursor_tick_ = next_tick;
            tl_cursor_vrow_ = next_vrow;
            const auto nvr = visual_rows_[static_cast<size_t>(next_vrow)];
            syncActiveClipToCell(nvr.channel, nvr.lane, next_tick);
            ensureTimelineCursorVisible();
            syncMarkerComboToCursor();
            if (canvas_) canvas_->update();
        } else {
            tl_has_range_sel_ = false;
            setTimelineCursor(next_tick, next_vrow);
        }
        return true;
    }

    if (qt_key == Qt::Key_Escape) {
        if (tl_has_range_sel_) {
            clearTimelineRangeSelection();
            return true;
        }
        return false;
    }

    if (is_plus) {
        stepDrawerSelection(1);
        return true;
    }
    if (is_minus) {
        stepDrawerSelection(-1);
        return true;
    }
    if (!ctrl && !alt && qt_key == Qt::Key_M) {
        toggleMuteAtVisualRow(tl_cursor_vrow_);
        return true;
    }
    if (!ctrl && !alt && qt_key == Qt::Key_S) {
        toggleSoloAtVisualRow(tl_cursor_vrow_);
        return true;
    }
    if (!ctrl && !alt && qt_key == Qt::Key_C) {
        cloneTargetClipsUnique();
        return true;
    }
    if (!ctrl && !alt && qt_key == Qt::Key_L) {
        if (loop_check_) {
            loop_check_->toggle();
        }
        return true;
    }
    if (!ctrl && !alt && qt_key == Qt::Key_R) {
        if (rec_btn_) {
            rec_btn_->toggle();
        }
        return true;
    }

    if (is_top_digit) {
        tl_has_range_sel_ = false;
        if (top_digit == 0) {
            createNewMelodyClipAtCursor(vr.channel, vr.lane, tl_cursor_tick_, true);
        } else {
            tl_kbd_mode_ = TimelineKbdMode::NumericInput;
            tl_num_buf_ = QString::number(top_digit);
            if (canvas_) canvas_->update();
        }
        return true;
    }

    if (is_ins) {
        tl_has_range_sel_ = false;
        const QString bid = currentDrawerBlockId();
        if (!bid.isEmpty()) {
            placeBlockIdAtCell(bid, vr.channel, vr.lane, tl_cursor_tick_, true);
        }
        return true;
    }

    if (is_del_key || is_backspace) {
        if (tl_has_range_sel_) {
            const auto ids = findClipsInTimelineRange();
            tl_has_range_sel_ = false;
            if (!ids.empty()) {
                auto before = song_.clips;
                for (uint64_t id : ids) {
                    song_.removeClip(id);
                    if (selected_clip_id_ == id) {
                        selected_clip_id_ = 0;
                    }
                }
                auto after = song_.clips;
                song_.clips = before;
                commitClipsEdit(std::move(before), std::move(after),
                                ids.size() > 1 ? QStringLiteral("Delete Selected Clips")
                                               : QStringLiteral("Delete Clip"));
            } else if (canvas_) {
                canvas_->update();
            }
            return true;
        }
        const uint64_t hit_id = findClipAtCell(vr.channel, vr.lane, tl_cursor_tick_);
        if (hit_id != 0) {
            selected_clip_id_ = hit_id;
            deleteSelectedClip();
        } else {
            deleteSelectedClip();
        }
        return true;
    }

    if (is_enter) {
        if (tl_has_range_sel_) {
            auto ids = findClipsInTimelineRange();
            if (!ids.empty()) {
                tl_move_before_clips_ = song_.clips;
                tl_move_clip_ids_ = std::move(ids);
                tl_move_dirty_ = false;
                tl_kbd_mode_ = TimelineKbdMode::ClipMove;
                selected_clip_id_ = tl_move_clip_ids_.front();
                if (canvas_) canvas_->update();
            }
            return true;
        }
        const uint64_t hit_id = findClipAtCell(vr.channel, vr.lane, tl_cursor_tick_);
        if (hit_id != 0) {
            if (const auto* clip = song_.findClip(hit_id)) {
                tl_move_before_clips_ = song_.clips;
                tl_move_clip_ids_ = {hit_id};
                tl_move_dirty_ = false;
                tl_kbd_mode_ = TimelineKbdMode::ClipMove;
                tl_cursor_tick_ = clip->start_tick;
                selectClip(hit_id);
                if (canvas_) canvas_->update();
            }
        } else {
            tl_kbd_mode_ = TimelineKbdMode::NumericInput;
            tl_num_buf_.clear();
            if (canvas_) canvas_->update();
        }
        return true;
    }

    return false;
}

void TrackTimelineWidget::onUndoRedoApplied() {
    if (tl_kbd_mode_ != TimelineKbdMode::ClipMove) {
        tl_has_range_sel_ = false;
        tl_move_clip_ids_.clear();
    }
    if (selected_clip_id_ != 0 && !song_.findClip(selected_clip_id_)) {
        selected_clip_id_ = 0;
    }
    if (const auto* c = song_.findClip(selected_clip_id_)) {
        highlighted_block_id_ = QString::fromStdString(c->block_id);
        selected_track_ = c->track;
        selected_lane_ = c->lane;
    }
    const int max_lane = std::max(0, static_cast<int>(song_.tracks[std::clamp(selected_track_, 0, kNumChannels - 1)].lane_count) - 1);
    selected_lane_ = std::clamp(selected_lane_, 0, max_lane);
    if (selected_lane_ > 0) {
        channel_expanded_[static_cast<size_t>(selected_track_)] = true;
    }
    populateTrackTable();
    populateDrawerList();
    refreshMarkerCombo();
    updateActiveClipForSelectedTrack();
    refreshMelodyEditor();
    updateCanvasGeometry();
    emit songStructureChanged();
    if (on_edited_) {
        on_edited_();
    }
}

uint64_t TrackTimelineWidget::addClipProgrammatic(int track,
                                                  const QString& block_id,
                                                  Tick start_tick,
                                                  Tick length_ticks,
                                                  int lane) {
    if (block_id.isEmpty() || !song_.findBlock(block_id.toStdString())) {
        return 0;
    }
    auto before = song_.clips;
    const uint8_t tr = static_cast<uint8_t>(std::clamp(track, 0, kNumChannels - 1));
    const uint8_t ln = static_cast<uint8_t>(std::clamp(lane, 0, static_cast<int>(kMaxLanesPerTrack - 1)));
    const uint64_t new_id = song_.addClip(tr, block_id.toStdString(), std::max<Tick>(0, start_tick),
                                          std::max<Tick>(0, length_ticks), ln);
    selected_clip_id_ = new_id;
    selected_track_ = tr;
    selected_lane_ = ln;
    if (ln > 0) {
        channel_expanded_[tr] = true;
    }
    highlighted_block_id_ = block_id;
    auto after = song_.clips;
    song_.clips = before;  // undo command's redo() applies 'after'
    commitClipsEdit(std::move(before), std::move(after), QStringLiteral("Add Clip %1").arg(block_id));
    emit clipSelected(new_id, tr, block_id);
    return new_id;
}

uint64_t TrackTimelineWidget::createNewBlockClipOnSelectedTrack(Tick start_tick) {
    auto before_clips = song_.clips;
    auto before_blocks = song_.blocks;
    auto before_order = song_.block_order;

    const std::string bid = song_.generateUniqueBlockId("B");
    auto& blk = song_.createBlock(bid, "Block " + bid,
                                  static_cast<uint8_t>(selected_track_),
                                  kBarTicks, 4);
    blk.addNote(0, kBarTicks - 40, (selected_track_ == 9) ? 36 : 60, 96);

    const Tick st = (start_tick >= 0) ? start_tick : snapTick(std::max<Tick>(0, playhead_tick_));
    const uint64_t new_id = song_.addClip(static_cast<uint8_t>(selected_track_), bid, st, 0,
                                          static_cast<uint8_t>(selected_lane_));
    selected_clip_id_ = new_id;
    highlighted_block_id_ = QString::fromStdString(bid);

    auto after_clips = song_.clips;
    auto after_blocks = song_.blocks;
    auto after_order = song_.block_order;
    song_.clips = before_clips;
    song_.blocks = before_blocks;
    song_.block_order = before_order;
    commitFullEdit(std::move(before_clips), std::move(before_blocks),
                   std::move(after_clips), std::move(after_blocks),
                   QStringLiteral("New Block Clip %1").arg(QString::fromStdString(bid)),
                   std::move(before_order), std::move(after_order));
    emit clipSelected(new_id, selected_track_, highlighted_block_id_);
    return new_id;
}

bool TrackTimelineWidget::moveResizeClipProgrammatic(uint64_t clip_id,
                                                     int new_track,
                                                     Tick new_start_tick,
                                                     Tick new_length_ticks,
                                                     int new_lane) {
    if (!song_.findClip(clip_id)) return false;
    auto before = song_.clips;
    song_.moveResizeClip(clip_id,
                         static_cast<uint8_t>(std::clamp(new_track, 0, kNumChannels - 1)),
                         std::max<Tick>(0, new_start_tick),
                         std::max<Tick>(0, new_length_ticks),
                         new_lane);
    auto after = song_.clips;
    song_.clips = before;
    commitClipsEdit(std::move(before), std::move(after), QStringLiteral("Move/Resize Clip"));
    return true;
}

QString TrackTimelineWidget::cloneClipsUniqueInternal(const std::vector<uint64_t>& target_clip_ids,
                                                       int* out_updated_count) {
    if (out_updated_count) {
        *out_updated_count = 0;
    }
    if (target_clip_ids.empty()) {
        return {};
    }
    auto before_clips = song_.clips;
    auto before_blocks = song_.blocks;
    auto before_order = song_.block_order;

    std::unordered_map<std::string, std::string> block_map;
    std::vector<uint64_t> seen_clips;
    QString first_new_qid;
    uint64_t first_cid = 0;
    int updated_count = 0;

    for (uint64_t cid : target_clip_ids) {
        if (std::find(seen_clips.begin(), seen_clips.end(), cid) != seen_clips.end()) {
            continue;
        }
        seen_clips.push_back(cid);
        TrackClip* c = song_.findClip(cid);
        if (!c || !song_.findBlock(c->block_id)) {
            continue;
        }
        const std::string old_bid = c->block_id;
        auto it = block_map.find(old_bid);
        if (it == block_map.end()) {
            const std::string new_bid = song_.generateUniqueBlockId(old_bid + "_");
            if (!song_.cloneBlockUnique(old_bid, new_bid)) {
                continue;
            }
            it = block_map.emplace(old_bid, new_bid).first;
        }
        c->block_id = it->second;
        if (first_new_qid.isEmpty()) {
            first_new_qid = QString::fromStdString(c->block_id);
            first_cid = cid;
        }
        ++updated_count;
    }

    if (updated_count == 0) {
        song_.clips = std::move(before_clips);
        song_.blocks = std::move(before_blocks);
        song_.block_order = std::move(before_order);
        return {};
    }

    selected_clip_id_ = first_cid;
    highlighted_block_id_ = first_new_qid;

    auto after_clips = song_.clips;
    auto after_blocks = song_.blocks;
    auto after_order = song_.block_order;
    song_.clips = before_clips;
    song_.blocks = before_blocks;
    song_.block_order = before_order;
    const QString desc = (updated_count == 1)
                             ? QStringLiteral("Clone Unique %1").arg(first_new_qid)
                             : QStringLiteral("Clone Unique (%1 clips, %2 blocks)")
                                   .arg(updated_count)
                                   .arg(block_map.size());
    commitFullEdit(std::move(before_clips), std::move(before_blocks),
                   std::move(after_clips), std::move(after_blocks),
                   desc, std::move(before_order), std::move(after_order));
    emit clipSelected(selected_clip_id_, selected_track_, first_new_qid);
    if (out_updated_count) {
        *out_updated_count = updated_count;
    }
    return first_new_qid;
}

int TrackTimelineWidget::cloneTargetClipsUnique() {
    std::vector<uint64_t> targets;
    if (tl_kbd_mode_ == TimelineKbdMode::ClipMove && !tl_move_clip_ids_.empty()) {
        targets = tl_move_clip_ids_;
        commitTimelineClipMove();
    } else if (tl_has_range_sel_) {
        targets = findClipsInTimelineRange();
        tl_has_range_sel_ = false;
    } else {
        uint64_t hit_id = 0;
        if (!visual_rows_.empty()) {
            const int vrow = std::clamp(tl_cursor_vrow_, 0, static_cast<int>(visual_rows_.size()) - 1);
            const auto vr = visual_rows_[static_cast<size_t>(vrow)];
            hit_id = findClipAtCell(vr.channel, vr.lane, tl_cursor_tick_);
        }
        if (hit_id == 0 && selected_clip_id_ != 0 && song_.findClip(selected_clip_id_)) {
            hit_id = selected_clip_id_;
        }
        if (hit_id != 0) {
            targets.push_back(hit_id);
        }
    }
    int count = 0;
    cloneClipsUniqueInternal(targets, &count);
    if (canvas_) {
        canvas_->update();
    }
    return count;
}

QString TrackTimelineWidget::cloneSelectedClipUnique() {
    std::vector<uint64_t> targets;
    if (tl_kbd_mode_ == TimelineKbdMode::ClipMove && !tl_move_clip_ids_.empty()) {
        targets = tl_move_clip_ids_;
        commitTimelineClipMove();
    } else if (tl_has_range_sel_) {
        targets = findClipsInTimelineRange();
        tl_has_range_sel_ = false;
    } else if (selected_clip_id_ != 0 && song_.findClip(selected_clip_id_)) {
        targets.push_back(selected_clip_id_);
    } else if (!visual_rows_.empty()) {
        const int vrow = std::clamp(tl_cursor_vrow_, 0, static_cast<int>(visual_rows_.size()) - 1);
        const auto vr = visual_rows_[static_cast<size_t>(vrow)];
        const uint64_t hit_id = findClipAtCell(vr.channel, vr.lane, tl_cursor_tick_);
        if (hit_id != 0) {
            targets.push_back(hit_id);
        }
    }
    return cloneClipsUniqueInternal(targets, nullptr);
}

uint64_t TrackTimelineWidget::splitSelectedClipAt(Tick split_tick) {
    if (!song_.findClip(selected_clip_id_)) return 0;
    auto before = song_.clips;
    const uint64_t right_id = song_.splitClip(selected_clip_id_, split_tick);
    if (right_id == 0) {
        return 0;
    }
    auto after = song_.clips;
    song_.clips = before;
    commitClipsEdit(std::move(before), std::move(after), QStringLiteral("Split Clip"));
    return right_id;
}

bool TrackTimelineWidget::deleteSelectedClip() {
    if (selected_clip_id_ == 0 || !song_.findClip(selected_clip_id_)) return false;
    auto before = song_.clips;
    const uint64_t del_id = selected_clip_id_;
    song_.removeClip(del_id);
    selected_clip_id_ = 0;
    auto after = song_.clips;
    song_.clips = before;
    commitClipsEdit(std::move(before), std::move(after), QStringLiteral("Delete Clip"));
    emit clipSelected(0, selected_track_, QString());
    return true;
}

void TrackTimelineWidget::onTrackItemChanged(QTableWidgetItem* item) {
    if (updating_ || !item) return;
    const int vrow = item->row();
    const int col = item->column();
    if (vrow < 0 || vrow >= static_cast<int>(visual_rows_.size())) return;
    const auto vr = visual_rows_[static_cast<size_t>(vrow)];
    if (vr.is_sub_lane) return;

    if (col == ColName) {
        song_.tracks[vr.channel].name = item->text().toStdString();
        return;
    }
    if (col == ColVol || col == ColPan) {
        const bool is_vol = (col == ColVol);
        const QString raw = item->text().trimmed();
        int8_t parsed_val = -1;
        if (!raw.isEmpty() && raw != QStringLiteral("-")) {
            bool ok = false;
            const int v = raw.toInt(&ok);
            if (!ok) {
                populateTrackTable();
                return;
            }
            parsed_val = static_cast<int8_t>(std::clamp(v, 0, 127));
        }
        const int8_t cur_val = is_vol ? song_.tracks[vr.channel].initial_volume
                                      : song_.tracks[vr.channel].initial_pan;
        if (parsed_val == cur_val) {
            populateTrackTable();
            return;
        }
        auto before = GlobalAutomationSnapshot::capture(song_);
        auto after = before;
        if (is_vol) after.tracks[vr.channel].initial_volume = parsed_val;
        else after.tracks[vr.channel].initial_pan = parsed_val;
        pushGlobalAutomationEdit(
            undo_stack_, song_, std::move(before), std::move(after),
            is_vol ? QStringLiteral("Edit Track Volume") : QStringLiteral("Edit Track Pan"),
            [this] {
                populateTrackTable();
                emit songStructureChanged();
            });
        if (parsed_val >= 0) {
            emit trackMixImmediateRequested(
                static_cast<uint8_t>(vr.channel & 0x0F),
                is_vol ? uint8_t{7} : uint8_t{10},
                static_cast<uint8_t>(parsed_val));
        }
    }
}

void TrackTimelineWidget::revertLoopRangeControls() {
    syncLoopRangeFromSong();
}

QMenu* TrackTimelineWidget::createClipContextMenu(uint64_t clip_id, QWidget* parent) {
    const TrackClip* c = song_.findClip(clip_id);
    if (!c) return nullptr;
    const QString bid = QString::fromStdString(c->block_id);

    auto* menu = new QMenu(parent);
    menu->setObjectName(QStringLiteral("clipContextMenu"));
    QAction* open_pr = menu->addAction(QStringLiteral("Edit in Piano Roll Tab"));
    QAction* open_trk = menu->addAction(QStringLiteral("Edit in Tracker Tab"));
    QAction* open_evt = menu->addAction(QStringLiteral("Edit in Events Tab"));
    QAction* open_bs = menu->addAction(QStringLiteral("Open in Block Studio"));
    menu->addSeparator();
    QAction* clone_act = menu->addAction(QStringLiteral("Clone Unique (c)"));
    QAction* split_act = menu->addAction(QStringLiteral("Split Clip"));
    QAction* reset_len = menu->addAction(QStringLiteral("Reset Natural Length"));
    menu->addSeparator();
    QAction* del_act = menu->addAction(QStringLiteral("Delete Clip (Del)"));

    connect(open_pr, &QAction::triggered, this, [this] {
        setMelodyPanelVisible(true);
        if (melody_tabs_) melody_tabs_->setCurrentIndex(0);
    });
    connect(open_trk, &QAction::triggered, this, [this] {
        setMelodyPanelVisible(true);
        if (melody_tabs_) melody_tabs_->setCurrentIndex(1);
    });
    connect(open_evt, &QAction::triggered, this, [this] {
        setMelodyPanelVisible(true);
        if (melody_tabs_) melody_tabs_->setCurrentIndex(2);
    });
    connect(open_bs, &QAction::triggered, this, [this, bid] {
        emit openBlockStudioRequested(bid);
    });
    connect(clone_act, &QAction::triggered, this, [this] { cloneSelectedClipUnique(); });
    connect(split_act, &QAction::triggered, this, [this, clip_id] {
        const TrackClip* cur = song_.findClip(clip_id);
        if (!cur) return;
        const MidiBlock* cur_blk = song_.findBlock(cur->block_id);
        const Tick cur_nat = (cur_blk && cur_blk->length_ticks > 0) ? cur_blk->length_ticks : kBarTicks;
        const Tick cur_eff = (cur->length_ticks > 0) ? cur->length_ticks : cur_nat;
        selectClip(clip_id);
        const Tick split_at = (playhead_tick_ > cur->start_tick && playhead_tick_ < cur->start_tick + cur_eff)
                                  ? playhead_tick_
                                  : (cur->start_tick + cur_eff / 2);
        splitSelectedClipAt(split_at);
    });
    connect(reset_len, &QAction::triggered, this, [this, clip_id] {
        const TrackClip* cur = song_.findClip(clip_id);
        if (!cur) return;
        moveResizeClipProgrammatic(clip_id, cur->track, cur->start_tick, 0);
    });
    connect(del_act, &QAction::triggered, this, [this] { deleteSelectedClip(); });

    return menu;
}

void TrackTimelineWidget::showClipContextMenu(uint64_t clip_id, const QPoint& global_pos) {
    QPointer<QMenu> menu(createClipContextMenu(clip_id, this));
    if (!menu) return;
    menu->exec(global_pos);
    if (menu) {
        delete menu;
    }
}

void TrackTimelineWidget::refreshMelodyEditor() {
    if (!melody_piano_roll_ || !melody_label_) {
        return;
    }
    const int ch_num = static_cast<int>(song_.tracks[std::clamp(selected_track_, 0, kNumChannels - 1)].channel) + 1;
    const QString lane_tag = (selected_lane_ > 0) ? QStringLiteral(" [L%1]").arg(selected_lane_) : QString();

    if (const auto* c = song_.findClip(selected_clip_id_);
        c && c->track == selected_track_ && c->lane == selected_lane_) {
        if (melody_editor_stack_ && melody_tabs_) {
            melody_editor_stack_->setCurrentWidget(melody_tabs_);
        }
        const auto* blk = song_.findBlock(c->block_id);
        const int start_bar = static_cast<int>(c->start_tick / kBarTicks) + 1;
        const Tick nat = (blk && blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
        const Tick eff = (c->length_ticks > 0) ? c->length_ticks : nat;
        const int bars = std::max(1, static_cast<int>(eff / kBarTicks));
        const int disp_id = song_.displayIdForBlock(c->block_id);
        const QString id_tag = (disp_id > 0) ? QStringLiteral("#%1").arg(disp_id)
                                             : QString::fromStdString(c->block_id);
        melody_label_->setText(
            QStringLiteral("Ch %1%2 | %3 (Bar %4, %5b)")
                .arg(ch_num)
                .arg(lane_tag)
                .arg(id_tag)
                .arg(start_bar)
                .arg(bars));
        if (melody_piano_roll_->clipId() != c->id ||
            melody_piano_roll_->blockId() != QString::fromStdString(c->block_id) ||
            melody_piano_roll_->clipStartTick() != c->start_tick) {
            melody_piano_roll_->setClipContext(c->id);
        } else {
            melody_piano_roll_->refreshFromBlock();
        }
        if (melody_tracker_) {
            const QString qbid = QString::fromStdString(c->block_id);
            if (melody_tracker_->blockId() != qbid) {
                melody_tracker_->setBlock(qbid);
            } else {
                melody_tracker_->refreshFromBlock();
            }
        }
        if (melody_events_) {
            const QString qbid = QString::fromStdString(c->block_id);
            if (melody_events_->blockId() != qbid) {
                melody_events_->setBlock(qbid);
            } else {
                melody_events_->refreshFromBlock();
            }
        }
    } else {
        if (melody_editor_stack_ && melody_empty_page_) {
            melody_editor_stack_->setCurrentWidget(melody_empty_page_);
        }
        melody_label_->setText(QStringLiteral("Ch %1%2 | (empty bar)").arg(ch_num).arg(lane_tag));
        melody_piano_roll_->setClipContext(0);
        if (melody_tracker_) {
            melody_tracker_->setBlock(QString());
        }
        if (melody_events_) {
            melody_events_->setBlock(QString());
        }
    }
    syncMelodyPlayhead();
}

void TrackTimelineWidget::setMelodyPanelVisible(bool visible) {
    if (melody_toggle_btn_) {
        melody_toggle_btn_->setChecked(visible);
    }
    if (melody_panel_) {
        melody_panel_->setVisible(visible);
    }
}

uint64_t TrackTimelineWidget::createNewMelodyClipAtCursor(int channel,
                                                          int lane,
                                                          Tick start_tick,
                                                          bool overwrite_covered) {
    const uint8_t tr = static_cast<uint8_t>(std::clamp(channel, 0, kNumChannels - 1));
    const uint8_t ln = static_cast<uint8_t>(std::clamp(lane, 0, static_cast<int>(kMaxLanesPerTrack - 1)));
    const Tick st = std::max<Tick>(0, start_tick);

    auto before_clips = song_.clips;
    auto before_blocks = song_.blocks;
    auto before_order = song_.block_order;

    if (overwrite_covered) {
        const uint64_t existing_id = findClipAtCell(tr, ln, st);
        if (existing_id != 0) {
            song_.removeClip(existing_id);
        }
    }

    const std::string bid = song_.generateUniqueBlockId("M");
    auto& blk = song_.createBlock(bid, "Melody " + bid, tr, kBarTicks, 4);
    blk.is_melody = true;
    // length_ticks = 0 tracks block's natural length (starts at 1 Bar, updates with Keypad */).
    const uint64_t new_clip_id = song_.addClip(tr, bid, st, 0, ln);

    selected_track_ = tr;
    selected_lane_ = ln;
    selected_clip_id_ = new_clip_id;
    highlighted_block_id_ = QString::fromStdString(bid);
    step_cursor_tick_ = 0;

    auto after_clips = song_.clips;
    auto after_blocks = song_.blocks;
    auto after_order = song_.block_order;
    song_.clips = before_clips;
    song_.blocks = before_blocks;
    song_.block_order = before_order;
    commitFullEdit(std::move(before_clips), std::move(before_blocks),
                   std::move(after_clips), std::move(after_blocks),
                   QStringLiteral("New Melody Clip %1").arg(QString::fromStdString(bid)),
                   std::move(before_order), std::move(after_order));

    if (melody_piano_roll_) {
        melody_piano_roll_->setStepCursorTick(0);
    }
    emit clipSelected(new_clip_id, tr, highlighted_block_id_);
    return new_clip_id;
}

uint64_t TrackTimelineWidget::createNewMelodyClipProgrammatic(int bars, Tick start_tick) {
    int use_bars = std::max(1, bars);
    Tick use_start = start_tick;
    if (use_start < 0) {
        if (song_.loop_range_enabled && song_.loop_end_tick > song_.loop_start_tick) {
            use_start = song_.loop_start_tick;
            use_bars = std::max(1, static_cast<int>((song_.loop_end_tick - song_.loop_start_tick) / kBarTicks));
        } else {
            use_start = (playhead_tick_ >= 0) ? snapTick(playhead_tick_) : 0;
        }
    }

    auto before_clips = song_.clips;
    auto before_blocks = song_.blocks;
    auto before_order = song_.block_order;

    const std::string bid = song_.generateUniqueBlockId("M");
    const Tick len_ticks = static_cast<Tick>(use_bars) * kBarTicks;
    auto& blk = song_.createBlock(bid, "Melody " + bid, static_cast<uint8_t>(selected_track_), len_ticks, 4);
    blk.is_melody = true;
    const uint64_t new_clip_id = song_.addClip(static_cast<uint8_t>(selected_track_), bid, use_start, 0,
                                               static_cast<uint8_t>(selected_lane_));

    selected_clip_id_ = new_clip_id;
    highlighted_block_id_ = QString::fromStdString(bid);
    step_cursor_tick_ = 0;

    auto after_clips = song_.clips;
    auto after_blocks = song_.blocks;
    auto after_order = song_.block_order;
    song_.clips = before_clips;
    song_.blocks = before_blocks;
    song_.block_order = before_order;
    commitFullEdit(std::move(before_clips), std::move(before_blocks),
                   std::move(after_clips), std::move(after_blocks),
                   QStringLiteral("New Melody Clip %1").arg(QString::fromStdString(bid)),
                   std::move(before_order), std::move(after_order));

    if (melody_piano_roll_) {
        melody_piano_roll_->setStepCursorTick(0);
    }
    emit clipSelected(new_clip_id, selected_track_, highlighted_block_id_);
    return new_clip_id;
}

void TrackTimelineWidget::setLiveRecordArmed(bool armed) {
    if (!armed) {
        finalizeActiveLiveRecording();
    }
    if (rec_btn_) {
        QSignalBlocker sb(rec_btn_);
        rec_btn_->setChecked(armed);
    }
    if (armed) {
        if (step_in_btn_ && step_in_btn_->isChecked()) {
            QSignalBlocker sb(step_in_btn_);
            step_in_btn_->setChecked(false);
        }
        if (melody_piano_roll_) {
            melody_piano_roll_->setStepCursorTick(-1);
        }
        // Auto-create a melody clip on the selected channel & lane if none is currently selected there.
        const auto* c = song_.findClip(selected_clip_id_);
        if (!c || c->track != selected_track_ || c->lane != selected_lane_) {
            createNewMelodyClipProgrammatic();
        }
        emit selectedTrackChanged(selected_track_);
    }
    emit liveRecordArmedChanged(armed);
}

bool TrackTimelineWidget::isLiveRecordArmed() const noexcept {
    return rec_btn_ && rec_btn_->isChecked();
}

int TrackTimelineWidget::metronomeMode() const noexcept {
    return metronome_combo_ ? metronome_combo_->currentData().toInt() : 1;
}

void TrackTimelineWidget::setMetronomeMode(int mode) {
    if (!metronome_combo_) {
        return;
    }
    const int idx = metronome_combo_->findData(mode);
    if (idx < 0) {
        return;
    }
    QSignalBlocker sb(metronome_combo_);
    metronome_combo_->setCurrentIndex(idx);
}

void TrackTimelineWidget::setStepInputActive(bool active) {
    if (step_in_btn_) {
        QSignalBlocker sb(step_in_btn_);
        step_in_btn_->setChecked(active);
    }
    if (active) {
        if (rec_btn_ && rec_btn_->isChecked()) {
            finalizeActiveLiveRecording();
            QSignalBlocker sb(rec_btn_);
            rec_btn_->setChecked(false);
            emit liveRecordArmedChanged(false);
        }
        if (melody_piano_roll_) {
            melody_piano_roll_->setStepCursorTick(step_cursor_tick_);
        }
        emit selectedTrackChanged(selected_track_);
    } else {
        if (melody_piano_roll_) {
            melody_piano_roll_->setStepCursorTick(-1);
        }
    }
}

bool TrackTimelineWidget::isStepInputActive() const noexcept {
    return step_in_btn_ && step_in_btn_->isChecked();
}

void TrackTimelineWidget::setRecordReplaceMode(bool replace) {
    if (rec_mode_combo_) {
        rec_mode_combo_->setCurrentIndex(replace ? 1 : 0);
    }
}

void TrackTimelineWidget::setAutoQuantizeRecorded(bool enabled) {
    if (auto_q_check_) {
        auto_q_check_->setChecked(enabled);
    }
}

void TrackTimelineWidget::setStepCursorTick(Tick tick) {
    step_cursor_tick_ = std::max<Tick>(0, tick);
    if (melody_piano_roll_ && isStepInputActive()) {
        melody_piano_roll_->setStepCursorTick(step_cursor_tick_);
    }
}

void TrackTimelineWidget::processRecordedMidiIn(const TimedMidiMessage& tm, bool is_playing) {
    const auto* c = song_.findClip(selected_clip_id_);
    if (!c || c->track != selected_track_ || c->lane != selected_lane_) {
        return;
    }
    MidiBlock* blk = song_.findBlock(c->block_id);
    if (!blk) {
        return;
    }
    const uint8_t target_ch = static_cast<uint8_t>(
        song_.tracks[std::clamp(selected_track_, 0, kNumChannels - 1)].channel & 0x0F);
    const QString qbid = QString::fromStdString(c->block_id);
    const Tick nat = (blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
    const Tick eff = (c->length_ticks > 0) ? c->length_ticks : nat;

    // 1. Step Input Mode (transport stopped)
    if (isStepInputActive() && !is_playing) {
        if (tm.msg.type == MidiEventType::NoteOn && tm.msg.data2 > 0) {
            const Tick raw_snap = melody_piano_roll_ ? melody_piano_roll_->snapGridTicks() : 240;
            const Tick snap = (raw_snap <= 1) ? kPPQ : std::max<Tick>(60, raw_snap);
            const Tick insert_at = step_cursor_tick_ % nat;
            const Tick dur = std::max<Tick>(60, std::min<Tick>(snap, nat - insert_at));

            MidiBlock before = *blk;
            MidiBlock after = *blk;
            after.addNote(insert_at, dur, tm.msg.data1, tm.msg.data2, 0, target_ch);
            pushBlockEdit(undo_stack_, song_, qbid, std::move(before), after,
                          QStringLiteral("Step Input Note"),
                          [this](const QString& bid) {
                              populateDrawerList();
                              canvas_->update();
                              refreshMelodyEditor();
                              if (on_block_edited_) on_block_edited_(bid);
                          });
            step_cursor_tick_ = (insert_at + snap) % nat;
            if (melody_piano_roll_) {
                melody_piano_roll_->setStepCursorTick(step_cursor_tick_);
                melody_piano_roll_->followEnteredNote(insert_at, tm.msg.data1);
            }
            // Note: do NOT emit previewNoteRequested here; live MIDI Thru already sounds
            // the external keyboard key for its exact held duration.
        }
        return;
    }

    // 2. Live Record Mode (transport playing)
    if (!isLiveRecordArmed() || !is_playing) {
        return;
    }

    const bool in_clip = (tm.tick >= c->start_tick && tm.tick < c->start_tick + eff);
    const Tick local_tick = in_clip ? ((tm.tick - c->start_tick) % nat) : last_rec_local_tick_;
    if (in_clip) {
        last_rec_local_tick_ = local_tick;
    }

    auto ensureSession = [&] {
        if (!rec_dirty_) {
            rec_dirty_ = true;
            rec_channel_ = target_ch;
            rec_block_id_ = qbid;
            rec_before_block_ = *blk;
            rec_open_notes_.fill({});
            if (rec_mode_combo_ && rec_mode_combo_->currentData().toInt() == 1) {
                blk->clearNotes();
            }
        }
    };

    const bool auto_q = auto_q_check_ && auto_q_check_->isChecked();
    const Tick q_grid = (melody_piano_roll_ ? melody_piano_roll_->snapGridTicks() : 240);

    if (tm.msg.type == MidiEventType::NoteOn && tm.msg.data2 > 0) {
        if (!in_clip) return;
        ensureSession();
        Tick st = local_tick;
        if (auto_q && q_grid > 1) {
            st = ((st + q_grid / 2) / q_grid) * q_grid;
            if (st >= nat) st = nat - 1;
        }
        const uint8_t rec_pitch = static_cast<uint8_t>(tm.msg.data1 & 0x7F);
        auto& prev_open = rec_open_notes_[rec_pitch];
        if (prev_open.active) {
            const Tick raw_d = (tm.tick > prev_open.raw_global_tick) ? (tm.tick - prev_open.raw_global_tick) : 120;
            const Tick max_d = std::max<Tick>(1, nat - prev_open.start_local_tick);
            blk->addNote(prev_open.start_local_tick, std::min<Tick>(max_d, std::max<Tick>(30, raw_d)),
                         rec_pitch, prev_open.velocity, 0, rec_channel_);
            prev_open.active = false;
        }
        rec_open_notes_[rec_pitch] = {true, st, tm.tick, tm.msg.data2};
    } else if (tm.msg.type == MidiEventType::NoteOff ||
               (tm.msg.type == MidiEventType::NoteOn && tm.msg.data2 == 0)) {
        auto& open = rec_open_notes_[tm.msg.data1 & 0x7F];
        if (!open.active) return;
        ensureSession();
        open.active = false;
        // Measure true performed duration so Auto-Q snapping NoteOn forward never truncates notes.
        Tick raw_dur = (tm.tick > open.raw_global_tick) ? (tm.tick - open.raw_global_tick) : 0;
        if (raw_dur == 0 && tm.tick < open.raw_global_tick &&
            song_.loop_range_enabled && song_.loop_end_tick > song_.loop_start_tick &&
            open.raw_global_tick >= song_.loop_start_tick && open.raw_global_tick < song_.loop_end_tick) {
            raw_dur = (song_.loop_end_tick - open.raw_global_tick) +
                      std::max<Tick>(0, tm.tick - song_.loop_start_tick);
        }
        if (raw_dur == 0 && local_tick > open.start_local_tick) {
            raw_dur = local_tick - open.start_local_tick;
        }
        if (raw_dur == 0) {
            raw_dur = std::max<Tick>(120, q_grid);
        }
        const Tick max_dur = std::max<Tick>(1, nat - open.start_local_tick);
        const Tick dur = std::min<Tick>(max_dur, std::max<Tick>(30, raw_dur));
        blk->addNote(open.start_local_tick, dur, tm.msg.data1, open.velocity, tm.msg.data2, rec_channel_);
        canvas_->update();
        if (melody_piano_roll_) melody_piano_roll_->refreshFromBlock();
        if (melody_tracker_) melody_tracker_->refreshFromBlock();
        if (melody_events_) melody_events_->refreshFromBlock();
    } else if (tm.msg.type == MidiEventType::PitchBend) {
        if (!in_clip) return;
        ensureSession();
        blk->setPitchBendEvent(local_tick, tm.msg.pitch_bend, rec_channel_);
        if (melody_piano_roll_) melody_piano_roll_->refreshFromBlock();
        if (melody_events_) melody_events_->refreshFromBlock();
    } else if (tm.msg.type == MidiEventType::ControlChange) {
        if (!in_clip) return;
        ensureSession();
        blk->setCCEvent(local_tick, tm.msg.data1, tm.msg.data2, rec_channel_);
        if (melody_piano_roll_) melody_piano_roll_->refreshFromBlock();
        if (melody_events_) melody_events_->refreshFromBlock();
    }
}

void TrackTimelineWidget::resetLiveRecordingState() {
    rec_dirty_ = false;
    rec_block_id_.clear();
    rec_before_block_ = MidiBlock{};
    rec_open_notes_.fill({});
    last_rec_local_tick_ = 0;
}

void TrackTimelineWidget::finalizeActiveLiveRecording() {
    if (!rec_dirty_) {
        return;
    }
    MidiBlock* blk = song_.findBlock(rec_block_id_.toStdString());
    if (!blk) {
        rec_dirty_ = false;
        rec_block_id_.clear();
        rec_open_notes_.fill({});
        return;
    }
    const Tick nat = (blk->length_ticks > 0) ? blk->length_ticks : kBarTicks;
    for (uint8_t p = 0; p < kNumNotes; ++p) {
        auto& open = rec_open_notes_[p];
        if (open.active) {
            open.active = false;
            const Tick end_t = (last_rec_local_tick_ > open.start_local_tick)
                                   ? last_rec_local_tick_
                                   : nat;
            const Tick dur = std::max<Tick>(30, end_t - open.start_local_tick);
            blk->addNote(open.start_local_tick, dur, p, open.velocity, 0, rec_channel_);
        }
    }

    MidiBlock after = *blk;
    MidiBlock before = std::move(rec_before_block_);
    const QString bid = rec_block_id_;
    *blk = before;  // undo stack's redo() applies 'after'

    rec_dirty_ = false;
    rec_block_id_.clear();
    rec_open_notes_.fill({});

    pushBlockEdit(undo_stack_, song_, bid, std::move(before), std::move(after),
                  QStringLiteral("Live Record Melody"),
                  [this](const QString& edited_id) {
                      populateDrawerList();
                      canvas_->update();
                      refreshMelodyEditor();
                      if (on_block_edited_) on_block_edited_(edited_id);
                  });
}

// ===========================================================================
// Merged Marker / Vertical Divider Line, Ruler Context Menu & Search Combo
// ===========================================================================

int TrackTimelineWidget::rulerHeightPx() const noexcept {
    return std::max(kRulerHeight, marker_font_px_ + 18);
}

void TrackTimelineWidget::applyMarkerFontSize() {
    if (track_table_ && track_table_->horizontalHeader()) {
        track_table_->horizontalHeader()->setFixedHeight(rulerHeightPx());
    }
    if (marker_popup_view_) {
        QFont f = marker_popup_view_->font();
        f.setPixelSize(marker_font_px_);
        marker_popup_view_->setFont(f);
    }
    updateCanvasGeometry();
    if (canvas_) {
        canvas_->update();
    }
}

void TrackTimelineWidget::setMarkerFontSizePx(int px, bool persist) {
    const int clamped = std::clamp(px, kMinMarkerFontPx, kMaxMarkerFontPx);
    if (clamped != marker_font_px_) {
        marker_font_px_ = clamped;
    }
    applyMarkerFontSize();
    if (persist) {
        saveMarkerUiSettings();
    }
}

void TrackTimelineWidget::resetMarkerFontSize(bool persist) {
    setMarkerFontSizePx(kDefaultMarkerFontPx, persist);
}

void TrackTimelineWidget::saveMarkerUiSettings() const {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    saveMarkerUiSettings(settings);
}

void TrackTimelineWidget::loadMarkerUiSettings() {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("midiseq"), QStringLiteral("midiseq"));
    loadMarkerUiSettings(settings);
}

void TrackTimelineWidget::saveMarkerUiSettings(QSettings& settings) const {
    settings.setValue(QStringLiteral("ui/timeline_marker_extend_color"), show_marker_extend_);
    settings.setValue(QStringLiteral("ui/timeline_marker_font_px"), marker_font_px_);
}

void TrackTimelineWidget::loadMarkerUiSettings(QSettings& settings) {
    const bool has_extend = settings.contains(QStringLiteral("ui/timeline_marker_extend_color"));
    const bool extend = has_extend
                            ? settings.value(QStringLiteral("ui/timeline_marker_extend_color"), true).toBool()
                            : settings.value(QStringLiteral("ui/overview_show_marker_fill"), true).toBool();
    const int font_px = std::clamp(
        settings.value(QStringLiteral("ui/timeline_marker_font_px"), kDefaultMarkerFontPx).toInt(),
        kMinMarkerFontPx, kMaxMarkerFontPx);
    setShowMarkerExtend(extend, false);
    setMarkerFontSizePx(font_px, false);
}

void TrackTimelineWidget::setShowMarkerExtend(bool extend, bool persist) {
    show_marker_extend_ = extend;
    if (marker_extend_check_) {
        QSignalBlocker sb(marker_extend_check_);
        marker_extend_check_->setChecked(extend);
    }
    if (song_overview_) {
        song_overview_->setShowMarkerRegionFill(extend);
    }
    if (canvas_) {
        canvas_->update();
    }
    if (persist) {
        saveMarkerUiSettings();
    }
}

void TrackTimelineWidget::setTimelineCursorOnRuler(bool on, Tick tick) {
    if (on && marker_search_active_) {
        marker_search_active_ = false;
        marker_has_completion_ = false;
        marker_typed_query_.clear();
        setMarkerSearchFilter(QString());
        hideMarkerSearchPopup();
    }
    tl_cursor_on_ruler_ = on;
    if (tick >= 0) {
        const Tick step = timelineKbdStepTicks();
        tl_cursor_tick_ = std::max<Tick>(0, (tick / step) * step);
    }
    ensureTimelineCursorVisible();
    syncMarkerComboToCursor();
    if (canvas_) {
        canvas_->update();
    }
}

void TrackTimelineWidget::commitMarkersEdit(std::vector<TimelineMarker> before,
                                            std::vector<TimelineMarker> after,
                                            const QString& description) {
    pushSongMarkersEdit(undo_stack_, song_, std::move(before), std::move(after), description,
                        [this] {
                            refreshMarkerCombo();
                            if (song_overview_) {
                                song_overview_->refreshFromSong();
                            }
                            if (canvas_) {
                                canvas_->update();
                            }
                        });
}

uint64_t TrackTimelineWidget::upsertMarkerProgrammatic(Tick tick,
                                                       const QString& name,
                                                       uint32_t color_rgb,
                                                       bool show_vertical_line) {
    const Tick t = std::max<Tick>(0, tick);
    auto before = song_.markers;
    const uint64_t id = song_.upsertMarker(t, name.trimmed().toStdString(), color_rgb, show_vertical_line);
    auto after = song_.markers;
    song_.markers = before;
    commitMarkersEdit(std::move(before), std::move(after),
                      name.trimmed().isEmpty() ? QStringLiteral("Add Vertical Line")
                                               : QStringLiteral("Set Marker: %1").arg(name.trimmed()));
    return id;
}

bool TrackTimelineWidget::removeMarkerAtTickProgrammatic(Tick tick) {
    const Tick t = std::max<Tick>(0, tick);
    if (!song_.findMarkerAtTick(t)) {
        return false;
    }
    auto before = song_.markers;
    song_.removeMarkerAtTick(t);
    auto after = song_.markers;
    song_.markers = before;
    commitMarkersEdit(std::move(before), std::move(after), QStringLiteral("Delete Marker / Line"));
    return true;
}

bool TrackTimelineWidget::toggleVerticalLineProgrammatic(Tick tick) {
    const Tick t = std::max<Tick>(0, tick);
    auto before = song_.markers;
    song_.toggleVerticalLineAtTick(t, 0x4DD0E1);
    auto after = song_.markers;
    song_.markers = before;
    commitMarkersEdit(std::move(before), std::move(after), QStringLiteral("Toggle Vertical Line"));
    return true;
}

void TrackTimelineWidget::selectClipsInTimeRange(Tick start_tick, Tick end_tick_excl) {
    if (visual_rows_.empty()) {
        rebuildVisualRows();
    }
    const Tick step = timelineKbdStepTicks();
    const Tick lo = std::max<Tick>(0, std::min(start_tick, end_tick_excl));
    const Tick hi = std::max<Tick>(lo + step, std::max(start_tick, end_tick_excl));
    const Tick end_cell = std::max<Tick>(lo, hi - step);
    const int max_vr = std::max(0, static_cast<int>(visual_rows_.size()) - 1);
    tl_sel_anchor_tick_ = lo;
    tl_cursor_tick_ = end_cell;
    tl_sel_anchor_vrow_ = 0;
    tl_cursor_vrow_ = max_vr;
    tl_has_range_sel_ = true;
    ensureTimelineCursorVisible();
    syncMarkerComboToCursor();
    if (canvas_) {
        canvas_->update();
    }
}

void TrackTimelineWidget::refreshMarkerCombo() {
    if (!marker_model_ || !marker_combo_) return;
    marker_model_->clear();
    for (const auto& m : song_.markers) {
        if (m.name.empty()) continue;
        const int bar_num = static_cast<int>(m.tick / kBarTicks) + 1;
        const QString display = QStringLiteral("[%1] %2")
                                    .arg(bar_num, 2, 10, QLatin1Char('0'))
                                    .arg(QString::fromStdString(m.name));
        auto* item = new QStandardItem(display);
        item->setData(QVariant::fromValue<qulonglong>(m.id), Qt::UserRole);
        item->setData(QVariant::fromValue<qlonglong>(m.tick), Qt::UserRole + 1);
        item->setData(QString::fromStdString(m.name), Qt::UserRole + 2);
        QPixmap sw(10, 10);
        const QColor mc = (m.color_rgb != 0)
                              ? QColor((m.color_rgb >> 16) & 0xFF,
                                       (m.color_rgb >> 8) & 0xFF,
                                       m.color_rgb & 0xFF)
                              : QColor(255, 183, 77);
        sw.fill(mc);
        item->setIcon(QIcon(sw));
        marker_model_->appendRow(item);
    }
    if (!marker_search_active_) {
        syncMarkerComboToCursor();
    }
}

void TrackTimelineWidget::syncMarkerComboToCursor() {
    if (!marker_combo_ || !marker_combo_->lineEdit() || marker_search_active_) return;
    if (marker_combo_->lineEdit()->hasFocus()) return;
    const TimelineMarker* active = song_.findActiveNamedMarkerAtTick(tl_cursor_tick_);
    QSignalBlocker sb(marker_combo_);
    QSignalBlocker sbe(marker_combo_->lineEdit());
    if (active) {
        const int bar_num = static_cast<int>(active->tick / kBarTicks) + 1;
        const QString display = QStringLiteral("[%1] %2")
                                    .arg(bar_num, 2, 10, QLatin1Char('0'))
                                    .arg(QString::fromStdString(active->name));
        marker_combo_->lineEdit()->setText(display);
    } else {
        marker_combo_->lineEdit()->clear();
    }
}

void TrackTimelineWidget::selectMarkerPopupRow(int row) {
    if (!marker_popup_view_ || !marker_proxy_) return;
    const int count = marker_proxy_->rowCount();
    if (count <= 0) {
        marker_popup_active_row_ = 0;
        return;
    }
    const int clamped = std::clamp(row, 0, count - 1);
    marker_popup_active_row_ = clamped;
    if (auto* del = dynamic_cast<MarkerPopupItemDelegate*>(marker_popup_view_->itemDelegate())) {
        del->setActiveRow(clamped);
    }
    const QModelIndex ni = marker_proxy_->index(clamped, 0);
    if (auto* sm = marker_popup_view_->selectionModel()) {
        sm->setCurrentIndex(ni, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    } else {
        marker_popup_view_->setCurrentIndex(ni);
    }
    marker_popup_view_->scrollTo(ni, QAbstractItemView::EnsureVisible);
    if (marker_popup_view_->viewport()) {
        marker_popup_view_->viewport()->update();
    }
}

void TrackTimelineWidget::toggleMarkerPopupFromArrow() {
    if (!marker_combo_) return;
    if (marker_popup_view_ && marker_popup_view_->isVisible()) {
        marker_search_active_ = false;
        marker_has_completion_ = false;
        marker_typed_query_.clear();
        setMarkerSearchFilter(QString());
        hideMarkerSearchPopup();
        syncMarkerComboToCursor();
        return;
    }
    QWidget* fw = QApplication::focusWidget();
    if (fw && fw != marker_combo_->lineEdit() && fw != marker_combo_) {
        marker_return_focus_widget_ = fw;
    }
    marker_search_active_ = true;
    marker_has_completion_ = false;
    marker_typed_query_.clear();
    setMarkerSearchFilter(QString());
    int sel_row = 0;
    if (marker_proxy_ && marker_proxy_->rowCount() > 0) {
        if (const auto* active = song_.findActiveNamedMarkerAtTick(tl_cursor_tick_)) {
            for (int r = 0; r < marker_proxy_->rowCount(); ++r) {
                if (marker_proxy_->index(r, 0).data(Qt::UserRole).toULongLong() == active->id) {
                    sel_row = r;
                    break;
                }
            }
        }
    }
    selectMarkerPopupRow(sel_row);
    if (marker_combo_->lineEdit()) {
        marker_combo_->lineEdit()->setFocus(Qt::MouseFocusReason);
        marker_combo_->lineEdit()->selectAll();
    }
    showMarkerSearchPopup();
}

void TrackTimelineWidget::commitMarkerPopupSelection(int row) {
    if (!marker_proxy_ || marker_proxy_->rowCount() <= 0) {
        marker_search_active_ = false;
        marker_has_completion_ = false;
        marker_typed_query_.clear();
        setMarkerSearchFilter(QString());
        hideMarkerSearchPopup();
        restoreFocusAfterMarkerSearch();
        syncMarkerComboToCursor();
        return;
    }
    const int clamped = std::clamp(row, 0, marker_proxy_->rowCount() - 1);
    const Tick tick = marker_proxy_->index(clamped, 0).data(Qt::UserRole + 1).toLongLong();
    marker_search_active_ = false;
    marker_has_completion_ = false;
    marker_typed_query_.clear();
    setMarkerSearchFilter(QString());
    hideMarkerSearchPopup();
    jumpToMarkerTick(tick, true);
}

bool TrackTimelineWidget::handleMarkerSearchKeyEvent(QKeyEvent* ke, bool is_shortcut_override) {
    if (!ke || !marker_combo_) return false;
    const int k = ke->key();
    if (is_shortcut_override) {
        if (k == Qt::Key_Up || k == Qt::Key_Down || k == Qt::Key_Return ||
            k == Qt::Key_Enter || k == Qt::Key_Escape || k == Qt::Key_Space) {
            ke->accept();
            return true;
        }
        return false;
    }
    marker_last_key_was_delete_ = (k == Qt::Key_Backspace || k == Qt::Key_Delete);
    if (k == Qt::Key_Escape) {
        marker_search_active_ = false;
        marker_has_completion_ = false;
        marker_typed_query_.clear();
        setMarkerSearchFilter(QString());
        hideMarkerSearchPopup();
        restoreFocusAfterMarkerSearch();
        syncMarkerComboToCursor();
        ke->accept();
        return true;
    }
    if (k == Qt::Key_Return || k == Qt::Key_Enter) {
        commitMarkerPopupSelection(marker_popup_active_row_);
        ke->accept();
        return true;
    }
    if (k == Qt::Key_Down || k == Qt::Key_Up) {
        if (marker_proxy_ && marker_proxy_->rowCount() > 0) {
            const int count = marker_proxy_->rowCount();
            marker_search_active_ = true;
            const int next_r = (k == Qt::Key_Down)
                                   ? ((marker_popup_active_row_ + 1) % count)
                                   : ((marker_popup_active_row_ + count - 1) % count);
            selectMarkerPopupRow(next_r);
            showMarkerSearchPopup();
            if (auto* le = marker_combo_->lineEdit()) {
                QSignalBlocker sb(le);
                le->setText(marker_proxy_->index(next_r, 0).data(Qt::DisplayRole).toString());
                le->selectAll();
            }
            marker_has_completion_ = true;
        }
        ke->accept();
        return true;
    }
    return false;
}

void TrackTimelineWidget::showMarkerSearchPopup() {
    if (!marker_popup_view_ || !marker_combo_ || !marker_proxy_) return;
    if (marker_proxy_->rowCount() <= 0) {
        marker_popup_view_->hide();
        return;
    }
    const bool has_sel = marker_popup_view_->selectionModel() &&
                         !marker_popup_view_->selectionModel()->selectedIndexes().isEmpty();
    if (!marker_popup_view_->currentIndex().isValid() || !has_sel) {
        selectMarkerPopupRow(std::max(0, marker_popup_view_->currentIndex().row()));
    }
    const int row_h = std::max(marker_font_px_ + 10, marker_popup_view_->sizeHintForRow(0));
    const int visible_rows = std::min(marker_proxy_->rowCount(), 8);
    const int h = visible_rows * row_h + 6;
    const int w = std::max(marker_combo_->width(), 220);
    const QPoint local_pos = marker_combo_->mapTo(this, QPoint(0, marker_combo_->height()));
    const int x = std::clamp(local_pos.x(), 2, std::max(2, width() - w - 2));
    const int y = std::clamp(local_pos.y(), 2, std::max(2, height() - h - 2));
    marker_popup_view_->setGeometry(x, y, w, h);
    marker_popup_view_->show();
    marker_popup_view_->raise();
}

void TrackTimelineWidget::hideMarkerSearchPopup() {
    if (marker_popup_view_ && marker_popup_view_->isVisible()) {
        marker_popup_view_->hide();
    }
}

void TrackTimelineWidget::setMarkerSearchFilter(const QString& text) {
    if (auto* mp = dynamic_cast<MarkerFilterProxyModel*>(marker_proxy_)) {
        mp->setSearchFilter(text);
    } else if (marker_proxy_) {
        marker_proxy_->setFilterFixedString(text.trimmed());
    }
}

void TrackTimelineWidget::focusMarkerSearchCombo() {
    if (!marker_combo_ || !marker_combo_->lineEdit()) return;
    QWidget* fw = QApplication::focusWidget();
    if (fw && fw != marker_combo_->lineEdit() && fw != marker_combo_) {
        marker_return_focus_widget_ = fw;
    }
    marker_search_active_ = true;
    marker_last_key_was_delete_ = false;
    marker_has_completion_ = false;
    marker_typed_query_.clear();
    setMarkerSearchFilter(QString());
    marker_combo_->lineEdit()->clear();
    marker_combo_->lineEdit()->setFocus(Qt::ShortcutFocusReason);
    marker_combo_->lineEdit()->selectAll();
    selectMarkerPopupRow(0);
    showMarkerSearchPopup();
}

void TrackTimelineWidget::restoreFocusAfterMarkerSearch() {
    QPointer<QWidget> target = marker_return_focus_widget_;
    marker_return_focus_widget_.clear();
    if (target && target->isVisible()) {
        target->setFocus(Qt::OtherFocusReason);
    } else if (canvas_) {
        canvas_->setFocus(Qt::OtherFocusReason);
    }
}

void TrackTimelineWidget::jumpToMarkerTick(Tick tick, bool restore_focus) {
    const Tick safe_tick = std::max<Tick>(0, tick);
    tl_cursor_tick_ = safe_tick;
    if (!tl_cursor_on_ruler_) {
        moveSelectionCursorToSongTick(safe_tick);
    } else {
        ensureTimelineCursorVisible();
        syncMarkerComboToCursor();
        if (canvas_) canvas_->update();
    }
    emit seekRequested(safe_tick);
    if (restore_focus) {
        restoreFocusAfterMarkerSearch();
    }
    syncMarkerComboToCursor();
}

QWidget* TrackTimelineWidget::inlineMarkerRow2Widget(int idx) const noexcept {
    const int clamped = std::clamp(idx, 0, static_cast<int>(marker_inline_swatches_.size()));
    if (clamped == 0) {
        return marker_inline_line_check_;
    }
    return marker_inline_swatches_[static_cast<size_t>(clamped - 1)];
}

void TrackTimelineWidget::updateInlineMarkerEditorVisuals() {
    if (marker_inline_line_check_) {
        const bool focused = marker_inline_line_check_->hasFocus();
        marker_inline_line_check_->setStyleSheet(
            focused
                ? QStringLiteral("QCheckBox { color: #ffd54f; font-size: 11px; font-weight: bold; "
                                 "border: 1px solid #ffd54f; border-radius: 2px; padding: 1px 4px; }")
                : QStringLiteral("QCheckBox { color: #dce4ee; font-size: 11px; "
                                 "border: 1px solid transparent; border-radius: 2px; padding: 1px 4px; }"));
    }
    for (size_t i = 0; i < kMarkerPresetColors.size(); ++i) {
        QPushButton* btn = marker_inline_swatches_[i];
        if (!btn) continue;
        const QColor c((kMarkerPresetColors[i] >> 16) & 0xFF,
                       (kMarkerPresetColors[i] >> 8) & 0xFF,
                       kMarkerPresetColors[i] & 0xFF);
        const bool active = (marker_inline_color_ == kMarkerPresetColors[i]);
        const bool focused = btn->hasFocus();
        const int lum = (c.red() * 299 + c.green() * 587 + c.blue() * 114) / 1000;
        const QString fg = (lum > 150) ? QStringLiteral("#11161c") : QStringLiteral("#ffffff");
        btn->setText(active ? QStringLiteral("✓") : QString());
        const QString border = focused ? QStringLiteral("2px solid #ffd54f")
                                       : (active ? QStringLiteral("2px solid #ffffff")
                                                 : QStringLiteral("1px solid #303844"));
        btn->setStyleSheet(
            QStringLiteral("QPushButton { background: %1; color: %2; font-size: 11px; font-weight: bold; "
                           "border: %3; border-radius: 2px; padding: 0px; }")
                .arg(c.name(), fg, border));
    }
}

void TrackTimelineWidget::ensureInlineMarkerEditor() {
    if (marker_inline_frame_ || !canvas_) return;
    marker_inline_frame_ = new QFrame(canvas_);
    marker_inline_frame_->setObjectName(QStringLiteral("markerInlineEditor"));
    marker_inline_frame_->setFrameShape(QFrame::StyledPanel);
    marker_inline_frame_->setStyleSheet(QStringLiteral(
        "QFrame#markerInlineEditor { background: #1e2630; border: 1px solid #ffd54f; border-radius: 3px; }"
        "QLineEdit { background: #12171d; color: #f5f8fc; border: 1px solid #4f6278; padding: 2px 5px; }"));
    auto* vlay = new QVBoxLayout(marker_inline_frame_);
    vlay->setContentsMargins(6, 5, 6, 5);
    vlay->setSpacing(5);

    marker_inline_edit_ = new QLineEdit(marker_inline_frame_);
    marker_inline_edit_->setObjectName(QStringLiteral("markerInlineNameEdit"));
    marker_inline_edit_->setPlaceholderText(QStringLiteral("Marker name (empty = remove)"));
    marker_inline_edit_->setToolTip(QStringLiteral("Enter Marker name (Down: Line/Color, Enter: save, Esc: cancel, empty + Enter: delete)"));
    marker_inline_edit_->setMinimumWidth(220);
    marker_inline_edit_->installEventFilter(this);
    vlay->addWidget(marker_inline_edit_);

    auto* row2 = new QHBoxLayout();
    row2->setContentsMargins(0, 0, 0, 0);
    row2->setSpacing(6);

    marker_inline_line_check_ = new QCheckBox(QStringLiteral("Line"), marker_inline_frame_);
    marker_inline_line_check_->setObjectName(QStringLiteral("markerInlineLineCheck"));
    marker_inline_line_check_->setFocusPolicy(Qt::StrongFocus);
    marker_inline_line_check_->setChecked(true);
    marker_inline_line_check_->setToolTip(QStringLiteral("Draw a full-height vertical divider line (Up: name, Left/Right: color, Space: toggle, Enter: save, Esc: cancel)"));
    marker_inline_line_check_->installEventFilter(this);
    row2->addWidget(marker_inline_line_check_);

    for (size_t i = 0; i < kMarkerPresetColors.size(); ++i) {
        auto* btn = new QPushButton(marker_inline_frame_);
        btn->setObjectName(QStringLiteral("markerInlineSwatch%1").arg(i));
        btn->setFixedSize(18, 18);
        btn->setFocusPolicy(Qt::StrongFocus);
        btn->setAutoDefault(false);
        btn->setDefault(false);
        btn->setToolTip(QStringLiteral("Set marker color to %1 (Up: name, Left/Right: move, Space: select, Enter: save, Esc: cancel)")
                            .arg(QString::fromLatin1(kMarkerPresetColorNames[i])));
        const uint32_t rgb = kMarkerPresetColors[i];
        const int idx = static_cast<int>(i);
        connect(btn, &QPushButton::clicked, this, [this, rgb, idx, btn] {
            marker_inline_color_ = rgb;
            marker_inline_row2_idx_ = 1 + idx;
            btn->setFocus(Qt::MouseFocusReason);
            updateInlineMarkerEditorVisuals();
        });
        btn->installEventFilter(this);
        marker_inline_swatches_[i] = btn;
        row2->addWidget(btn);
    }
    row2->addStretch(1);
    vlay->addLayout(row2);

    updateInlineMarkerEditorVisuals();
    marker_inline_frame_->adjustSize();
    marker_inline_frame_->hide();
}

bool TrackTimelineWidget::isInlineMarkerEditorVisible() const noexcept {
    return marker_inline_frame_ && marker_inline_frame_->isVisible();
}

void TrackTimelineWidget::openInlineMarkerEditor(Tick tick) {
    ensureInlineMarkerEditor();
    if (!marker_inline_frame_ || !marker_inline_edit_ || !canvas_) return;
    marker_inline_tick_ = std::max<Tick>(0, tick);
    marker_inline_row2_idx_ = 0;
    if (const auto* m = song_.findMarkerAtTick(marker_inline_tick_)) {
        marker_inline_edit_->setText(QString::fromStdString(m->name));
        marker_inline_line_check_->setChecked(m->show_vertical_line);
        marker_inline_color_ = (m->color_rgb != 0) ? m->color_rgb : 0xFFB74D;
    } else {
        marker_inline_edit_->clear();
        marker_inline_line_check_->setChecked(true);
        marker_inline_color_ = 0xFFB74D;
    }
    updateInlineMarkerEditorVisuals();

    const int ruler_y = (timeline_scroll_ && timeline_scroll_->verticalScrollBar())
                            ? timeline_scroll_->verticalScrollBar()->value()
                            : 0;
    const int sx = (timeline_scroll_ && timeline_scroll_->horizontalScrollBar())
                       ? timeline_scroll_->horizontalScrollBar()->value()
                       : 0;
    const int view_w = (timeline_scroll_ && timeline_scroll_->viewport())
                           ? timeline_scroll_->viewport()->width()
                           : canvas_->width();
    const int view_h = (timeline_scroll_ && timeline_scroll_->viewport())
                           ? timeline_scroll_->viewport()->height()
                           : canvas_->height();
    const int raw_x = static_cast<int>(std::llround(static_cast<double>(marker_inline_tick_) * pixelsPerTick()));
    marker_inline_frame_->adjustSize();
    const int fw = marker_inline_frame_->width();
    const int fh = marker_inline_frame_->height();
    const int clamped_x = std::clamp(raw_x, sx + 4, std::max(sx + 4, sx + view_w - fw - 6));
    const int clamped_y = std::clamp(ruler_y + rulerHeightPx() + 2,
                                     ruler_y + 2,
                                     std::max(ruler_y + 2, ruler_y + view_h - fh - 4));
    marker_inline_frame_->move(clamped_x, clamped_y);
    marker_inline_frame_->show();
    marker_inline_frame_->raise();
    marker_inline_edit_->setFocus(Qt::PopupFocusReason);
    marker_inline_edit_->selectAll();
}

void TrackTimelineWidget::closeInlineMarkerEditor(bool commit, bool restore_canvas_focus) {
    if (!marker_inline_frame_ || !marker_inline_frame_->isVisible()) return;
    if (commit && marker_inline_edit_) {
        const QString name = marker_inline_edit_->text().trimmed();
        const bool show_line = marker_inline_line_check_ ? marker_inline_line_check_->isChecked() : true;
        if (name.isEmpty()) {
            removeMarkerAtTickProgrammatic(marker_inline_tick_);
        } else {
            upsertMarkerProgrammatic(marker_inline_tick_, name, marker_inline_color_, show_line);
        }
    }
    marker_inline_frame_->hide();
    if (canvas_) {
        if (restore_canvas_focus) {
            canvas_->setFocus(Qt::OtherFocusReason);
        }
        canvas_->update();
    }
}

void TrackTimelineWidget::showRulerContextMenu(Tick bar_tick, const QPoint& global_pos) {
    QMenu menu(this);
    const auto* existing = song_.findMarkerAtTick(bar_tick);
    const bool has_named = existing && !existing->name.empty();

    QAction* edit_act = menu.addAction(
        has_named ? QStringLiteral("Edit Marker here... (Enter)")
                  : QStringLiteral("Add Marker here... (Enter)"));
    QAction* line_act = menu.addAction(QStringLiteral("Toggle Vertical Line here (v)"));
    QAction* del_act = existing ? menu.addAction(QStringLiteral("Delete Marker / Line (Del)")) : nullptr;
    menu.addSeparator();
    QAction* jump_act = menu.addAction(QStringLiteral("Jump to Marker (/)"));
    menu.addSeparator();
    QAction* sel_bar_act = menu.addAction(QStringLiteral("Select Clips in This Bar"));
    QAction* sel_sec_act = menu.addAction(QStringLiteral("Select Clips in This Section"));
    QAction* sel_start_act = menu.addAction(QStringLiteral("Set Selection Start Here"));
    QAction* sel_end_act = menu.addAction(QStringLiteral("Set Selection End Here"));
    QAction* sel_loop_act = menu.addAction(QStringLiteral("Select Clips in Loop Range"));
    sel_loop_act->setEnabled(song_.loop_end_tick > song_.loop_start_tick);
    QAction* loop_from_sel_act = menu.addAction(QStringLiteral("Set Loop Range to Selection"));
    loop_from_sel_act->setEnabled(tl_has_range_sel_);
    QAction* clear_sel_act = menu.addAction(QStringLiteral("Clear Selection"));
    clear_sel_act->setEnabled(tl_has_range_sel_);

    QAction* chosen = menu.exec(global_pos);
    if (!chosen) return;
    if (chosen == edit_act) {
        openInlineMarkerEditor(bar_tick);
    } else if (chosen == line_act) {
        toggleVerticalLineProgrammatic(bar_tick);
    } else if (del_act && chosen == del_act) {
        removeMarkerAtTickProgrammatic(bar_tick);
    } else if (chosen == jump_act) {
        focusMarkerSearchCombo();
    } else if (chosen == sel_bar_act) {
        const Tick b0 = (bar_tick / kBarTicks) * kBarTicks;
        selectClipsInTimeRange(b0, b0 + kBarTicks);
    } else if (chosen == sel_sec_act) {
        const auto [lo, hi] = song_.sectionBoundsAtTick(bar_tick);
        selectClipsInTimeRange(lo, hi);
    } else if (chosen == sel_start_act) {
        const Tick end_t = tl_has_range_sel_
                               ? (std::max(tl_sel_anchor_tick_, tl_cursor_tick_) + timelineKbdStepTicks())
                               : (bar_tick + kBarTicks);
        selectClipsInTimeRange(bar_tick, std::max(bar_tick + timelineKbdStepTicks(), end_t));
    } else if (chosen == sel_end_act) {
        const Tick start_t = tl_has_range_sel_ ? std::min(tl_sel_anchor_tick_, tl_cursor_tick_) : 0;
        const Tick end_t = bar_tick + timelineKbdStepTicks();
        selectClipsInTimeRange(std::min(start_t, bar_tick), std::max(start_t + timelineKbdStepTicks(), end_t));
    } else if (chosen == sel_loop_act) {
        selectClipsInTimeRange(song_.loop_start_tick, song_.loop_end_tick);
    } else if (chosen == loop_from_sel_act) {
        Tick lo = 0;
        Tick hi = 0;
        int lvr = 0;
        int hvr = 0;
        if (timelineRangeBounds(lo, hi, lvr, hvr) && hi > lo) {
            song_.loop_range_enabled = true;
            song_.loop_start_tick = lo;
            song_.loop_end_tick = hi;
            syncLoopRangeFromSong();
            emit loopRangeChanged(true, lo, hi);
            if (canvas_) canvas_->update();
        }
    } else if (chosen == clear_sel_act) {
        clearTimelineRangeSelection();
    }
}

}  // namespace midiseq::gui

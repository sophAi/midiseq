#pragma once

#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QSizePolicy>
#include <QWidget>

#include <algorithm>

namespace midiseq::gui {

// Horizontal single-row toolbar wrapped in a QScrollArea with zero minimum
// width hint so wide toolbars never lock parent QTabWidget/QSplitter panes.
// When space is sufficient, no scrollbar appears and zero extra height is used;
// when narrowed, a compact horizontal scrollbar lets every control stay reachable.
class ScrollableToolbar : public QScrollArea {
public:
    explicit ScrollableToolbar(QWidget* parent = nullptr) : QScrollArea(parent) {
        setFrameShape(QFrame::NoFrame);
        setWidgetResizable(true);
        setFocusPolicy(Qt::NoFocus);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setMinimumWidth(0);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setStyleSheet(QStringLiteral(
            "QScrollArea { background: transparent; border: none; }"
            "QScrollBar:horizontal { height: 7px; background: rgba(30, 36, 45, 190); "
            "border: none; border-radius: 3px; margin: 0px; }"
            "QScrollBar::handle:horizontal { background: rgba(66, 153, 225, 175); "
            "border-radius: 3px; min-width: 24px; margin: 0px; }"
            "QScrollBar::handle:horizontal:hover { background: rgba(79, 195, 247, 230); }"
            "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; height: 0px; border: none; background: none; }"
            "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"));

        content_ = new QWidget(this);
        content_->setMinimumWidth(0);
        layout_ = new QHBoxLayout(content_);
        layout_->setContentsMargins(0, 0, 0, 0);
        layout_->setSpacing(4);
        setWidget(content_);

        if (auto* hbar = horizontalScrollBar()) {
            hbar->installEventFilter(this);
        }
    }

    QWidget* contentWidget() const noexcept { return content_; }
    QHBoxLayout* contentLayout() const noexcept { return layout_; }

    QSize minimumSizeHint() const override {
        return QSize(0, computeTotalHeight());
    }

    QSize sizeHint() const override {
        const int w = content_ ? content_->sizeHint().width() : 0;
        return QSize(w, computeTotalHeight());
    }

protected:
    bool eventFilter(QObject* obj, QEvent* ev) override {
        if (obj == horizontalScrollBar() &&
            (ev->type() == QEvent::Show || ev->type() == QEvent::Hide)) {
            syncHeight();
        }
        return QScrollArea::eventFilter(obj, ev);
    }

    void resizeEvent(QResizeEvent* ev) override {
        QScrollArea::resizeEvent(ev);
        syncHeight();
    }

    void showEvent(QShowEvent* ev) override {
        QScrollArea::showEvent(ev);
        syncHeight();
    }

private:
    int computeTotalHeight() const {
        const int inner_h = std::max(24, content_ ? content_->sizeHint().height() : 28);
        const QScrollBar* hbar = horizontalScrollBar();
        const int sb_h = (hbar && hbar->isVisible()) ? std::max(7, hbar->sizeHint().height()) : 0;
        return inner_h + sb_h;
    }

    void syncHeight() {
        const int h = computeTotalHeight();
        if (height() != h || minimumHeight() != h || maximumHeight() != h) {
            setFixedHeight(h);
            updateGeometry();
        }
    }

    QWidget* content_ = nullptr;
    QHBoxLayout* layout_ = nullptr;
};

}  // namespace midiseq::gui

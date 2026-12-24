#include "KittyTabBar.hpp"

#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTabBar>
#include <QWheelEvent>

namespace zephyr::gui {

namespace {
constexpr int kSlant = 9;     // width of the powerline arrow
constexpr int kMaxTabW = 240;
} // namespace

KittyTabBar::KittyTabBar(QTabBar* model, QWidget* parent) : QWidget(parent), model_(model) {
    setObjectName(QStringLiteral("KittyTabBar"));
    QFont f = font();
    f.setPointSizeF(std::max(8.0, f.pointSizeF() - 0.5));
    setFont(f);
    setFixedHeight(QFontMetrics(f).height() + 8);
    connect(model_, &QTabBar::currentChanged, this, [this]() { sync(); });
    connect(model_, &QTabBar::tabMoved, this, [this]() { sync(); });
}

QSize KittyTabBar::sizeHint() const { return {400, height()}; }

void KittyTabBar::setColors(const QColor& bg, const QColor& fg, const QColor& accent) {
    bg_ = bg;
    fg_ = fg;
    accent_ = accent;
    update();
}

void KittyTabBar::sync() {
    setVisible(always_visible_ || model_->count() >= 2); // kitty: tab_bar_min_tabs 2
    update();
}

void KittyTabBar::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor base = bg_.lightness() < 128 ? bg_.darker(125) : bg_.darker(108);
    QColor bar = base;
    bar.setAlpha(bg_.alpha());
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(rect(), bar);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);

    const int h = height();
    const int n = model_->count();
    rects_.resize(n);
    const int avail = width() - 8;
    const int per = n ? std::min(kMaxTabW, std::max(60, avail / n)) : kMaxTabW;
    int x = 0;
    for (int i = 0; i < n; ++i) {
        const bool active = i == model_->currentIndex();
        QFont f = font();
        f.setBold(active);
        f.setItalic(!active);
        const QFontMetrics tfm(f);
        QString label = QStringLiteral("%1 %2").arg(i + 1).arg(model_->tabText(i));
        const int max_text = std::max(16, per - 2 * kSlant - 14);
        if (tfm.horizontalAdvance(label) > max_text) label = tfm.elidedText(label, Qt::ElideMiddle, max_text);
        const int w = tfm.horizontalAdvance(label) + 2 * kSlant + 16;
        rects_[i] = QRect(x, 0, w, h);

        const QColor fill = active ? accent_ : bar.lighter(bg_.lightness() < 128 ? 160 : 92);
        QPainterPath path;
        path.moveTo(x, 0);
        path.lineTo(x + w - kSlant, 0);
        path.lineTo(x + w, h / 2.0);
        path.lineTo(x + w - kSlant, h);
        path.lineTo(x, h);
        if (i > 0) path.lineTo(x + kSlant, h / 2.0); // notch where the previous arrow sits
        path.closeSubpath();
        p.fillPath(path, fill);

        p.setFont(f);
        QColor text = active ? (accent_.lightness() > 140 ? QColor(20, 20, 28) : QColor(250, 250, 252)) : fg_;
        if (!active) text.setAlpha(170);
        p.setPen(text);
        p.drawText(QRect(x + kSlant + 6, 0, w - kSlant - 6, h), Qt::AlignVCenter | Qt::AlignLeft, label);
        x += w - kSlant + 2;
    }
}

int KittyTabBar::tabAt(const QPoint& pos) const {
    for (int i = 0; i < rects_.size(); ++i)
        if (rects_[i].contains(pos)) return i;
    return -1;
}

void KittyTabBar::mousePressEvent(QMouseEvent* e) {
    const int i = tabAt(e->position().toPoint());
    if (e->button() == Qt::LeftButton) {
        if (i >= 0) model_->setCurrentIndex(i);
        else emit emptyAreaPressed();
    }
}

void KittyTabBar::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() == Qt::MiddleButton) {
        const int i = tabAt(e->position().toPoint());
        if (i >= 0) emit closeRequested(i);
    }
}

void KittyTabBar::mouseDoubleClickEvent(QMouseEvent* e) {
    if (tabAt(e->position().toPoint()) < 0) emit newTabRequested();
}

void KittyTabBar::wheelEvent(QWheelEvent* e) {
    const int n = model_->count();
    if (n < 2) return;
    const int step = e->angleDelta().y() > 0 ? -1 : 1;
    model_->setCurrentIndex((model_->currentIndex() + step + n) % n);
}

void KittyTabBar::contextMenuEvent(QContextMenuEvent* e) {
    const int i = tabAt(e->pos());
    if (i >= 0) emit contextMenuRequested(i, e->globalPos());
}

} // namespace zephyr::gui

#pragma once
// src/gui/KittyTabBar.hpp
//
// A slim, kitty-style tab bar painted at the bottom of the window:
// powerline-shaped tabs drawn with QPainter (no Nerd Font needed), shown
// only when there are two or more tabs. It is a view over a hidden
// QTabBar, which stays the single source of truth for tab order/titles.

#include <QWidget>

class QTabBar;

namespace zephyr::gui {

class KittyTabBar : public QWidget {
    Q_OBJECT
public:
    KittyTabBar(QTabBar* model, QWidget* parent = nullptr);

    // Re-reads the model (titles, count, current) and repaints.
    void sync();
    void setColors(const QColor& bg, const QColor& fg, const QColor& accent);
    void setAlwaysVisible(bool always) { always_visible_ = always; sync(); }
    QSize sizeHint() const override;

signals:
    void closeRequested(int index);
    void newTabRequested();
    void contextMenuRequested(int index, const QPoint& global_pos);
    void emptyAreaPressed(); // for window dragging in frameless mode

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;

private:
    int tabAt(const QPoint& pos) const;

    QTabBar* model_;
    QVector<QRect> rects_;
    QColor bg_{0x1e, 0x1e, 0x2e}, fg_{0xcd, 0xd6, 0xf4}, accent_{0x8b, 0x7c, 0xf6};
    bool always_visible_ = false;
};

} // namespace zephyr::gui

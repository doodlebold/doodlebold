#pragma once

#include "ui/Theme.h"

#include <QColor>
#include <QWidget>

class QLabel;
class QPainter;

namespace doodlebold {

// The main window puts one in each dock, round the panel it holds; the panel itself is unchanged. A collapsible card has ‹ at
// its title's right, which asks to collapse it; collapsed, it is a bar of its own width with › at the top and its name on its
// side, a click on it asking to open it again. The main window does what is asked (MainWindow::collapseColumn).
class PanelCard : public QWidget {
    Q_OBJECT
public:
    // px: the collapsed bar, as the mock's, wide enough for › and the name on its side in the overline type.
    static constexpr Theme::Px kCollapsedBar{28};  // component metric: a collapsed panel's bar's width

    PanelCard(const QString& title, QWidget* content, QWidget* parent = nullptr);

    QWidget* content() const { return m_content; }
    QRect cardRect() const;
    QSize chrome() const;
    // Extra room round the card, for a card at an edge of the window's panel area: the gap there is as wide as the gap between
    // two cards. The card and its content move in; the widget keeps its size.
    void setEdgeGap(const QMargins& gap);

    // The card's edge in a colour of its own, wider: the timeline's, while it is a composite's. An invalid one is the usual edge.
    void setOutline(const QColor& colour);

    void setCollapsible(bool collapsible);
    bool isCollapsed() const { return m_collapsed; }
    // The bar's width with the gap round it: a collapsed card's whole width.
    static int collapsedWidth();
    void setCollapsed(bool collapsed);
    // Where ‹ is drawn on an open collapsible card, and the bar on a collapsed one; empty when not shown.
    QRect collapseRect() const;
    QRect barRect() const;

signals:
    void collapseRequested();
    void openRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    bool event(QEvent* event) override;

private:
    void paintChevron(QPainter& p, const QRect& r, bool opens) const;
    void paintBar(QPainter& p) const;

    QWidget* m_content;
    QLabel* m_title;
    QMargins m_edge;
    QColor m_outline;
    bool m_collapsible = false;
    bool m_collapsed = false;
};

}

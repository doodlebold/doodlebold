#include "ScreenshotSupport.h"
#include "core/brush/BrushSettings.h"
#include "ui/ColumnDivider.h"
#include "ui/DoodleboldStyle.h"
#include "ui/MainWindow.h"
#include "ui/PanelCard.h"
#include "ui/Theme.h"
#include "ui/panels/ColorPanel.h"
#include "ui/panels/ToolPanel.h"
#include "ui/panels/ToolParameters.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDockWidget>
#include <QGridLayout>
#include <QMdiSubWindow>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QToolButton>

#include <gtest/gtest.h>

#include <memory>

using namespace doodlebold;

namespace {

void settle() {
    for (int i = 0; i < 8; ++i) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    }
}

class PanelDividerTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        open();
    }
    void TearDown() override { window.reset(); }
    void open() {
        window = std::make_unique<MainWindow>();
        window->resize(test::px(1400), test::px(900));
        window->newDocument();
        window->show();
        settle();
    }
    QDockWidget* dock(const char* name) const { return window->findChild<QDockWidget*>(QString::fromLatin1(name)); }
    int width(const char* name) const { return dock(name)->width(); }
    int canvasWidth() const { return window->centralWidget()->width(); }
    QPoint gapCentre() const {
        const QRect nav = dock("navigatorDock")->geometry();
        const QRect color = dock("colorDock")->geometry();
        return {(nav.right() + color.left()) / 2 + 1, nav.center().y()};
    }
    // Sent to what the pointer is over at the press, which then keeps the mouse, as with a real pointer.
    void drag(QPoint from, QPoint to) {
        QWidget* target = window->childAt(from);
        if (!target)
            target = window.get();
        const auto send = [&](QEvent::Type type, QPoint p, Qt::MouseButton button, Qt::MouseButtons buttons) {
            const QPoint local = target->mapFrom(window.get(), p);
            QMouseEvent e(type, QPointF(local), QPointF(target->mapToGlobal(local)), button, buttons, Qt::NoModifier);
            QApplication::sendEvent(target, &e);
            settle();
        };
        send(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        send(QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton);
        send(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
    }
    void dragGapBy(int dx) { drag(gapCentre(), gapCentre() + QPoint(dx, 0)); }
    void expectColumnsDoNotOverlap() {
        EXPECT_LE(dock("navigatorDock")->geometry().right(), dock("colorDock")->geometry().left());
        EXPECT_LE(dock("colorDock")->geometry().right(), window->centralWidget()->geometry().left());
        EXPECT_GE(dock("navigatorDock")->width(), dock("layersDock")->minimumSizeHint().width());
        EXPECT_EQ(dock("navigatorDock")->width(), dock("layersDock")->width());
        EXPECT_EQ(dock("colorDock")->width(), dock("toolsDock")->width());
    }
    PanelCard* card(const char* name) const { return static_cast<PanelCard*>(dock(name)->widget()); }
    void clickAt(QWidget* w, QPoint pos) {
        for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton);
            QMouseEvent e(type, QPointF(pos), QPointF(w->mapToGlobal(pos)), Qt::LeftButton, held, Qt::NoModifier);
            QApplication::sendEvent(w, &e);
        }
        settle();
    }
    // Both cards of a column are bars, the column as wide as one.
    void expectCollapsed(const char* top, const char* bottom) {
        EXPECT_TRUE(card(top)->isCollapsed());
        EXPECT_TRUE(card(bottom)->isCollapsed());
        EXPECT_EQ(width(top), PanelCard::collapsedWidth());
        EXPECT_EQ(width(bottom), PanelCard::collapsedWidth());
    }
    void expectOpen(const char* top, const char* bottom, int columnWidth) {
        EXPECT_FALSE(card(top)->isCollapsed());
        EXPECT_FALSE(card(bottom)->isCollapsed());
        EXPECT_EQ(width(top), columnWidth);
        EXPECT_EQ(width(bottom), columnWidth);
    }
    QTemporaryDir settingsDir;
    std::unique_ptr<MainWindow> window;
};

}

// px: how far a card's least width may come from its asked width at a UI size other than 100 %. Each part of its widest row
// rounds to whole px on its own: at 75 % the Navigator card's least width comes 2 px over and the tools card's 3; at 100 and
// 150 % neither does. The card opens at its asked width or its least width, whichever is wider.
constexpr int kColumnRounding = 3;

// 90 % of the 238 px it opened at, as asked on 2026-12-16: the Navigator and Layers card opens 206 px wide (the 214 px column
// less its 4 px card gaps then), which is also as narrow as it goes. The Scale and Angle bars gave up the width; every Layers
// control still fits inside the column.
TEST_F(PanelDividerTest, NavigatorCardIs206Wide) {
    constexpr int kCard = 206;
    EXPECT_NEAR(card("navigatorDock")->cardRect().width(), test::px(kCard), kColumnRounding);
    EXPECT_EQ(width("navigatorDock"), dock("navigatorDock")->minimumSizeHint().width()) << "as narrow as it goes";
    EXPECT_LE(dock("layersDock")->minimumSizeHint().width(), width("navigatorDock"));
    QDockWidget* layers = dock("layersDock");
    for (QWidget* w : layers->findChildren<QWidget*>()) {
        if (!w->isVisibleTo(layers) || !(qobject_cast<QAbstractButton*>(w) || qobject_cast<QComboBox*>(w)))
            continue;
        const QRect at(w->mapTo(layers, QPoint(0, 0)), w->size());
        EXPECT_LE(at.right(), layers->width() - 1) << w->objectName().toStdString();
    }
}

// The workspace had 4 px at the window's left edge, 9 at its right, 14 between two cards and 19 between them and the canvas. One
// gap now, Theme::kWorkspaceGap, everywhere: the panels' cards and the canvas card (drawn frameMargin() inside its window).
TEST_F(PanelDividerTest, WorkspaceGapsAreEven) {
    const auto inWindow = [this](const PanelCard* c) {
        return QRect(c->mapTo(window.get(), c->cardRect().topLeft()), c->cardRect().size());
    };
    const QRect nav = inWindow(card("navigatorDock")), layers = inWindow(card("layersDock"));
    const QRect color = inWindow(card("colorDock")), tools = inWindow(card("toolsDock"));
    auto* canvasWindow = window->findChild<QMdiSubWindow*>();
    ASSERT_TRUE(canvasWindow);
    const int frame = DoodleboldStyle::frameMargin();
    const QRect canvas(canvasWindow->mapTo(window.get(), QPoint(frame, frame)), canvasWindow->size() - QSize(2 * frame, 2 * frame));
    const int gap = Theme::kWorkspaceGap;
    EXPECT_EQ(nav.left(), gap) << "the window's left edge";
    EXPECT_EQ(color.left() - nav.right() - 1, gap) << "between two columns";
    EXPECT_EQ(layers.top() - nav.bottom() - 1, gap) << "between two cards of a column";
    EXPECT_EQ(tools.top() - color.bottom() - 1, gap) << "between two cards of a column";
    EXPECT_EQ(nav.top() - window->centralWidget()->y(), gap) << "the bars above";
    EXPECT_EQ(canvas.left() - color.right() - 1, gap) << "the canvas";
    EXPECT_EQ(window->width() - canvas.right() - 1, gap) << "the window's right edge";
    EXPECT_EQ(canvas.top(), nav.top());
}

// 90 % of the 306 px it opened at, as asked on 2026-12-16 (mock part 9): the colour and tools card opens 267 px wide (the 275 px
// column less its 4 px card gaps then), which is also as narrow as it goes. The Shape buttons are 20 px with a 12 px disc, 2 px apart, still in one row; the label column is 81
// px, and every label shown for any tool fits it (a wider one would widen the column). Reserve and Recall Settings are stacked,
// so the Shape row sets the least width. The colour panel needs no scroll bar.
TEST_F(PanelDividerTest, ToolsCardIs267Wide) {
    constexpr int kCard = 267, kButton = 20, kIcon = 12, kButtonGap = 2, kLabels = 81;
    EXPECT_NEAR(card("toolsDock")->cardRect().width(), test::px(kCard), kColumnRounding);
    EXPECT_EQ(width("colorDock"), dock("toolsDock")->minimumSizeHint().width()) << "as narrow as it goes";

    const QDockWidget* tools = dock("toolsDock");
    std::vector<QToolButton*> shapes;
    for (int i = 0; i < kEdgePresets; ++i)
        shapes.push_back(tools->findChild<QToolButton*>(QStringLiteral("edgeButton%1").arg(i)));
    for (std::size_t i = 0; i < shapes.size(); ++i) {
        ASSERT_TRUE(shapes[i]);
        EXPECT_EQ(shapes[i]->size(), QSize(test::px(kButton), test::px(kButton))) << i;
        EXPECT_EQ(shapes[i]->iconSize(), QSize(test::px(kIcon), test::px(kIcon))) << i;
        if (i > 0) {
            EXPECT_EQ(shapes[i]->x() - (shapes[i - 1]->geometry().right() + 1), test::px(kButtonGap)) << i;
            EXPECT_EQ(shapes[i]->y(), shapes[0]->y()) << "one row";
        }
    }
    EXPECT_LE(shapes.back()->mapTo(tools, QPoint(shapes.back()->width(), 0)).x(), tools->width());

    auto* parameters = window->findChild<ToolPanel*>()->parameters();
    int labelColumns = 0;
    for (const QGridLayout* grid : parameters->findChildren<QGridLayout*>())
        for (int column = 0; column < std::min(grid->columnCount(), 2); ++column)
            if (const int least = grid->columnMinimumWidth(column); least > 0) {
                EXPECT_EQ(least, test::px(kLabels)) << "a label wider than the column, in column " << column;
                ++labelColumns;
            }
    EXPECT_GT(labelColumns, 0);
    EXPECT_EQ(parameters->minimumSizeHint().width(),
              parameters->findChild<QWidget*>(QStringLiteral("edgeGroup"))->minimumSizeHint().width())
        << "the Shape row sets the least width";

    // Reserve Settings above Recall Settings, each the column's width, the comfortable row gap apart.
    constexpr int kButtonsGap = 8;
    const auto* reserve = parameters->findChild<QPushButton*>(QStringLiteral("reserveButton"));
    const auto* recall = parameters->findChild<QPushButton*>(QStringLiteral("recallButton"));
    ASSERT_TRUE(reserve && recall);
    EXPECT_EQ(recall->y() - (reserve->geometry().bottom() + 1), test::px(kButtonsGap));
    EXPECT_EQ(reserve->width(), parameters->width());
    EXPECT_EQ(recall->width(), parameters->width());

    for (const QScrollArea* scroll : dock("colorDock")->findChildren<QScrollArea*>()) {
        EXPECT_FALSE(scroll->verticalScrollBar()->isVisible());
        EXPECT_FALSE(scroll->horizontalScrollBar()->isVisible());
    }
}

TEST_F(PanelDividerTest, DragRightWidensColumn) {
    const int navigator = width("navigatorDock"), color = width("colorDock"), canvas = canvasWidth();
    dragGapBy(80);
    EXPECT_EQ(width("navigatorDock"), navigator + 80);
    EXPECT_EQ(width("colorDock"), color);
    EXPECT_EQ(canvasWidth(), canvas - 80);
    expectColumnsDoNotOverlap();
}

TEST_F(PanelDividerTest, DragLeftStopsAtLeast) {
    const int navigator = width("navigatorDock"), color = width("colorDock"), canvas = canvasWidth();
    dragGapBy(120);
    dragGapBy(-50);
    EXPECT_EQ(width("navigatorDock"), navigator + 70);
    EXPECT_EQ(canvasWidth(), canvas - 70);
    const int least = std::max(dock("navigatorDock")->minimumSizeHint().width(), dock("layersDock")->minimumSizeHint().width());
    // Past the least width, but not so far that it collapses (FarDragCollapsesColumn).
    dragGapBy(-(width("navigatorDock") - least) - least / 4);
    EXPECT_EQ(width("navigatorDock"), least);
    EXPECT_EQ(width("colorDock"), color);
    expectColumnsDoNotOverlap();
}

TEST_F(PanelDividerTest, CanvasKeepsItsLeastWidth) {
    const int color = width("colorDock");
    dragGapBy(3000);
    EXPECT_EQ(width("colorDock"), color);
    EXPECT_GE(canvasWidth(), window->centralWidget()->minimumSizeHint().width());
    EXPECT_GT(width("navigatorDock"), 500);
    expectColumnsDoNotOverlap();
}

TEST_F(PanelDividerTest, GapShowsResizeCursor) {
    const QPoint centre = gapCentre();
    const int cardGap = Theme::metric(Theme::Metric::CardGap);
    const int from = dock("navigatorDock")->geometry().right() + 1 - cardGap;
    const int to = dock("colorDock")->geometry().left() + cardGap - 1;
    for (int x = from; x <= to; ++x) {
        QWidget* under = window->childAt(x, centre.y());
        EXPECT_NE(qobject_cast<ColumnDivider*>(under), nullptr) << "x " << x;
        if (under) {
            EXPECT_EQ(under->cursor().shape(), Qt::SplitHCursor) << "x " << x;
        }
    }
    const int navigator = width("navigatorDock");
    drag({from, centre.y()}, {from + 30, centre.y()});
    EXPECT_EQ(width("navigatorDock"), navigator + 30);
    EXPECT_NE(qobject_cast<ColumnDivider*>(window->childAt(gapCentre())), nullptr) << "the divider follows the gap";
}

TEST_F(PanelDividerTest, DividerStaysOnTop) {
    window->command(QStringLiteral("window.show.layerPanel"))->setChecked(false);
    settle();
    window->command(QStringLiteral("window.show.layerPanel"))->setChecked(true);
    window->resize(test::px(1300), test::px(800));
    settle();
    EXPECT_NE(qobject_cast<ColumnDivider*>(window->childAt(gapCentre())), nullptr);
}

TEST_F(PanelDividerTest, RightSideGapSetsWidth) {
    window->command(QStringLiteral("window.navigatorLayerRight"))->setChecked(true);
    window->command(QStringLiteral("window.colorToolRight"))->setChecked(true);
    settle();
    ASSERT_LT(dock("navigatorDock")->x(), dock("colorDock")->x());
    const int navigator = width("navigatorDock"), color = width("colorDock"), canvas = canvasWidth();
    dragGapBy(-60);
    EXPECT_EQ(width("colorDock"), color + 60);
    EXPECT_EQ(width("navigatorDock"), navigator);
    EXPECT_EQ(canvasWidth(), canvas - 60);
}

TEST_F(PanelDividerTest, ColumnsOnOppositeSidesHaveNoDivider) {
    window->command(QStringLiteral("window.colorToolRight"))->setChecked(true);
    settle();
    EXPECT_FALSE(window->findChild<ColumnDivider*>()->isVisible());
    window->command(QStringLiteral("window.colorToolRight"))->setChecked(false);
    settle();
    EXPECT_TRUE(window->findChild<ColumnDivider*>()->isVisible());
}

TEST_F(PanelDividerTest, WithOneColumnHiddenThereIsNoDivider) {
    window->command(QStringLiteral("window.show.colorPanel"))->setChecked(false);
    window->command(QStringLiteral("window.show.toolPanel"))->setChecked(false);
    settle();
    EXPECT_FALSE(window->findChild<ColumnDivider*>()->isVisible());
}

TEST_F(PanelDividerTest, TheWidthSurvivesARestart) {
    const int start = width("navigatorDock");
    dragGapBy(90);
    const int navigator = width("navigatorDock"), color = width("colorDock");
    ASSERT_EQ(navigator, start + 90);
    window->close();
    window.reset();
    open();
    EXPECT_EQ(width("navigatorDock"), navigator);
    EXPECT_EQ(width("colorDock"), color);
    expectColumnsDoNotOverlap();
}

TEST_F(PanelDividerTest, ShownViewKeepsDragWidth) {
    const QString view = QStringLiteral("window.show.") + ColorPanel::viewId(ColorView(1));
    QAction* toggle = window->command(view);
    ASSERT_NE(toggle, nullptr);
    const bool shown = toggle->isChecked();
    toggle->setChecked(!shown);
    settle();
    toggle->setChecked(shown);
    settle();
    const int start = width("navigatorDock");
    dragGapBy(70);
    const int navigator = width("navigatorDock");
    ASSERT_EQ(navigator, start + 70);
    toggle->setChecked(!shown);
    settle();
    toggle->setChecked(shown);
    settle();
    EXPECT_EQ(width("navigatorDock"), navigator);
}

TEST_F(PanelDividerTest, LineTradesHeights) {
    const QRect navigator = dock("navigatorDock")->geometry();
    const QRect layers = dock("layersDock")->geometry();
    const QPoint line(navigator.center().x(), (navigator.bottom() + layers.top()) / 2 + 1);
    drag(line, line + QPoint(0, 60));
    EXPECT_EQ(dock("navigatorDock")->height(), navigator.height() + 60);
    EXPECT_EQ(dock("layersDock")->height(), layers.height() - 60);
    EXPECT_EQ(width("navigatorDock"), navigator.width());
}

// A column dragged by the gap far past its least width (under half of it) collapses whole, each card its own bar; the canvas
// takes the room. A bar's › opens the column at the width it had.
TEST_F(PanelDividerTest, FarDragCollapsesColumn) {
    dragGapBy(40);
    const int navigator = width("navigatorDock"), color = width("colorDock"), canvas = canvasWidth();
    dragGapBy(-navigator);
    expectCollapsed("navigatorDock", "layersDock");
    EXPECT_EQ(width("colorDock"), color);
    EXPECT_EQ(canvasWidth(), canvas + navigator - PanelCard::collapsedWidth());
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("round3_collapsed_navigator_column")));
    clickAt(card("layersDock"), card("layersDock")->barRect().center());
    expectOpen("navigatorDock", "layersDock", navigator);
    EXPECT_EQ(width("colorDock"), color);
    EXPECT_EQ(canvasWidth(), canvas);
}

// Qt's line between the colour column and the canvas, dragged far past the column's least width, collapses that column.
TEST_F(PanelDividerTest, CanvasLineDragCollapses) {
    const int color = width("colorDock"), navigator = width("navigatorDock");
    const QRect tools = dock("toolsDock")->geometry();
    const QPoint line((tools.right() + window->centralWidget()->geometry().left()) / 2 + 1, tools.center().y());
    ASSERT_EQ(window->childAt(line), nullptr) << "Qt's own line, on the window";
    drag(line, line - QPoint(color, 0));
    expectCollapsed("colorDock", "toolsDock");
    EXPECT_EQ(width("navigatorDock"), navigator);
    clickAt(card("colorDock"), card("colorDock")->barRect().center());
    expectOpen("colorDock", "toolsDock", color);
}

// ‹ on a card's title collapses its column; a bar's › opens it.
TEST_F(PanelDividerTest, ChevronCollapsesColumn) {
    const int color = width("colorDock");
    ASSERT_FALSE(card("toolsDock")->collapseRect().isEmpty());
    clickAt(card("toolsDock"), card("toolsDock")->collapseRect().center());
    expectCollapsed("colorDock", "toolsDock");
    EXPECT_TRUE(card("toolsDock")->collapseRect().isEmpty());
    EXPECT_FALSE(card("navigatorDock")->isCollapsed());
    clickAt(card("colorDock"), card("colorDock")->barRect().center());
    expectOpen("colorDock", "toolsDock", color);
}

// A collapsed column is kept with the layout: it comes back collapsed after a restart and opens at the width it had then; the
// columns moved to the other side keep it collapsed; Reset Panel Layout opens it.
TEST_F(PanelDividerTest, ACollapsedColumnIsKeptWithTheLayout) {
    dragGapBy(30);
    const int navigator = width("navigatorDock");
    clickAt(card("navigatorDock"), card("navigatorDock")->collapseRect().center());
    expectCollapsed("navigatorDock", "layersDock");
    window->close();
    window.reset();
    open();
    expectCollapsed("navigatorDock", "layersDock");
    window->command(QStringLiteral("window.navigatorLayerRight"))->setChecked(true);
    settle();
    expectCollapsed("navigatorDock", "layersDock");
    window->command(QStringLiteral("window.navigatorLayerRight"))->setChecked(false);
    settle();
    clickAt(card("navigatorDock"), card("navigatorDock")->barRect().center());
    expectOpen("navigatorDock", "layersDock", navigator);

    clickAt(card("navigatorDock"), card("navigatorDock")->collapseRect().center());
    window->close();
    window.reset();
    open();
    expectCollapsed("navigatorDock", "layersDock");
    window->command(QStringLiteral("window.resetPanelLayout"))->trigger();
    settle();
    EXPECT_FALSE(card("navigatorDock")->isCollapsed());
    EXPECT_FALSE(card("layersDock")->isCollapsed());
    EXPECT_GT(width("navigatorDock"), PanelCard::collapsedWidth());
    window->close();
    window.reset();
    open();
    EXPECT_FALSE(card("navigatorDock")->isCollapsed()) << "open after the reset, as it was left";
}

// The Color and Tools column through a collapse, an open and a restart: every panel comes back exactly where it was, and the
// colour views and brush preview shown stay shown. While it is collapsed, the gap still sets the navigator column's width.
TEST_F(PanelDividerTest, ColourColumnRestoresExactly) {
    const char* const names[] = {"navigatorDock", "layersDock", "colorDock", "toolsDock"};
    const auto geometries = [&] {
        std::vector<QRect> out;
        for (const char* n : names)
            out.push_back(dock(n)->geometry());
        return out;
    };
    const auto shownNow = [&] {
        std::vector<bool> out;
        for (const QString& id : {QStringLiteral("brushPreview"), ColorPanel::viewId(ColorView(0)), ColorPanel::viewId(ColorView(1)),
                                  QStringLiteral("colorPanel"), QStringLiteral("toolPanel")})
            if (QAction* a = window->command(QStringLiteral("window.show.") + id))
                out.push_back(a->isChecked());
        return out;
    };
    const std::vector<bool> shown = shownNow();
    const std::vector<QRect> before = geometries();
    clickAt(card("colorDock"), card("colorDock")->collapseRect().center());
    expectCollapsed("colorDock", "toolsDock");
    EXPECT_EQ(shownNow(), shown);
    EXPECT_TRUE(test::saveScreenshot(window->grab(), QStringLiteral("round3_collapsed_colour_column")));

    const int navigator = width("navigatorDock");
    dragGapBy(50);
    EXPECT_EQ(width("navigatorDock"), navigator + 50) << "the gap sets the open column's width";
    dragGapBy(-50);
    EXPECT_EQ(width("navigatorDock"), navigator);

    window->close();
    window.reset();
    open();
    expectCollapsed("colorDock", "toolsDock");
    EXPECT_EQ(shownNow(), shown);
    clickAt(card("toolsDock"), card("toolsDock")->barRect().center());
    EXPECT_EQ(geometries(), before);
    EXPECT_EQ(shownNow(), shown);
    window->close();
    window.reset();
    open();
    EXPECT_EQ(geometries(), before);
}

// With the colour column on the right, Qt's line between the canvas and it, dragged far right, collapses it.
TEST_F(PanelDividerTest, CanvasLineCollapsesRight) {
    window->command(QStringLiteral("window.colorToolRight"))->setChecked(true);
    settle();
    const int color = width("colorDock");
    const QRect tools = dock("toolsDock")->geometry();
    const QPoint line((window->centralWidget()->geometry().right() + tools.left()) / 2, tools.center().y());
    ASSERT_EQ(window->childAt(line), nullptr) << "Qt's own line, on the window";
    drag(line, line + QPoint(color, 0));
    expectCollapsed("colorDock", "toolsDock");
    clickAt(card("colorDock"), card("colorDock")->barRect().center());
    expectOpen("colorDock", "toolsDock", color);
}

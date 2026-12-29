#include "CanvasFrames.h"
#include "core/document/Document.h"
#include "core/document/TransformSession.h"
#include "core/input/TabletStats.h"
#include "core/tools/ToolBox.h"
#include "ui/CanvasView.h"
#include "ui/Theme.h"
#include "ui/panels/BrushPreviewStrip.h"
#include "ui/panels/FixedToolPanels.h"
#include "ui/ValueBar.h"
#include "ui/panels/ToolParameters.h"
#include "ui/panels/ToolPanel.h"
#include "ui/panels/ToolTray.h"
#include "ui/tools/SelectionOverlay.h"
#include "ui/tools/SelectionPenTool.h"
#include "ui/tools/SelectionTools.h"
#include "ui/tools/TransformTools.h"
#include "ScreenshotSupport.h"
#include "../SignalCounter.h"

#include <QApplication>
#include <QComboBox>
#include <QListWidget>
#include <QFontDatabase>
#include <QElapsedTimer>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPointingDevice>
#include <QTabletEvent>
#include <QToolButton>

#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <memory>
#include <tuple>
#include <vector>

using namespace doodlebold;
using H = TransformSession::Handle;
using test::SignalCounter;

namespace {

constexpr int kOne = kChannelOne;
const QSize kDoc(200, 150);

// The selection pens paint on a thread of their own and finish once the pen has lifted and it's all painted, on the event loop.
void waitUntilPainted(const Document& doc) {
    // A stroke paints on a thread that gives way to all others. On Windows, with three busy programs to each core, the two strokes of one
    // test took 8 to 30 s together.
    constexpr qint64 kMostWaitMs = 60000;
    QElapsedTimer waited;
    waited.start();
    while (doc.isPainting() && waited.elapsed() < kMostWaitMs)
        QCoreApplication::processEvents();
}

// A canvas of 800 × 600 on a 200 × 150 document at 100 %, centred: document point d is at widget point d + (300, 225).
struct Rig {
    Rig() : doc(kDoc, Qt::white), canvas(&doc, &stats) {
        canvas.setToolBox(&tools);
        canvas.resize(800, 600);
        canvas.resetView();
        FixedToolOptions o = tools.fixedOptions();
        o.marquee.cutAndMove = false;  // plain drags select; the tests that move turn it on
        o.wand.antialias = false;      // exact pixel counts
        o.lasso.antialias = false;
        tools.setFixedOptions(o);
        BrushOptions b = tools.options();
        b.stabilizer = StabilizerLevel{0};  // freehand lasso paths exactly as sent; the smoothing test turns it on
        tools.setOptions(b);
    }

    static QPointF w(const QPointF& d) { return d + QPointF(300, 225); }

    void send(QEvent::Type type, const QPointF& at, Qt::KeyboardModifiers mods = {}, bool down = true,
              Qt::MouseButton button = Qt::LeftButton) {
        const QPointF widget = w(at);
        QMouseEvent e(type, widget, widget, button, down ? button : Qt::NoButton, mods);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    void press(const QPointF& at, Qt::KeyboardModifiers m = {}) { send(QEvent::MouseButtonPress, at, m); }
    void move(const QPointF& at, Qt::KeyboardModifiers m = {}) { send(QEvent::MouseMove, at, m); }
    void release(const QPointF& at, Qt::KeyboardModifiers m = {}) { send(QEvent::MouseButtonRelease, at, m, false); }
    void doubleClick(const QPointF& at) { send(QEvent::MouseButtonDblClick, at); }
    void click(const QPointF& at, Qt::KeyboardModifiers m = {}) {
        press(at, m);
        release(at, m);
    }
    void drag(const QPointF& from, const QPointF& to, Qt::KeyboardModifiers m = {}) {
        press(from, m);
        for (int i = 1; i <= 4; ++i)
            move(from + (to - from) * (i / 4.0), m);
        release(to, m);
    }
    void key(int k, Qt::KeyboardModifiers m = {}) {
        QKeyEvent e(QEvent::KeyPress, k, m);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    void keyUp(int k, Qt::KeyboardModifiers m = {}) {
        QKeyEvent e(QEvent::KeyRelease, k, m);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    void pen(QEvent::Type type, const QPointF& at) {
        const bool up = type == QEvent::TabletRelease;
        const QPointF widget = w(at);
        QTabletEvent e(type, &stylus, widget, widget, up ? 0.0 : kPenPressure, 0, 0, 0, 0, 0, Qt::NoModifier, Qt::LeftButton,
                       up ? Qt::NoButton : Qt::LeftButton);
        QCoreApplication::sendEvent(&canvas, &e);
    }
    // A press, moves through `wobble` (offsets from the press) and a release at the last of them, with the mouse or the pen.
    void tap(const QPointF& at, const std::vector<QPointF>& wobble, bool withPen, Qt::KeyboardModifiers m = {}) {
        withPen ? pen(QEvent::TabletPress, at) : press(at, m);
        for (const QPointF& d : wobble)
            withPen ? pen(QEvent::TabletMove, at + d) : move(at + d, m);
        const QPointF last = at + (wobble.empty() ? QPointF() : wobble.back());
        withPen ? pen(QEvent::TabletRelease, last) : release(last, m);
        if (withPen)
            stats.setProximity(false, InputDeviceInfo{});
    }

    void marquee(QPoint a, QPoint b, Qt::KeyboardModifiers m = {}) { drag(QPointF(a) + QPointF(.5, .5), QPointF(b) + QPointF(.5, .5), m); }

    void use(FixedTool t) { tools.setFixedTool(t); }
    void paint(const QRect& r, const QColor& c) {
        doc.paintTarget(doc.currentLayerId()).value()->fill(r, c);
        doc.notifyPixelsChanged(doc.currentLayerId(), r);
    }
    int selected() const {
        int n = 0;
        if (!doc.selection())
            return 0;
        for (int y = 0; y < kDoc.height(); ++y)
            for (int x = 0; x < kDoc.width(); ++x)
                n += doc.selection()->at(x, y) > 0;
        return n;
    }
    int steps() { return doc.undoStack()->count(); }
    QRect content() const { return doc.currentLayer()->pixels.contentBounds(true); }

    // A pen's pressure while it's down: any; the selection tools don't use it.
    static constexpr double kPenPressure = 0.6;

    TabletStats stats;
    Document doc;
    ToolBox tools;
    CanvasView canvas;
    QPointingDevice stylus{QStringLiteral("test pen"),
                           1,
                           QInputDevice::DeviceType::Stylus,
                           QPointingDevice::PointerType::Pen,
                           QInputDevice::Capability::Position | QInputDevice::Capability::Pressure,
                           1,
                           3};
};

// The shortest drag on screen that selects, in widget pixels (the canvas is at 100 %, so in document pixels too).
double dragDistance() {
    return QApplication::startDragDistance();
}

// A tap's wobble: how a hand's tap wanders before the release, as offsets from the press, all short of a drag. Some are sub-pixel,
// as the pen's are; the last is where it lifts.
std::vector<QPointF> tapWobble() {
    // The farthest the wobble goes, as a share of the drag distance: well inside it.
    constexpr double kReachShare = 0.7;
    const double reach = dragDistance() * kReachShare;
    return {QPointF(0.3, 0.2), QPointF(reach, 0.0), QPointF(reach * 0.5, reach * 0.5), QPointF(0.0, reach),
            QPointF(reach * 0.6, reach * 0.4)};
}

}

class SelectionToolsTest : public testing::Test {
protected:
    void SetUp() override { test::applyTheme(); }
};

TEST_F(SelectionToolsTest, FixedRowSwitchesTools) {
    ToolBox tools;
    ToolPanel panel(&tools);
    panel.resize(320, 760);
    panel.show();
    for (FixedTool t : kFixedTools)
        EXPECT_NE(panel.fixedToolButton(t), nullptr);
    EXPECT_TRUE(panel.fixedToolButton(FixedTool::Marquee)->toolTip().contains(QStringLiteral("Marquee")));
    for (FixedTool t : kFixedTools)
        EXPECT_FALSE(panel.fixedToolButton(t)->isChecked());
    EXPECT_TRUE(panel.preview()->isVisibleTo(&panel));

    panel.fixedToolButton(FixedTool::Lasso)->click();
    EXPECT_EQ(tools.fixedTool(), FixedTool::Lasso);
    EXPECT_TRUE(panel.fixedToolButton(FixedTool::Lasso)->isChecked());
    EXPECT_FALSE(panel.fixedToolButton(FixedTool::Marquee)->isChecked());
    EXPECT_TRUE(panel.fixedPanels()->isVisibleTo(&panel));
    EXPECT_FALSE(panel.parameters()->isVisibleTo(&panel));
    EXPECT_FALSE(panel.preview()->isVisibleTo(&panel));
    EXPECT_EQ(panel.fixedPanels()->currentWidget()->objectName(), QStringLiteral("lassoPage"));

    panel.fixedToolButton(FixedTool::MagicWand)->click();
    EXPECT_EQ(panel.fixedPanels()->currentWidget()->objectName(), QStringLiteral("wandPage"));
    panel.fixedToolButton(FixedTool::Hand)->click();
    EXPECT_EQ(panel.fixedPanels()->currentWidget()->objectName(), QStringLiteral("hintPage_hand"));

    tools.selectSlot(tools.currentSlot()).ok();
    EXPECT_FALSE(tools.fixedTool());
    EXPECT_FALSE(panel.fixedToolButton(FixedTool::Hand)->isChecked());
    EXPECT_TRUE(panel.parameters()->isVisibleTo(&panel));
    EXPECT_TRUE(panel.preview()->isVisibleTo(&panel));
}

// The Text tool's font list holds every family the system has, and each row shown is in its own font; a row out of view gets its
// font only as it scrolls in (loading every family's font at once cost each window about 0.57 s).
TEST_F(SelectionToolsTest, FontRowsShowTheirFont) {
    ToolBox tools;
    ToolPanel panel(&tools);
    panel.resize(320, 760);
    panel.show();
    tools.setFixedTool(FixedTool::Text);
    QCoreApplication::processEvents();
    auto* fonts = panel.fixedPanels()->findChild<QListWidget*>(QStringLiteral("textFonts"));
    ASSERT_TRUE(fonts);
    QStringList families;
    for (const QString& family : QFontDatabase::families())
        if (!QFontDatabase::isPrivateFamily(family))
            families << family;
    ASSERT_EQ(fonts->count(), families.size());
    for (int row = 0; row < fonts->count(); ++row)
        ASSERT_EQ(fonts->item(row)->text(), families[row]);
    const auto hasItsFont = [fonts](int row) {
        const QVariant font = fonts->item(row)->data(Qt::FontRole);
        return !font.isNull() && font.value<QFont>().family() == fonts->item(row)->text();
    };
    EXPECT_TRUE(hasItsFont(0));
    const QModelIndex shown = fonts->indexAt(fonts->viewport()->rect().bottomLeft());
    if (shown.isValid() && shown.row() + 1 < fonts->count()) {  // more families than the list shows at once
        EXPECT_TRUE(hasItsFont(shown.row()));
        const int last = fonts->count() - 1;
        EXPECT_FALSE(hasItsFont(last));
        fonts->scrollToBottom();
        QCoreApplication::processEvents();
        EXPECT_TRUE(hasItsFont(last));
    }
}

namespace {

// The Text tool's page shown, with its font list and the field that searches it.
struct FontsPage {
    ToolBox tools;
    ToolPanel panel{&tools};
    QListWidget* fonts = nullptr;
    QLineEdit* search = nullptr;
    QWidget* noMatch = nullptr;

    FontsPage() {
        panel.resize(320, 760);
        panel.show();
        tools.setFixedTool(FixedTool::Text);
        QCoreApplication::processEvents();
        fonts = panel.fixedPanels()->findChild<QListWidget*>(QStringLiteral("textFonts"));
        search = panel.fixedPanels()->findChild<QLineEdit*>(QStringLiteral("textFontSearch"));
        noMatch = panel.fixedPanels()->findChild<QWidget*>(QStringLiteral("textFontsNoMatch"));
    }
    void type(const QString& text) {
        search->setText(text);
        QCoreApplication::processEvents();
    }
    bool hasItsFont(int row) const {
        const QVariant font = fonts->item(row)->data(Qt::FontRole);
        return !font.isNull() && font.value<QFont>().family() == fonts->item(row)->text();
    }
    // The last font's name in the other case, so it matches only by ignoring case: a font out of view as the page opens.
    QString lastNameOtherCase() const {
        const QString name = fonts->item(fonts->count() - 1)->text();
        return name.toUpper() != name ? name.toUpper() : name.toLower();
    }
};

}

// Typing in the search field keeps only the fonts whose names hold the text, ignoring case. The rows that come into view get their
// fonts, as they do scrolling; the rows hidden keep theirs waiting.
TEST_F(SelectionToolsTest, FontSearchKeepsMatches) {
    FontsPage page;
    ASSERT_TRUE(page.fonts && page.search);
    EXPECT_EQ(page.search->placeholderText(), QStringLiteral("Search fonts"));
    EXPECT_TRUE(page.search->isClearButtonEnabled());
    const int last = page.fonts->count() - 1;
    const QModelIndex inView = page.fonts->indexAt(page.fonts->viewport()->rect().bottomLeft());
    if (!inView.isValid() || inView.row() + 1 >= last)
        GTEST_SKIP() << "too few fonts to fill the list";
    std::vector<int> waiting;  // the rows not yet in their fonts
    for (int row = 0; row < page.fonts->count(); ++row)
        if (!page.hasItsFont(row))
            waiting.push_back(row);
    ASSERT_FALSE(page.hasItsFont(last));
    const QString wanted = page.lastNameOtherCase();
    page.type(wanted);
    int shown = 0;
    for (int row = 0; row < page.fonts->count(); ++row) {
        const bool matches = page.fonts->item(row)->text().contains(wanted, Qt::CaseInsensitive);
        EXPECT_EQ(page.fonts->item(row)->isHidden(), !matches) << page.fonts->item(row)->text().toStdString();
        shown += matches;
    }
    EXPECT_GE(shown, 1);
    EXPECT_TRUE(page.hasItsFont(last)) << "the matching row, now in view, in its own font";
    for (const int row : waiting)
        if (page.fonts->item(row)->isHidden()) {
            EXPECT_FALSE(page.hasItsFont(row)) << "a hidden row's font still waits: " << page.fonts->item(row)->text().toStdString();
        }
    EXPECT_FALSE(page.noMatch->isVisibleTo(page.fonts));
}

// Every font row is as tall as the first row in its own font, as the page opens and after the last family gets its font, whether
// scrolled to or found by a search: Qt sizes the rows by the last one, so they once all grew when it loaded (19 → 24 px here).
TEST_F(SelectionToolsTest, FontRowsKeepOneHeight) {
    const auto expectFirstsHeight = [](const FontsPage& page, const char* when) {
        const int first = page.fonts->sizeHintForIndex(page.fonts->model()->index(0, 0)).height();
        int checked = 0;
        for (int row = 0; row < page.fonts->count(); ++row) {
            const QRect at = page.fonts->visualItemRect(page.fonts->item(row));
            if (page.fonts->item(row)->isHidden() || !at.intersects(page.fonts->viewport()->rect()))
                continue;
            ++checked;
            EXPECT_EQ(at.height(), first) << when << ": " << page.fonts->item(row)->text().toStdString();
        }
        EXPECT_GT(checked, 0) << when;
    };
    {
        FontsPage page;
        ASSERT_TRUE(page.fonts && page.fonts->count() > 1);
        expectFirstsHeight(page, "as the page opens");
        page.fonts->scrollToBottom();
        QCoreApplication::processEvents();
        ASSERT_TRUE(page.hasItsFont(page.fonts->count() - 1));
        expectFirstsHeight(page, "scrolled to the last font");
    }
    FontsPage page;
    ASSERT_TRUE(page.fonts && page.search);
    page.type(page.lastNameOtherCase());
    ASSERT_TRUE(page.hasItsFont(page.fonts->count() - 1));
    expectFirstsHeight(page, "the last font found by a search");
}

// With more matches than the list shows, so it keeps its scroll bar and its size: the rows that slide up into view still get their
// fonts.
TEST_F(SelectionToolsTest, SearchedRowsInViewGetFonts) {
    FontsPage page;
    ASSERT_TRUE(page.fonts && page.search);
    const QModelIndex inView = page.fonts->indexAt(page.fonts->viewport()->rect().bottomLeft());
    if (!inView.isValid())
        GTEST_SKIP() << "too few fonts to fill the list";
    // A letter that hides a row in view and still matches more fonts than the list shows twice over.
    const auto matching = [&](QChar letter) {
        int count = 0;
        bool hidesOneInView = false;
        for (int row = 0; row < page.fonts->count(); ++row) {
            const bool matches = page.fonts->item(row)->text().contains(letter, Qt::CaseInsensitive);
            count += matches;
            hidesOneInView = hidesOneInView || (!matches && row <= inView.row());
        }
        return hidesOneInView ? count : 0;
    };
    QString letter;
    for (char c = 'a'; c <= 'z' && letter.isEmpty(); ++c)
        if (matching(QChar::fromLatin1(c)) > 2 * (inView.row() + 1))
            letter = QChar::fromLatin1(c);
    if (letter.isEmpty())
        GTEST_SKIP() << "no letter matches enough fonts here";
    page.type(letter);
    int shown = 0;
    for (int row = 0; row < page.fonts->count(); ++row) {
        const QRect at = page.fonts->visualItemRect(page.fonts->item(row));
        if (page.fonts->item(row)->isHidden() || !at.intersects(page.fonts->viewport()->rect()))
            continue;
        ++shown;
        EXPECT_TRUE(page.hasItsFont(row)) << page.fonts->item(row)->text().toStdString();
    }
    EXPECT_GT(shown, 0);
}

// With no font's name holding the text, the list says so in muted text.
TEST_F(SelectionToolsTest, FontSearchSaysNoneMatch) {
    FontsPage page;
    ASSERT_TRUE(page.fonts && page.search && page.noMatch);
    EXPECT_FALSE(page.noMatch->isVisibleTo(page.fonts));
    page.type(QStringLiteral("no font is called this"));
    for (int row = 0; row < page.fonts->count(); ++row)
        EXPECT_TRUE(page.fonts->item(row)->isHidden()) << page.fonts->item(row)->text().toStdString();
    EXPECT_TRUE(page.noMatch->isVisibleTo(page.fonts));
    auto* label = qobject_cast<QLabel*>(page.noMatch);
    ASSERT_TRUE(label);
    EXPECT_EQ(label->text(), QStringLiteral("No fonts match"));
    EXPECT_EQ(label->palette().color(label->foregroundRole()), Theme::color(Theme::Token::TextMuted));
}

// Clearing the field shows every font again, and the "No fonts match" line goes.
TEST_F(SelectionToolsTest, ClearingFontSearchShowsAll) {
    FontsPage page;
    ASSERT_TRUE(page.fonts && page.search && page.noMatch);
    page.type(QStringLiteral("no font is called this"));
    page.type(QString());
    for (int row = 0; row < page.fonts->count(); ++row)
        EXPECT_FALSE(page.fonts->item(row)->isHidden()) << page.fonts->item(row)->text().toStdString();
    EXPECT_FALSE(page.noMatch->isVisibleTo(page.fonts));
}

// The chosen font stays chosen while the search hides it, and after: searching chooses nothing.
TEST_F(SelectionToolsTest, FontSearchKeepsChosenFont) {
    FontsPage page;
    ASSERT_TRUE(page.fonts && page.search);
    if (page.fonts->count() < 2)
        GTEST_SKIP() << "needs two fonts";
    QListWidgetItem* item = page.fonts->item(1);  // not the first, which the list starts on
    page.fonts->setCurrentItem(item);
    const QString chosen = item->text();
    ASSERT_EQ(page.tools.fixedOptions().text.font, chosen);
    page.type(page.lastNameOtherCase());
    EXPECT_TRUE(item->isHidden() || chosen.contains(page.search->text(), Qt::CaseInsensitive));
    EXPECT_EQ(page.fonts->currentItem(), item);
    EXPECT_EQ(page.tools.fixedOptions().text.font, chosen);
    page.type(QString());
    EXPECT_EQ(page.fonts->currentItem(), item);
    EXPECT_EQ(page.tools.fixedOptions().text.font, chosen);
}

TEST_F(SelectionToolsTest, PanelsEditTheOptionsAndFollowThem) {
    ToolBox tools;
    ToolPanel panel(&tools);
    panel.resize(320, 760);
    panel.show();
    FixedToolPanels* fp = panel.fixedPanels();
    const auto find = [fp](const char* name) { return fp->findChild<QWidget*>(QString::fromLatin1(name)); };

    tools.setFixedTool(FixedTool::Marquee);
    static_cast<QAbstractButton*>(find("cutAndMoveCheck"))->click();
    EXPECT_FALSE(tools.fixedOptions().marquee.cutAndMove);
    auto* outlineOnly = static_cast<QAbstractButton*>(find("moveOutlineOnlyCheck"));
    EXPECT_FALSE(outlineOnly->isChecked()) << "off by default";
    EXPECT_GT(outlineOnly->y(), find("cutAndMoveCheck")->y()) << "below the first check box";
    outlineOnly->click();
    EXPECT_TRUE(tools.fixedOptions().marquee.moveOutlineOnly);
    static_cast<QAbstractButton*>(find("mode_rotate"))->click();
    EXPECT_EQ(tools.fixedOptions().marquee.transformMode, TransformMode::Rotate);
    auto* final = static_cast<QComboBox*>(find("finalCombo"));
    EXPECT_EQ(final->currentText(), QStringLiteral("Bicubic · Smooth, mid quality"));
    EXPECT_EQ(static_cast<QComboBox*>(find("draggingCombo"))->currentText(), QStringLiteral("Bilinear · Smooth, low quality"));
    EXPECT_EQ(static_cast<QComboBox*>(find("previewCombo"))->currentText(), QStringLiteral("Bicubic · Smooth, mid quality"));
    final->setCurrentIndex(final->findText(QStringLiteral("Lanczos 3 · Sharper, highest quality")));
    emit final->activated(final->currentIndex());
    EXPECT_EQ(tools.fixedOptions().marquee.final, transform::Interpolation::Lanczos3);
    static_cast<ValueBar*>(find("perspectiveBar"))->setValue(40);
    EXPECT_EQ(tools.fixedOptions().marquee.perspective, 40);
    EXPECT_FALSE(find("transformOk")->isEnabled());
    EXPECT_FALSE(find("transformCancel")->isEnabled());
    fp->showTransform(TransformMode::Rotate);
    EXPECT_TRUE(find("transformOk")->isEnabled());

    tools.setFixedTool(FixedTool::Lasso);
    static_cast<QAbstractButton*>(find("lasso_polygonal"))->click();
    EXPECT_EQ(tools.fixedOptions().lasso.mode, LassoMode::Polygonal);
    static_cast<QAbstractButton*>(find("lassoAntialiasCheck"))->click();
    EXPECT_FALSE(tools.fixedOptions().lasso.antialias);

    tools.setFixedTool(FixedTool::MagicWand);
    EXPECT_TRUE(find("transparencyBar")->isVisibleTo(fp));
    EXPECT_FALSE(find("thresholdBar")->isVisibleTo(fp));
    static_cast<QAbstractButton*>(find("wand_similar"))->click();
    EXPECT_EQ(tools.fixedOptions().wand.mode, selection::WandMode::SimilarColour);
    EXPECT_FALSE(find("transparencyBar")->isVisibleTo(fp));
    EXPECT_TRUE(find("thresholdBar")->isVisibleTo(fp));
    static_cast<ValueBar*>(find("thresholdBar"))->setValue(33);
    static_cast<ValueBar*>(find("gapBar"))->setValue(7);
    static_cast<QAbstractButton*>(find("source_merged"))->click();
    static_cast<QAbstractButton*>(find("wandAntialiasCheck"))->click();
    const WandToolOptions& w = tools.fixedOptions().wand;
    EXPECT_EQ(w.colourThreshold, 33);
    EXPECT_EQ(w.gapTolerance, 7);
    EXPECT_EQ(w.source, WandSource::MergedImage);
    EXPECT_FALSE(w.antialias);

    const auto* closeGaps = find("gapBar");
    EXPECT_TRUE(closeGaps->isEnabled());
    static_cast<QAbstractButton*>(find("wand_allSimilar"))->click();
    EXPECT_FALSE(closeGaps->isEnabled()) << "All Similar Colors closes no gaps";
    EXPECT_FALSE(closeGaps->parentWidget()->isEnabled()) << "its label too";
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("tool_panel_wand_all_similar")));
    static_cast<QAbstractButton*>(find("wand_similar"))->click();
    EXPECT_TRUE(closeGaps->isEnabled());

    FixedToolOptions o = tools.fixedOptions();
    o.wand.gapTolerance = 21;
    tools.setFixedOptions(o);
    EXPECT_EQ(static_cast<ValueBar*>(find("gapBar"))->value(), 21);

    for (FixedTool t : {FixedTool::Marquee, FixedTool::Lasso, FixedTool::MagicWand}) {
        tools.setFixedTool(t);
        EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("tool_panel_%1").arg(fixedToolKey(t))));
    }
    // The Smooth Edge choice was left out of the layout and drawn over the Select heading.
    const QWidget* smooth = find("wandAntialiasCheck");
    EXPECT_GT(smooth->y(), find("source_merged")->y()) << "under the Source choices";

    // Feedback: "The padding between these needs to match the rest of the UI paddings". The brush panel's spacing is the
    // standard for every panel: a label kPanelColumnGap from its bar, rows kPanelRowGap apart.
    tools.setFixedTool(FixedTool::MagicWand);
    panel.resize(300, 700);
    panel.show();
    QCoreApplication::processEvents();
    const QWidget* gapBar = find("gapBar");
    const QWidget* gapLabel = gapBar->parentWidget()->layout()->itemAt(0)->widget();
    EXPECT_EQ(gapBar->x() - (gapLabel->x() + gapLabel->width()), Theme::kPanelColumnGap);
    const QWidget* merged = find("source_merged");
    const QWidget* current = find("source_current");
    EXPECT_EQ(merged->y() - (current->y() + current->height()), Theme::kPanelRowGap);
}

// Each quality names its method, then how it looks: "Rename the quality options ... include what algorithm was used and what
// quality it is". The same five in each of the three lists, in the order of their cost.
TEST_F(SelectionToolsTest, QualitiesNameTheirMethod) {
    ToolBox tools;
    ToolPanel panel(&tools);
    tools.setFixedTool(FixedTool::Marquee);
    const QStringList expected = {QStringLiteral("Nearest Neighbor · Blocky, fastest"), QStringLiteral("Bilinear · Smooth, low quality"),
                                  QStringLiteral("Bicubic · Smooth, mid quality"), QStringLiteral("Lanczos 2 · Sharp, high quality"),
                                  QStringLiteral("Lanczos 3 · Sharper, highest quality")};
    for (const char* name : {"draggingCombo", "previewCombo", "finalCombo"}) {
        const auto* combo = panel.fixedPanels()->findChild<QComboBox*>(QString::fromLatin1(name));
        ASSERT_NE(combo, nullptr) << name;
        QStringList shown;
        for (int i = 0; i < combo->count(); ++i)
            shown << combo->itemText(i);
        EXPECT_EQ(shown, expected) << name;
        // The longest name is wider than the 275 px tool column leaves a list: the list mustn't ask for it, or the column grows.
        EXPECT_LT(combo->minimumSizeHint().width(), combo->fontMetrics().horizontalAdvance(expected.back())) << name;
    }
}

// "Move the Outline Only" is one setting on both the Rectangle's and the Lasso's pages: ticked on either, it's ticked on both.
TEST_F(SelectionToolsTest, OutlineOnlyBoxesStayInStep) {
    ToolBox tools;
    ToolPanel panel(&tools);
    panel.resize(320, 760);
    panel.show();
    FixedToolPanels* fp = panel.fixedPanels();
    const auto box = [fp](const char* name) { return fp->findChild<QAbstractButton*>(QString::fromLatin1(name)); };
    QAbstractButton* rectangle = box("moveOutlineOnlyCheck");
    QAbstractButton* lasso = box("lassoMoveOutlineOnlyCheck");
    ASSERT_NE(lasso, nullptr);
    tools.setFixedTool(FixedTool::Lasso);
    EXPECT_FALSE(lasso->isChecked()) << "off by default";
    EXPECT_GT(lasso->y(), box("lassoAntialiasCheck")->y()) << "under the Lasso's first check box";
    tools.setFixedTool(FixedTool::Marquee);
    rectangle->click();
    EXPECT_TRUE(tools.fixedOptions().marquee.moveOutlineOnly);
    EXPECT_TRUE(lasso->isChecked());
    tools.setFixedTool(FixedTool::Lasso);
    lasso->click();
    EXPECT_FALSE(tools.fixedOptions().marquee.moveOutlineOnly);
    EXPECT_FALSE(rectangle->isChecked());
}

TEST_F(SelectionToolsTest, SelectionPensAreTrayTools) {
    ToolBox tools;
    ToolPanel panel(&tools);
    panel.show();
    std::unique_ptr<QMenu> menu(panel.tray()->createContextMenu(12));  // the first empty cell
    QStringList names;
    for (const QAction* a : menu->actions())
        names << a->text();
    EXPECT_TRUE(names.contains("Selection Pen"));
    EXPECT_TRUE(names.contains("Selection Eraser"));
    EXPECT_TRUE(names.contains("Clone"));
}

class CanvasToolsTest : public testing::Test {
protected:
    void SetUp() override { test::applyTheme(); }
    Rig r;
};

TEST_F(CanvasToolsTest, MarqueeIsInclusive) {
    r.use(FixedTool::Marquee);
    const int before = r.steps();
    r.marquee({20, 20}, {79, 59});
    ASSERT_TRUE(r.doc.selection());
    EXPECT_EQ(r.selected(), 60 * 40);
    EXPECT_EQ(r.doc.selection()->at(20, 20), kOne);
    EXPECT_EQ(r.doc.selection()->at(79, 59), kOne);
    EXPECT_EQ(r.doc.selection()->at(80, 59), 0);
    EXPECT_EQ(r.steps(), before + 1);
    EXPECT_EQ(r.doc.undoStack()->undoText(), QStringLiteral("Select"));
}

TEST_F(CanvasToolsTest, MarqueeModifiers) {
    r.use(FixedTool::Marquee);
    const QPoint a0(20, 20), a1(79, 59), b0(50, 40), b1(109, 89);
    const std::array<std::tuple<Qt::KeyboardModifiers, int>, 4> cases = {
        {{Qt::NoModifier, 3000}, {Qt::ShiftModifier, 4800}, {Qt::AltModifier, 1800}, {Qt::AltModifier | Qt::ShiftModifier, 600}}};
    for (const auto& [mods, expected] : cases) {
        r.doc.deselect().ok();
        r.marquee(a0, a1);
        r.marquee(b0, b1, mods);
        EXPECT_EQ(r.selected(), expected) << int(mods);
    }
}

TEST_F(CanvasToolsTest, AltSubtractsOrPicks) {
    r.paint(QRect(0, 0, 200, 150), QColor(10, 200, 30));
    r.tools.setColor(Qt::black);
    r.use(FixedTool::Marquee);
    r.marquee({20, 20}, {79, 59});
    r.marquee({30, 30}, {49, 49}, Qt::AltModifier);
    EXPECT_EQ(r.selected(), 2400 - 400);
    EXPECT_EQ(r.tools.color(), QColor(Qt::black));

    r.tools.setFixedTool(std::nullopt);
    r.click({100, 100}, Qt::AltModifier);
    EXPECT_EQ(r.tools.color(), QColor(10, 200, 30));
}

TEST_F(CanvasToolsTest, AltClickSetsCloneSource) {
    r.paint(QRect(10, 10, 30, 30), QColor(10, 200, 30));
    r.tools.setColor(Qt::black);
    ASSERT_TRUE(r.tools.selectToolOfType(ToolType::Pencil));
    r.click({20.5, 20.5}, Qt::AltModifier);
    EXPECT_EQ(r.tools.color(), QColor(10, 200, 30));
    EXPECT_FALSE(r.canvas.cloneStamp().hasSource());

    r.tools.setColor(Qt::black);
    ASSERT_TRUE(r.tools.selectToolOfType(ToolType::Clone));
    r.click({20.5, 20.5}, Qt::AltModifier);
    EXPECT_EQ(r.tools.color(), QColor(Qt::black));
    EXPECT_EQ(r.canvas.cloneStamp().source(), QPoint(20, 20));
    EXPECT_FALSE(r.canvas.isPainting());

    r.click({30.5, 30.5}, Qt::AltModifier);
    EXPECT_EQ(r.canvas.cloneStamp().source(), QPoint(30, 30));
}

TEST_F(CanvasToolsTest, CloneStampNeedsASource) {
    SignalCounter refused(&r.canvas, &CanvasView::paintRefused);
    QString why;
    QObject::connect(&r.canvas, &CanvasView::paintRefused, [&why](EditError error) { why = describe(error); });
    r.paint(QRect(10, 10, 30, 30), QColor(10, 200, 30));
    ASSERT_TRUE(r.doc.addLayer());
    ASSERT_TRUE(r.tools.selectToolOfType(ToolType::Clone));
    BrushSettings s = r.tools.settings();
    s.size = 200;
    s.cloneAllLayers = true;
    r.tools.setSettings(s);

    const int steps = r.steps();
    r.drag({120.5, 80.5}, {126.5, 80.5});
    EXPECT_EQ(refused.count(), 1);
    EXPECT_EQ(why, QStringLiteral("Alt+click to set the clone source."));
    EXPECT_EQ(r.steps(), steps);
    EXPECT_TRUE(r.doc.currentLayer()->pixels.isEmpty());

    r.click({25.5, 25.5}, Qt::AltModifier);
    r.drag({120.5, 80.5}, {126.5, 80.5});
    EXPECT_EQ(refused.count(), 1);
    EXPECT_EQ(r.steps(), steps + 1);
    EXPECT_GT(toUnorm8(r.doc.currentLayer()->pixels.pixel(120, 80))[3], 200);

    EXPECT_EQ(r.canvas.cloneStamp().offset(), QPoint(95, 55));
    r.drag({60.5, 100.5}, {66.5, 100.5});
    EXPECT_EQ(r.canvas.cloneStamp().offset(), QPoint(95, 55));
    r.move({130.5, 90.5});
    EXPECT_EQ(r.canvas.cloneStamp().crosshair(QPointF(130.5, 90.5), true, false), QPointF(35.5, 35.5));
}

TEST_F(CanvasToolsTest, AClickWithoutDraggingDeselects) {
    r.use(FixedTool::Marquee);
    r.marquee({20, 20}, {79, 59});
    ASSERT_TRUE(r.doc.selection());
    r.click({150.5, 100.5});
    EXPECT_FALSE(r.doc.selection());
    r.marquee({20, 20}, {79, 59});
    r.click({150.5, 100.5}, Qt::ShiftModifier);
    EXPECT_TRUE(r.doc.selection());
}

// "A tap should not create a selection. It should only happen when the mouse is dragged, and on release." A tap that wanders a
// little before it lifts (the pen's always does) made a small selection with the Rectangle and the Lasso; it now selects
// nothing, and in Replace mode still takes the old selection away.
TEST_F(CanvasToolsTest, TapsMakeNoSelection) {
    const QRect old(20, 20, 60, 40);
    for (const FixedTool tool : {FixedTool::Marquee, FixedTool::Lasso}) {
        r.use(tool);
        for (const bool withPen : {false, true}) {
            const char* how = withPen ? "pen" : "mouse";
            r.doc.deselect().ok();
            r.tap({120.5, 90.5}, tapWobble(), withPen);
            EXPECT_FALSE(r.doc.selection()) << int(tool) << how;

            ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), old.topLeft(), old.bottomRight())));
            r.tap({120.5, 90.5}, tapWobble(), withPen);
            EXPECT_FALSE(r.doc.selection()) << int(tool) << how << ": a tap in Replace mode deselects";
        }
        ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), old.topLeft(), old.bottomRight())));
        r.tap({120.5, 90.5}, tapWobble(), false, Qt::ShiftModifier);
        EXPECT_EQ(r.selected(), old.width() * old.height()) << int(tool) << ": a Shift tap adds nothing";
    }
}

// Past the drag distance it selects, though it ends back near where it began (a Lasso loop closes on its start).
TEST_F(CanvasToolsTest, DragPastThresholdSelects) {
    const double reach = dragDistance() + 1;
    const QPointF from(120.5, 90.5);
    r.use(FixedTool::Marquee);
    r.drag(from, from + QPointF(reach, 0));
    EXPECT_GT(r.selected(), 0);

    r.use(FixedTool::Lasso);
    for (const bool withPen : {false, true}) {
        r.doc.deselect().ok();
        r.tap(from, {QPointF(reach, 0), QPointF(reach, reach), QPointF(0, reach), QPointF()}, withPen);
        EXPECT_GT(r.selected(), 0) << (withPen ? "pen" : "mouse");
    }
}

// Polygonal + Freeform: a click that wobbles is one vertex where it lifts, as a Polygonal click is, not a freehand stretch.
TEST_F(CanvasToolsTest, WobblyClickIsOneVertex) {
    const QPointF a(20.5, 20.5), b(140.5, 30.5), c(60.5, 120.5);
    const QPointF lifted = b + tapWobble().back();
    FixedToolOptions o = r.tools.fixedOptions();
    o.lasso.mode = LassoMode::Polygonal;
    r.tools.setFixedOptions(o);
    r.use(FixedTool::Lasso);
    r.click(a);
    r.click(lifted);
    r.click(c);
    r.key(Qt::Key_Return);
    ASSERT_TRUE(r.doc.selection());
    const int expected = r.selected();
    const QRect bounds = r.doc.selection()->bounds();

    r.doc.deselect().ok();
    o.lasso.mode = LassoMode::PolygonalFreeform;
    r.tools.setFixedOptions(o);
    r.click(a);
    r.tap(b, tapWobble(), false);
    r.click(c);
    r.key(Qt::Key_Return);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_EQ(r.selected(), expected);
    EXPECT_EQ(r.doc.selection()->bounds(), bounds);
}

// "If shift is pressed while dragging is happening, it transforms the selection into a perfect square": from the anchor towards
// the pointer, the longer side, in the pointer's quadrant; the square is what's selected.
TEST_F(CanvasToolsTest, ShiftMidDragMakesASquare) {
    const QPoint anchor(100, 75);
    const int side = 30, other = 10;
    r.use(FixedTool::Marquee);
    for (const QPoint to : {QPoint(side, other), QPoint(-side, other), QPoint(other, -side), QPoint(-other, -side)}) {
        r.doc.deselect().ok();
        const QPointF from = QPointF(anchor) + QPointF(0.5, 0.5), at = from + QPointF(to);
        r.press(from);
        r.move(at);
        r.key(Qt::Key_Shift, Qt::ShiftModifier);
        r.move(at, Qt::ShiftModifier);
        r.release(at, Qt::ShiftModifier);
        r.keyUp(Qt::Key_Shift);
        const QPoint corner = anchor + QPoint(to.x() < 0 ? -side : side, to.y() < 0 ? -side : side);
        ASSERT_TRUE(r.doc.selection());
        EXPECT_EQ(r.selected(), (side + 1) * (side + 1)) << to.x() << "," << to.y();
        EXPECT_EQ(r.doc.selection()->at(corner.x(), corner.y()), kOne) << to.x() << "," << to.y() << ": in the pointer's quadrant";
    }
}

// Letting go of Shift during the drag makes it a rectangle again.
TEST_F(CanvasToolsTest, ShiftLetGoRevertsTheSquare) {
    const QPointF from(100.5, 75.5), at = from + QPointF(30, 10);
    r.use(FixedTool::Marquee);
    r.press(from);
    r.move(at);
    r.key(Qt::Key_Shift, Qt::ShiftModifier);
    r.move(at, Qt::ShiftModifier);
    r.keyUp(Qt::Key_Shift);
    r.move(at);
    r.release(at);
    EXPECT_EQ(r.selected(), 31 * 11);
}

// Shift at the press still adds: that drag is a rectangle, until Shift is let go and pressed again during it.
TEST_F(CanvasToolsTest, ShiftAtPressStillAdds) {
    const QRect old(10, 10, 20, 20);
    const QPointF from(100.5, 75.5), at = from + QPointF(30, 10);
    r.use(FixedTool::Marquee);
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), old.topLeft(), old.bottomRight())));
    r.drag(from, at, Qt::ShiftModifier);
    EXPECT_EQ(r.selected(), old.width() * old.height() + 31 * 11) << "added, a rectangle";

    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), old.topLeft(), old.bottomRight())));
    r.press(from, Qt::ShiftModifier);
    r.move(at, Qt::ShiftModifier);
    r.keyUp(Qt::Key_Shift);
    r.move(at);
    r.key(Qt::Key_Shift, Qt::ShiftModifier);
    r.move(at, Qt::ShiftModifier);
    r.release(at, Qt::ShiftModifier);
    r.keyUp(Qt::Key_Shift);
    EXPECT_EQ(r.selected(), old.width() * old.height() + 31 * 31) << "Shift again mid-drag: added, a square";
}

// A pen's events may not know of Shift held on the keyboard: the key's own events square the drag, and let it go.
TEST_F(CanvasToolsTest, PenShiftKeyMakesASquare) {
    const QPointF from(100.5, 75.5), at = from + QPointF(30, 10);
    r.use(FixedTool::Marquee);
    r.pen(QEvent::TabletPress, from);
    r.pen(QEvent::TabletMove, at);
    r.key(Qt::Key_Shift, Qt::ShiftModifier);
    r.pen(QEvent::TabletMove, at);
    r.pen(QEvent::TabletRelease, at);
    r.keyUp(Qt::Key_Shift);
    EXPECT_EQ(r.selected(), 31 * 31);

    r.doc.deselect().ok();
    r.pen(QEvent::TabletPress, from);
    r.pen(QEvent::TabletMove, at);
    r.key(Qt::Key_Shift, Qt::ShiftModifier);
    r.keyUp(Qt::Key_Shift);
    r.pen(QEvent::TabletRelease, at);
    EXPECT_EQ(r.selected(), 31 * 11);
    r.stats.setProximity(false, InputDeviceInfo{});
}

TEST_F(CanvasToolsTest, EscapeCancelsAMarqueeDrag) {
    r.use(FixedTool::Marquee);
    r.press({20.5, 20.5});
    r.move({60.5, 60.5});
    r.key(Qt::Key_Escape);
    r.release({60.5, 60.5});
    EXPECT_FALSE(r.doc.selection());
}

TEST_F(CanvasToolsTest, FreeformLassoClosesOnRelease) {
    r.use(FixedTool::Lasso);
    r.press({20.5, 20.5});
    r.move({100.5, 20.5});
    r.move({100.5, 90.5});
    r.release({100.5, 90.5});
    ASSERT_TRUE(r.doc.selection());
    EXPECT_GT(r.doc.selection()->at(90, 40), 0);
    EXPECT_EQ(r.doc.selection()->at(30, 80), 0);
    EXPECT_EQ(r.doc.undoStack()->undoText(), QStringLiteral("Select"));
}

TEST_F(CanvasToolsTest, PolygonLassoClosesOnEnter) {
    FixedToolOptions o = r.tools.fixedOptions();
    o.lasso.mode = LassoMode::Polygonal;
    r.tools.setFixedOptions(o);
    r.use(FixedTool::Lasso);

    r.click({20.5, 20.5});
    r.click({100.5, 20.5});
    r.click({100.5, 90.5});
    EXPECT_FALSE(r.doc.selection());
    r.doubleClick({100.5, 90.5});
    ASSERT_TRUE(r.doc.selection());
    EXPECT_GT(r.doc.selection()->at(90, 40), 0);
    r.release({100.5, 90.5});
    const int selected = r.selected();

    r.doc.deselect().ok();
    r.click({20.5, 20.5});
    r.click({100.5, 20.5});
    r.click({60.5, 120.5});
    r.key(Qt::Key_Return);
    EXPECT_GT(r.selected(), 0);
    EXPECT_NE(r.selected(), selected);

    r.doc.deselect().ok();
    r.click({20.5, 20.5});
    r.click({100.5, 20.5});
    r.click({20.5, 90.5});
    r.key(Qt::Key_Escape);
    EXPECT_FALSE(r.doc.selection());
}

TEST_F(CanvasToolsTest, FreeformMixesDrawAndClick) {
    FixedToolOptions o = r.tools.fixedOptions();
    o.lasso.mode = LassoMode::PolygonalFreeform;
    r.tools.setFixedOptions(o);
    r.use(FixedTool::Lasso);
    r.press({20.5, 20.5});
    r.move({60.5, 22.5});
    r.move({100.5, 20.5});
    r.release({100.5, 20.5});
    EXPECT_FALSE(r.doc.selection());
    r.click({100.5, 90.5});
    r.key(Qt::Key_Enter);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_GT(r.doc.selection()->at(90, 40), 0);
}

TEST_F(CanvasToolsTest, LassoModifiersCombine) {
    r.use(FixedTool::Marquee);
    r.marquee({0, 0}, {199, 149});
    r.use(FixedTool::Lasso);
    r.press({20.5, 20.5}, Qt::AltModifier);
    r.move({100.5, 20.5}, Qt::AltModifier);
    r.move({100.5, 90.5}, Qt::AltModifier);
    r.release({100.5, 90.5}, Qt::AltModifier);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_EQ(r.doc.selection()->at(90, 40), 0);
    EXPECT_EQ(r.doc.selection()->at(10, 140), kOne);
}

// The wand finds the area as the Bucket does.
TEST_F(CanvasToolsTest, TheWandSelectsTheAreaAroundTheClick) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::MagicWand);
    r.click({80.5, 60.5});
    EXPECT_EQ(r.selected(), 0) << "Transparent Area, clicked on paint: nothing";
    EXPECT_EQ(r.tools.color(), QColor(Qt::black));

    FixedToolOptions o = r.tools.fixedOptions();
    o.wand.mode = selection::WandMode::SimilarColour;
    r.tools.setFixedOptions(o);
    r.click({80.5, 60.5});
    EXPECT_EQ(r.selected(), 40 * 40);
    r.click({10.5, 10.5});
    EXPECT_EQ(r.selected(), kDoc.width() * kDoc.height() - 40 * 40) << "the transparent rest";
    r.click({80.5, 60.5}, Qt::ShiftModifier);
    EXPECT_EQ(r.selected(), kDoc.width() * kDoc.height()) << "Shift adds";
}

namespace {

// Two close reds side by side and the darker one again farther off, on clear, so that the tolerance and the mode each say how much a click
// on the darker takes in.
constexpr QRect kDarkRed(20, 20, 30, 40), kPaleRed(50, 20, 30, 40), kFarRed(120, 20, 30, 40);
constexpr int kRedArea = 30 * 40;  // px: each of them
constexpr int kBothReds = 40;  // Color Tolerance that takes in the paler red too
const QPointF kOnDarkRed(30.5, 30.5);

void tuneTo(ToolBox& tools, const std::function<void(WandToolOptions&)>& change) {
    FixedToolOptions o = tools.fixedOptions();
    change(o.wand);
    tools.setFixedOptions(o);
}

// A canvas with the reds and the wand in hand, set to one red.
void readyToTune(Rig& r) {
    r.paint(kDarkRed, QColor(180, 0, 0));
    r.paint(kPaleRed, QColor(200, 0, 0));
    r.paint(kFarRed, QColor(180, 0, 0));
    r.use(FixedTool::MagicWand);
    tuneTo(r.tools, [](WandToolOptions& w) {
        w.mode = selection::WandMode::SimilarColour;
        w.colourThreshold = 0;
    });
}

// Tuning lands on the event loop once its search is done; whether `pixels` came to be selected.
bool comesToSelect(const Rig& r, int pixels) {
    constexpr qint64 kMostWaitMs = 60000;  // as for the selection pens
    QElapsedTimer waited;
    waited.start();
    while (r.selected() != pixels && waited.elapsed() < kMostWaitMs)
        QCoreApplication::processEvents();
    return r.selected() == pixels;
}

void tolerate(Rig& r, int tolerance) {
    tuneTo(r.tools, [tolerance](WandToolOptions& w) { w.colourThreshold = tolerance; });
}

}

namespace {

// Whether taking in the paler red too changes the selection or the undo steps.
bool tuningChanges(Rig& r) {
    constexpr qint64 kTuningTakesMs = 100;  // many times what a search of so small a canvas does
    const int steps = r.steps(), before = r.selected();
    tolerate(r, kBothReds);
    QElapsedTimer waited;
    waited.start();
    while (waited.elapsed() < kTuningTakesMs)
        QCoreApplication::processEvents();
    return r.steps() != steps || r.selected() != before;
}

}

TEST_F(CanvasToolsTest, SettingsTuneTheLastClick) {
    readyToTune(r);
    const int before = r.steps();
    r.click(kOnDarkRed);
    ASSERT_EQ(r.selected(), kRedArea);
    tolerate(r, kBothReds);
    EXPECT_TRUE(comesToSelect(r, 2 * kRedArea)) << "Color Tolerance";
    tuneTo(r.tools, [](WandToolOptions& w) { w.mode = selection::WandMode::AllSimilar; });
    EXPECT_TRUE(comesToSelect(r, 3 * kRedArea)) << "the mode";
    tolerate(r, 0);
    EXPECT_TRUE(comesToSelect(r, 2 * kRedArea));
    tuneTo(r.tools, [](WandToolOptions& w) { w.antialias = true; });
    EXPECT_TRUE(comesToSelect(r, 2 * (32 * 42))) << "Smooth Edge: a pixel more each way";
    EXPECT_EQ(r.steps(), before + 1) << "the click and its tuning are one undo step";
    ASSERT_TRUE(r.doc.undo().ok());
    EXPECT_FALSE(r.doc.selection());
    ASSERT_TRUE(r.doc.redo().ok());
    EXPECT_EQ(r.selected(), 2 * (32 * 42)) << "redone as it was tuned";
}

TEST_F(CanvasToolsTest, TuningFollowsTheSource) {
    readyToTune(r);
    r.click(kOnDarkRed);
    ASSERT_TRUE(r.doc.addLayer());
    r.click(kOnDarkRed);
    const int all = kDoc.width() * kDoc.height();
    ASSERT_EQ(r.selected(), all) << "the new layer is empty";
    tuneTo(r.tools, [](WandToolOptions& w) { w.source = WandSource::MergedImage; });
    EXPECT_TRUE(comesToSelect(r, kRedArea));
    tuneTo(r.tools, [](WandToolOptions& w) { w.source = WandSource::CurrentLayer; });
    EXPECT_TRUE(comesToSelect(r, all));
}

// Shift and Alt clicks: what was selected before the click stays out of its tuning.
TEST_F(CanvasToolsTest, TuningKeepsEarlierClicks) {
    readyToTune(r);
    r.click(kOnDarkRed + QPointF(100, 0));
    ASSERT_EQ(r.selected(), kRedArea);
    r.click(kOnDarkRed, Qt::ShiftModifier);
    ASSERT_EQ(r.selected(), 2 * kRedArea);
    const int steps = r.steps();
    tolerate(r, kBothReds);
    EXPECT_TRUE(comesToSelect(r, 3 * kRedArea));
    tolerate(r, 0);
    EXPECT_TRUE(comesToSelect(r, 2 * kRedArea)) << "tuned back, the paler red is let go again";
    tolerate(r, kBothReds);
    ASSERT_TRUE(comesToSelect(r, 3 * kRedArea));
    EXPECT_EQ(r.steps(), steps);
    r.click(kOnDarkRed, Qt::AltModifier);
    ASSERT_EQ(r.selected(), kRedArea) << "Alt takes both reds away";
    tolerate(r, 0);
    EXPECT_TRUE(comesToSelect(r, 2 * kRedArea)) << "and tuned, only the darker";
    EXPECT_EQ(r.steps(), steps + 1);
}

// Once the click is over, the settings are the next click's.
TEST_F(CanvasToolsTest, OtherChangesEndTheTuning) {
    readyToTune(r);
    const auto clicked = [this] {
        tolerate(r, 0);
        r.click(kOnDarkRed);
        return r.selected() == kRedArea;
    };
    const auto tunes = [this] { return tuningChanges(r); };
    ASSERT_TRUE(clicked());
    ASSERT_TRUE(r.doc.invertSelection().ok());
    EXPECT_FALSE(tunes()) << "another change to the selection";

    ASSERT_TRUE(clicked());
    ASSERT_TRUE(r.doc.addLayer());
    EXPECT_FALSE(tunes()) << "a change to the canvas";
    ASSERT_TRUE(r.doc.undo().ok());

    ASSERT_TRUE(clicked());
    r.use(FixedTool::Lasso);
    r.use(FixedTool::MagicWand);
    EXPECT_FALSE(tunes()) << "another tool";

    ASSERT_TRUE(clicked());
    ASSERT_TRUE(r.doc.undo().ok());
    EXPECT_FALSE(tunes()) << "the click undone";
}

TEST_F(CanvasToolsTest, AnotherFrameEndsTheTuning) {
    readyToTune(r);
    ASSERT_TRUE(r.doc.addFrames(1).ok());
    ASSERT_TRUE(r.doc.goToFrame(0).ok());
    r.click(kOnDarkRed);
    ASSERT_EQ(r.selected(), kRedArea);
    ASSERT_TRUE(r.doc.goToFrame(1).ok());
    EXPECT_FALSE(tuningChanges(r));
}

// Every open canvas shares the one set of tools, so a setting changed for one mustn't change the others' selections.
TEST_F(CanvasToolsTest, OnlyTheCurrentCanvasTunes) {
    readyToTune(r);
    QMdiArea area;
    QMdiSubWindow* its = area.addSubWindow(&r.canvas);
    QMdiSubWindow* other = area.addSubWindow(new QWidget);
    area.show();
    r.canvas.resize(800, 600);
    r.canvas.resetView();
    area.setActiveSubWindow(its);
    r.click(kOnDarkRed);
    EXPECT_EQ(r.selected(), kRedArea);
    area.setActiveSubWindow(other);
    EXPECT_FALSE(tuningChanges(r));
    area.setActiveSubWindow(its);
    tolerate(r, kBothReds + 1);
    EXPECT_TRUE(comesToSelect(r, 2 * kRedArea)) << "back on it, the click is tuned again";
    r.canvas.setParent(nullptr);  // the test's own, not the area's to delete
}

TEST_F(CanvasToolsTest, WandOnAFolderIsRefused) {
    ASSERT_TRUE(r.doc.addFolder());
    r.use(FixedTool::MagicWand);
    SignalCounter messages(&r.canvas, &CanvasView::message);
    r.click({10.5, 10.5});
    EXPECT_FALSE(r.doc.selection());
    EXPECT_EQ(messages.count(), 1);
}

TEST_F(CanvasToolsTest, SelectionPenAndEraser) {
    r.tools.selectOrCreateToolOfType(ToolType::SelectionPen);
    BrushSettings s = r.tools.settings();
    s.size = 200;
    s.pressureSize = false;
    r.tools.setSettings(s);
    const int before = r.steps();
    r.drag({40.5, 70.5}, {140.5, 70.5});
    waitUntilPainted(r.doc);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_EQ(r.steps(), before + 1);
    EXPECT_EQ(r.doc.undoStack()->undoText(), QStringLiteral("Selection Pen"));
    EXPECT_GE(r.doc.selection()->at(90, 70), kOne - 16);
    EXPECT_EQ(r.doc.selection()->at(90, 100), 0);
    const int painted = r.selected();
    EXPECT_GT(painted, 1500);

    r.tools.selectOrCreateToolOfType(ToolType::SelectionEraser);
    r.drag({90.5, 50.5}, {90.5, 90.5});
    waitUntilPainted(r.doc);
    EXPECT_EQ(r.doc.undoStack()->undoText(), QStringLiteral("Selection Eraser"));
    EXPECT_LT(r.selected(), painted);
    EXPECT_EQ(r.doc.selection()->at(90, 70), 0);
    EXPECT_GE(r.doc.selection()->at(50, 70), kOne - 16);
    EXPECT_TRUE(r.doc.currentLayer()->pixels.isEmpty());
}

void fillMask(SelectionMask& mask, const QRect& rect, int value) {
    const std::vector<std::uint16_t> row(std::size_t(rect.width()), static_cast<std::uint16_t>(value));
    for (int y = rect.top(); y <= rect.bottom(); ++y)
        mask.writeRow(y, rect.left(), rect.width(), row.data());
    mask.squeeze();
}

TEST(SelectionTintTest, UploadsOnlyWhatChanged) {
    const QRect doc(QPoint(0, 0), kDoc);
    SelectionMask all(kDoc);
    fillMask(all, doc, SelectionMask::kOne);
    SelectionTint tint;
    tint.reset(doc);
    EXPECT_EQ(tint.takeDirty(&all), QRegion(doc));
    EXPECT_TRUE(tint.takeDirty(&all).isEmpty());
    tint.invalidate(QRect(10, 10, 8, 8));
    EXPECT_EQ(tint.takeDirty(&all), QRegion(QRect(10, 10, 8, 8)));

    SelectionMask smallMask(kDoc);
    fillMask(smallMask, QRect(50, 50, 10, 10), SelectionMask::kOne);
    const QRect smallBounds = smallMask.bounds();
    tint.invalidate();
    EXPECT_EQ(tint.takeDirty(&smallMask), QRegion(doc));
    tint.invalidate();
    EXPECT_EQ(tint.takeDirty(&smallMask), QRegion(smallBounds));
    tint.invalidate();
    EXPECT_EQ(tint.takeDirty(nullptr), QRegion(smallBounds));
}

TEST(SelectionTintTest, PixelsAreTheTintScaledByCoverage) {
    SelectionMask mask(kDoc);
    fillMask(mask, QRect(0, 0, 1, 1), SelectionMask::kOne);
    fillMask(mask, QRect(1, 0, 1, 1), SelectionMask::kOne / 2);
    const QImage px = SelectionTint::pixels(&mask, QRect(0, 0, 3, 1));
    ASSERT_EQ(px.format(), QImage::Format_RGBA8888_Premultiplied);
    const QColor tint = Theme::color(Theme::Token::SelectionTint);
    const uchar* p = px.constScanLine(0);
    EXPECT_EQ(p[3], tint.alpha());
    EXPECT_EQ(p[2], tint.blue() * tint.alpha() / 255);
    EXPECT_NEAR(p[7], tint.alpha() / 2, 1);
    EXPECT_EQ(p[11], 0);
}

class BareHost : public ToolHost {
public:
    BareHost(Document* doc, ToolBox* tools) : m_doc(doc), m_tools(tools) {}
    Document* toolDocument() override { return m_doc; }
    ToolBox* toolBox() override { return m_tools; }
    double docPerPixel() const override { return 1.0; }
    void toolChanged() override {}
    void toolMessage(const QString&) override {}
    TransformSession* session() override { return nullptr; }
    bool startMoveSession() override { return false; }
    void finishSession(bool) override {}

private:
    Document* m_doc;
    ToolBox* m_tools;
};

// A host with a transform open on its document, for the transform box's drawing.
class SessionHost : public BareHost {
public:
    SessionHost(Document* doc, ToolBox* tools, std::shared_ptr<TransformSession> session)
        : BareHost(doc, tools), m_session(std::move(session)) {}
    TransformSession* session() override { return m_session.get(); }

private:
    std::shared_ptr<TransformSession> m_session;
};

// The transform box of a 40 × 40 square at (60, 40), drawn 4× larger than the document (handles and all) on grey, so the handles'
// shapes can be told apart by a pixel.
constexpr double kBoxScale = 4.0;
const QRect kBoxSquare(60, 40, 40, 40);

struct DrawnBox {
    QImage image;
    std::shared_ptr<TransformSession> session;
};

DrawnBox drawnBox(TransformMode mode, const std::function<void(TransformSession&)>& shape = {}) {
    test::applyTheme();
    Document doc(kDoc, Qt::white);
    doc.paintTarget(doc.currentLayerId()).value()->fill(kBoxSquare, Qt::red);
    ToolBox tools;
    auto session = TransformSession::beginTransform(doc, doc.currentLayerId(), mode, MarqueeOptions{}).value();
    if (shape)
        shape(*session);
    SessionHost host(&doc, &tools, session);
    TransformTool tool(host);
    QImage img(QSize(kDoc.width(), kDoc.height()) * int(kBoxScale), QImage::Format_ARGB32);
    img.fill(Qt::gray);
    {
        QPainter p(&img);
        p.scale(kBoxScale, kBoxScale);
        tool.paintOverlay(p, QTransform());
    }
    return {img, session};
}

// The pixel at document point d, offset by `screen` screen pixels as the overlay measures them (before the 4× scale).
QRgb boxPixel(const QImage& img, const QPointF& d, const QPointF& screen = {}) {
    const QPointF at = (d + screen) * kBoxScale;
    return img.pixel(int(at.x()), int(at.y()));
}

bool isHandleFill(QRgb c) {
    return c == Theme::color(Theme::Token::AccentText).rgb();
}

// Accent, part see-through over the grey: much bluer than red.
bool isWarpLine(QRgb c) {
    constexpr int kBluer = 30;  // how much bluer than red a warp line's pixel is at least, of 255; the grey has none
    return qBlue(c) - qRed(c) > kBluer;
}

// "For each selection option, the bounding box should look different so the user knows what it is." Each mode's handles are
// drawn where only that mode's shape reaches.
TEST(TransformBoxTest, EachModeHasItsHandles) {
    const QPointF corner(60, 40), topMiddle(80, 40), centre(80, 60);
    const QPointF squareOnly(3.0, 3.0);  // in a corner's square, outside or on the edge of the circles and the diamond
    const QPointF alongBar(5.0, -1.5);  // in the top edge's bar, outside its square and circle
    const QPointF inKnob(0.0, -22.0 - 4.5);  // in the turn handle, off its arc, above the top edge's middle
    const QPointF onWarpLine(70, 60);  // a quarter of the way across, half way down
    const struct {
        TransformMode mode;
        bool square, bar, knob, warp;
    } expected[] = {{TransformMode::Resize, true, false, false, false},
                    {TransformMode::Freeform, false, false, false, false},
                    {TransformMode::Deform, false, true, false, true},
                    {TransformMode::Rotate, false, false, true, false}};
    for (const auto& e : expected) {
        SCOPED_TRACE(transformModeKey(e.mode).toStdString());
        const QImage img = drawnBox(e.mode).image;
        EXPECT_EQ(isHandleFill(boxPixel(img, corner, squareOnly)), e.square);
        EXPECT_EQ(isHandleFill(boxPixel(img, topMiddle, alongBar)), e.bar);
        EXPECT_EQ(isHandleFill(boxPixel(img, topMiddle, inKnob)), e.knob);
        const QRgb warp = boxPixel(img, onWarpLine);
        EXPECT_EQ(isWarpLine(warp) || isWarpLine(boxPixel(img, onWarpLine, QPointF(-1.0 / kBoxScale, 0))), e.warp);
        if (e.mode == TransformMode::Freeform) {
            EXPECT_TRUE(isHandleFill(boxPixel(img, topMiddle, QPointF(0, -2)))) << "the edge's small circle";
        }
        if (e.mode == TransformMode::Rotate) {
            EXPECT_TRUE(isHandleFill(boxPixel(img, centre, QPointF(3, 0)))) << "the cross at the centre";
        }
        EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(img), QStringLiteral("transform_box_%1").arg(transformModeKey(e.mode))));
    }
}

// Warp's box: the outline curves with the surface, the inner grid lines are drawn see-through, and every grid point has a circle.
TEST(TransformBoxTest, WarpBoxShowsItsGrid) {
    const DrawnBox drawn = drawnBox(TransformMode::Warp, [](TransformSession& s) {
        for (const QPointF& from : {QPointF(60 + 40 / 3.0, 40), QPointF(60 + 80 / 3.0, 40)}) {  // the top edge's inner points, up
            s.beginWarpDrag(s.warpHitTest(from, 1.0), from);
            s.dragTo(from - QPointF(0, 8), {});
            s.endDrag();
        }
    });
    const QImage& img = drawn.image;
    for (const QPointF& p : drawn.session->warp().point)
        EXPECT_TRUE(isHandleFill(boxPixel(img, p))) << p.x() << "," << p.y();
    // The top edge's middle, bowed up with its points: the box's line there, and nothing where the straight edge was.
    const QPointF bowed = drawn.session->floatingLanding()(QPointF(80, 40));
    ASSERT_LT(bowed.y(), 33.0);
    EXPECT_NE(boxPixel(img, bowed), QColor(Qt::gray).rgb());
    EXPECT_EQ(boxPixel(img, QPointF(80, 40)), QColor(Qt::gray).rgb());
    // An inner grid line, half way between two points down the second column.
    const QPointF onLine = drawn.session->floatingLanding()(QPointF(60 + 40 / 3.0, 60));
    bool line = false;
    for (int d = -1; d <= 1; ++d)
        line = line || isWarpLine(boxPixel(img, onLine, QPointF(d, 0)));
    EXPECT_TRUE(line);
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(img), QStringLiteral("transform_box_warp")));
}

// A diagonal from the box's top-left corner to its bottom-right one, in Deform alone.
TEST(TransformBoxTest, DeformShowsADiagonal) {
    const QPointF onDiagonal(75, 55), onTheOther(85, 55);  // off the lines of the grid, every 10 px
    for (const TransformMode mode : {TransformMode::Deform, TransformMode::Resize}) {
        const QImage img = drawnBox(mode).image;
        EXPECT_EQ(isWarpLine(boxPixel(img, onDiagonal)), mode == TransformMode::Deform);
        EXPECT_FALSE(isWarpLine(boxPixel(img, onTheOther)));
    }
}

// The warp lines follow the picture's mapping: with the box narrowed at the top, its middle crossing is where the picture's
// middle lands, at Perspective 0 and 100, which put it apart.
TEST(TransformBoxTest, WarpLinesFollowThePicture) {
    const QPointF middle(80, 60);
    QPointF landed[2];
    for (const int i : {0, 1}) {
        const double perspective = i;
        const DrawnBox drawn = drawnBox(TransformMode::Deform, [perspective](TransformSession& s) {
            for (const auto& [handle, from, to] :
                 {std::tuple{H::Corner0, QPointF(60, 40), QPointF(75, 40)}, std::tuple{H::Corner1, QPointF(100, 40), QPointF(85, 40)}}) {
                s.beginDrag(handle, from);
                s.dragTo(to, {});
                s.endDrag();
            }
            s.setPerspective(perspective);
        });
        landed[i] = transform::pointLanding(drawn.session->sourceBounds(), drawn.session->quad(), perspective)(middle);
        bool nearby = false;  // the crossing, within a screen pixel
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                nearby = nearby || isWarpLine(boxPixel(drawn.image, landed[i], QPointF(dx, dy)));
        EXPECT_TRUE(nearby) << perspective;
        EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(drawn.image), QStringLiteral("transform_box_deform_%1").arg(i)));
    }
    // The least distance between the two crossings, in document pixels, for the test to tell the two mappings apart.
    constexpr double kApart = 2.0;
    EXPECT_GT(QLineF(landed[0], landed[1]).length(), kApart);
}

// A Deform corner pulled past the diagonal folds the box, and its warp lines, carried by the mapping, had run past the outline:
// they are clipped to it, at Perspective 0 and 100.
TEST(TransformBoxTest, WarpLinesStayInTheBox) {
    for (const double perspective : {0.0, 1.0}) {
        const DrawnBox drawn = drawnBox(TransformMode::Deform, [perspective](TransformSession& s) {
            // Pulled out wide, then the bottom-left corner in past the diagonal from the top-left to the bottom-right: a dart large
            // enough for its fold to carry the lines well past the outline.
            for (const auto& [handle, from, to] :
                 {std::tuple{H::Corner0, QPointF(60, 40), QPointF(10, 10)}, std::tuple{H::Corner1, QPointF(100, 40), QPointF(190, 10)},
                  std::tuple{H::Corner2, QPointF(100, 80), QPointF(190, 140)}, std::tuple{H::Corner3, QPointF(60, 80), QPointF(130, 60)}}) {
                s.beginDrag(handle, from);
                s.dragTo(to, {});
                s.endDrag();
            }
            s.setPerspective(perspective);
        });
        const transform::Quad q = drawn.session->quad();
        ASSERT_FALSE(transform::isConvex(q));
        const QPolygonF outline =
            QTransform::fromScale(kBoxScale, kBoxScale).map(QPolygonF({q.corner[0], q.corner[1], q.corner[2], q.corner[3]}));
        // Screen pixels round the outline its own line covers (its dark under-line is 3 wide), and round each corner and edge
        // middle the handles cover (Deform's diamonds and bars, 5.5 and 7 from their centres, and the line round them).
        constexpr double kLineReach = 2.0 * kBoxScale, kHandleReach = 8.0 * kBoxScale;
        QPolygonF handles;
        for (int k = 0; k < 4; ++k)
            handles << outline[k] << (outline[k] + outline[(k + 1) % 4]) / 2.0;
        int warp = 0;
        for (int y = 0; y < drawn.image.height(); ++y)
            for (int x = 0; x < drawn.image.width(); ++x) {
                const QPointF c(x + 0.5, y + 0.5);
                if (!isWarpLine(drawn.image.pixel(x, y)) || outline.containsPoint(c, Qt::OddEvenFill) ||
                    std::ranges::any_of(handles, [&](const QPointF& h) { return QLineF(c, h).length() <= kHandleReach; }))
                    continue;
                double least = 1e30;
                for (int k = 0; k < 4; ++k) {
                    const QPointF a = outline[k], ab = outline[(k + 1) % 4] - a;
                    const double t = std::clamp(QPointF::dotProduct(c - a, ab) / QPointF::dotProduct(ab, ab), 0.0, 1.0);
                    least = std::min(least, QLineF(c, a + ab * t).length());
                }
                warp += least > kLineReach ? 1 : 0;
            }
        EXPECT_EQ(warp, 0) << perspective;
    }
}

// The ants follow a Shift key pressed or let go with the pointer still: the dragged rectangle squares at once.
TEST(MarqueeToolTest, ShiftKeySquaresTheAnts) {
    Document doc(kDoc, Qt::white);
    ToolBox tools;
    BareHost host(&doc, &tools);
    MarqueeTool tool(host);
    ToolPointer p;
    p.sample.kind = PointerKind::Mouse;
    p.doc = p.widget = QPointF(100.5, 75.5);
    tool.press(p);
    p.doc = p.widget = QPointF(130.5, 85.5);
    tool.move(p);
    EXPECT_EQ(tool.dragRect(), QRect(QPoint(100, 75), QPoint(130, 85)));
    tool.modifiersChanged(Qt::ShiftModifier);
    EXPECT_EQ(tool.dragRect(), QRect(QPoint(100, 75), QPoint(130, 105)));
    tool.modifiersChanged(Qt::NoModifier);
    EXPECT_EQ(tool.dragRect(), QRect(QPoint(100, 75), QPoint(130, 85)));
    tool.cancel();
}

TEST(SelectionPenToolTest, ReportsWhereItPainted) {
    Document doc(kDoc, Qt::white);
    ToolBox tools;
    tools.selectOrCreateToolOfType(ToolType::SelectionPen);
    BrushSettings s = tools.settings();
    s.size = 100;
    s.pressureSize = false;
    s.stabilizer = StabilizerLevel{};
    tools.setSettings(s);
    BareHost host(&doc, &tools);
    SelectionPenTool tool(host, &doc, SelectionBrush::Pen);
    ToolPointer p;
    p.sample.pos = QPointF(40.5, 70.5);
    tool.press(p);
    for (double x = 44.5; x <= 80.5; x += 4.0) {
        p.sample.pos = QPointF(x, 70.5);
        tool.move(p);
    }
    tool.waitUntilCaughtUp();  // it paints on a thread of its own
    const std::optional<QRect> painted = tool.takeLiveSelectionChange();
    ASSERT_TRUE(painted);
    EXPECT_TRUE(painted->contains(QPoint(60, 70)));
    EXPECT_LE(painted->height(), Tile::kSize) << "the tiles the stroke replaced, one row of them";
    EXPECT_TRUE(tool.takeLiveSelectionChange()->isEmpty());
    tool.cancel();
    EXPECT_TRUE(tool.takeLiveSelectionChange()->contains(*painted));
    EXPECT_FALSE(doc.selection());
}

TEST_F(CanvasToolsTest, MoveToolMovesTheLayerAsOneUndoStep) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Move);
    const int before = r.steps();
    r.press({70.5, 50.5});
    r.move({80.5, 55.5});
    r.move({85.5, 60.5});
    EXPECT_EQ(r.steps(), before);
    ASSERT_NE(r.canvas.transformSession(), nullptr);
    EXPECT_EQ(r.canvas.transformSession()->kind(), TransformSession::Kind::Move);
    r.release({85.5, 60.5});
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
    EXPECT_EQ(r.content(), QRect(75, 50, 40, 40));
    EXPECT_EQ(r.steps(), before + 1);
    ASSERT_TRUE(r.doc.undo());
    EXPECT_EQ(r.content(), QRect(60, 40, 40, 40));
}

TEST_F(CanvasToolsTest, MoveToolMovesOnlyTheSelectedPart) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({60, 40}, {79, 59});
    r.use(FixedTool::Move);
    r.drag({70.5, 50.5}, {120.5, 50.5});
    EXPECT_EQ(r.doc.currentLayer()->pixels.pixel(70, 50)[3], 0);
    EXPECT_EQ(r.doc.currentLayer()->pixels.pixel(120, 50)[3], kOne);
    EXPECT_EQ(r.doc.currentLayer()->pixels.pixel(90, 70)[3], kOne);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_EQ(r.doc.selection()->bounds(true), QRect(110, 40, 20, 20));
}

// A folder's mask chosen as the target: the Move tool moves that mask alone, not the layers in the folder.
TEST_F(CanvasToolsTest, MoveToolMovesFolderMask) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    const LayerId layer = r.doc.currentLayerId();
    const LayerId folder = r.doc.addFolder().value();
    ASSERT_TRUE(r.doc.moveLayer(layer, folder, 0));
    const QRect shown(60, 40, 20, 20);
    ASSERT_TRUE(r.doc.setSelection(selection::rectangle(r.doc.size(), QRectF(shown), false)));
    ASSERT_TRUE(r.doc.addLayerMask(folder));
    ASSERT_TRUE(r.doc.maskTarget());
    r.use(FixedTool::Move);
    const QPoint step(30, 10);
    r.drag({70.5, 50.5}, QPointF(70.5, 50.5) + QPointF(step));
    EXPECT_EQ(r.doc.layer(layer)->pixels.contentBounds(true), QRect(60, 40, 40, 40)) << "the layer stays";
    EXPECT_EQ(r.doc.layer(folder)->mask->bounds(true), shown.translated(step)) << "the folder's mask moved";
}

// A transform begun on the mask would preview the mask moving and commit to the pixels if the layer were chosen meanwhile: choosing
// the other one cancels it, as choosing another layer does.
TEST_F(CanvasToolsTest, TargetSwitchCancelsTransform) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    ASSERT_TRUE(r.doc.addLayerMask(r.doc.currentLayerId()));
    ASSERT_TRUE(r.doc.maskTarget());
    ASSERT_TRUE(r.canvas.beginTransform());
    ASSERT_NE(r.canvas.transformSession(), nullptr);
    r.doc.setMaskTarget(false);
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
}

// Undo with a Move or Transform open, when the undo takes the moved layer away (here, the New Frame that made it): the document
// tells the canvas the onion skins changed before it tells it the layers did, and the session is cancelled then, not followed onto
// a layer that is gone. The undo itself goes through.
TEST_F(CanvasToolsTest, UndoCancelsAMoveDrag) {
    r.paint(QRect(60, 40, 20, 20), Qt::blue);
    ASSERT_TRUE(r.doc.newFrame());
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Move);
    r.press({70.5, 50.5});
    r.move({85.5, 60.5});
    ASSERT_NE(r.canvas.transformSession(), nullptr);
    ASSERT_TRUE(r.doc.hasUnderlay()) << "frame 0's onion skin, which the undo takes away";
    ASSERT_TRUE(r.doc.undo());
    const int undoneTo = r.doc.undoStack()->index();
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
    EXPECT_EQ(r.doc.animation().frameCount(), 1);
    r.release({85.5, 60.5});
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
    EXPECT_EQ(r.doc.undoStack()->index(), undoneTo) << "nothing committed after the undo";
    EXPECT_TRUE(r.doc.undoStack()->canRedo());
    EXPECT_EQ(r.content(), QRect(60, 40, 20, 20)) << "frame 0's layer, untouched";
    ASSERT_TRUE(r.doc.redo());
    EXPECT_EQ(r.doc.animation().frameCount(), 2) << "the undo was the New Frame alone";
}

TEST_F(CanvasToolsTest, UndoCancelsAnOpenTransform) {
    r.paint(QRect(60, 40, 20, 20), Qt::blue);
    ASSERT_TRUE(r.doc.newFrame());
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    r.drag({100, 80}, {140, 120});
    ASSERT_NE(r.canvas.transformSession(), nullptr);
    ASSERT_TRUE(r.doc.hasUnderlay());
    ASSERT_TRUE(r.doc.undo());
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
    EXPECT_FALSE(r.canvas.hasTransform());
    EXPECT_EQ(r.content(), QRect(60, 40, 20, 20));
}

// The onion skins turned off with a transform open still only change what shows round it: the session stays and follows.
TEST_F(CanvasToolsTest, OnionToggleKeepsTransform) {
    r.paint(QRect(60, 40, 20, 20), Qt::blue);
    ASSERT_TRUE(r.doc.newFrame());
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    TimelineView view = r.doc.animation().view;
    view.onionSkin = false;
    r.doc.setTimelineView(view);
    EXPECT_NE(r.canvas.transformSession(), nullptr);
}

TEST_F(CanvasToolsTest, EscapeDropsAMoveDrag) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Move);
    const int before = r.steps();
    r.press({70.5, 50.5});
    r.move({90.5, 70.5});
    r.key(Qt::Key_Escape);
    r.release({90.5, 70.5});
    EXPECT_EQ(r.steps(), before);
    EXPECT_EQ(r.content(), QRect(60, 40, 40, 40));
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
}

TEST_F(CanvasToolsTest, EscapeDropsAMarqueeMoveDrag) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    const int before = r.steps();
    r.press({70.5, 50.5}, Qt::ControlModifier | Qt::ShiftModifier);
    r.move({90.5, 70.5}, Qt::ControlModifier | Qt::ShiftModifier);
    r.key(Qt::Key_Escape);
    r.release({90.5, 70.5});
    EXPECT_EQ(r.steps(), before);
    EXPECT_EQ(r.content(), QRect(60, 40, 40, 40));
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
}

// Copy, cut, paste and the layer turns commit the open move before they run, which can be while the move is still being dragged.
TEST_F(CanvasToolsTest, MoveDragOutlivesCommit) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Move);
    r.press({70.5, 50.5});
    r.move({80.5, 50.5});
    r.canvas.commitTransform();
    r.move({90.5, 50.5});
    r.release({90.5, 50.5});
    EXPECT_EQ(r.content(), QRect(70, 40, 40, 40));
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
}

TEST_F(CanvasToolsTest, MarqueeDragOutlivesCommit) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.press({70.5, 50.5}, Qt::ControlModifier | Qt::ShiftModifier);
    r.move({80.5, 50.5}, Qt::ControlModifier | Qt::ShiftModifier);
    r.canvas.commitTransform();
    r.move({90.5, 50.5}, Qt::ControlModifier | Qt::ShiftModifier);
    r.release({90.5, 50.5});
    EXPECT_EQ(r.content(), QRect(70, 40, 40, 40));
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
}

TEST_F(CanvasToolsTest, MarqueeCutAndMoveWithoutModifierKey) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({60, 40}, {99, 79});
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.cutAndMove = true;
    r.tools.setFixedOptions(o);
    r.drag({70.5, 50.5}, {90.5, 50.5});
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40));
    r.marquee({0, 0}, {10, 10});
    EXPECT_EQ(r.selected(), 121);
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40));
    r.marquee({100, 100}, {110, 110});
    r.drag({105.5, 105.5}, {150.5, 105.5}, Qt::ShiftModifier);
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40));
}

namespace {

// Whether the ants are drawn within a pixel of row y, between columns x0 and x1, on the canvas's widget.
bool antsAcross(const QImage& img, int y, int x0, int x1) {
    for (int x = x0; x <= x1; ++x)
        for (int dy = -1; dy <= 1; ++dy)
            if (qAlpha(img.pixel(x, y + dy)) > 0)
                return true;
    return false;
}

QImage antsOf(CanvasView& canvas) {
    QImage img(canvas.size(), QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    QPainter p(&img);
    canvas.paintSelectionOutline(p);
    return img;
}

}

// "Move the Outline Only": a drag inside the selection moves the outline, shown the whole drag, as one undo step; the pixels stay.
TEST_F(CanvasToolsTest, OutlineOnlyMovesTheOutline) {
    const QRect old(60, 40, 40, 40);
    r.paint(old, Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({60, 40}, {99, 79});
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.cutAndMove = true;
    o.marquee.moveOutlineOnly = true;
    r.tools.setFixedOptions(o);
    const int steps = r.steps();
    r.press({70.5, 50.5});
    r.move({85.5, 60.5});
    r.move({100.5, 70.5});
    EXPECT_EQ(r.canvas.transformSession(), nullptr) << "no pixels lifted";
    EXPECT_TRUE(r.canvas.showsSelection());
    const QImage ants = antsOf(r.canvas);
    // The top edge, from y = 40 to 60 and x 60–99 to 90–129: widget row 285, columns 390–429 (Rig::w).
    EXPECT_TRUE(antsAcross(ants, 285, 400, 425)) << "drawn where it's dragged";
    EXPECT_FALSE(antsAcross(ants, 265, 365, 385)) << "not where it was";
    EXPECT_EQ(r.steps(), steps) << "nothing done till the release";
    r.release({100.5, 70.5});
    EXPECT_EQ(r.steps(), steps + 1);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_EQ(r.doc.selection()->bounds(true), old.translated(30, 20));
    EXPECT_EQ(r.content(), old) << "the pixels stay";
    ASSERT_TRUE(r.doc.undo());
    EXPECT_EQ(r.doc.selection()->bounds(true), old);
}

// The Lasso shares the option: its drag inside the selection moves the outline alone, shown the whole drag; Esc drops a drag,
// and Ctrl+Shift moves the outline from anywhere.
TEST_F(CanvasToolsTest, LassoOutlineOnlyMovesTheOutline) {
    const QRect old(60, 40, 40, 40);
    r.paint(old, Qt::red);
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), old.topLeft(), old.bottomRight())));
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.moveOutlineOnly = true;
    r.tools.setFixedOptions(o);
    r.use(FixedTool::Lasso);
    const int steps = r.steps();
    r.press({70.5, 50.5});
    r.move({85.5, 60.5});
    r.move({100.5, 70.5});
    EXPECT_EQ(r.canvas.transformSession(), nullptr) << "no pixels lifted";
    EXPECT_TRUE(r.canvas.showsSelection());
    const QImage ants = antsOf(r.canvas);
    EXPECT_TRUE(antsAcross(ants, 285, 400, 425)) << "drawn where it's dragged";
    EXPECT_FALSE(antsAcross(ants, 265, 365, 385)) << "not where it was";
    r.release({100.5, 70.5});
    EXPECT_EQ(r.steps(), steps + 1);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_EQ(r.doc.selection()->bounds(true), old.translated(30, 20));
    EXPECT_EQ(r.content(), old) << "the pixels stay";

    r.press({105.5, 65.5});
    r.move({125.5, 65.5});
    r.key(Qt::Key_Escape);
    r.release({125.5, 65.5});
    EXPECT_EQ(r.doc.selection()->bounds(true), old.translated(30, 20)) << "Esc drops it";

    r.drag({20.5, 130.5}, {10.5, 125.5}, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(r.doc.selection()->bounds(true), old.translated(20, 15));
    EXPECT_EQ(r.content(), old);
}

// Ctrl+Shift moves the outline too, from anywhere; Esc drops the drag.
TEST_F(CanvasToolsTest, OutlineOnlyCtrlShiftAndEsc) {
    const QRect old(60, 40, 40, 40);
    r.paint(old, Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({60, 40}, {99, 79});
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.moveOutlineOnly = true;  // "Drag to Move" off: a plain drag inside selects
    r.tools.setFixedOptions(o);
    const Qt::KeyboardModifiers moves = Qt::ControlModifier | Qt::ShiftModifier;
    r.drag({150.5, 120.5}, {160.5, 125.5}, moves);
    EXPECT_EQ(r.doc.selection()->bounds(true), old.translated(10, 5));
    EXPECT_EQ(r.content(), old);
    const int steps = r.steps();
    r.press({75.5, 50.5}, moves);
    r.move({95.5, 50.5}, moves);
    r.key(Qt::Key_Escape);
    r.release({95.5, 50.5}, moves);
    EXPECT_EQ(r.steps(), steps);
    EXPECT_EQ(r.doc.selection()->bounds(true), old.translated(10, 5));
}

// "There should be a message saying 'There are no pixels in the selection to move'": a selection over none of the layer's pixels
// moves nothing, with the Rectangle, the Lasso and the Move tool alike. The selection is in the same tile as the paint, so only
// the pixels themselves tell. With "Move the Outline Only" on, the outline moves as usual, with no message.
TEST_F(CanvasToolsTest, NoPixelsToMoveSaysSo) {
    const QRect paint(60, 40, 30, 30);
    r.paint(paint, Qt::red);
    const QRect empty(100, 40, 20, 20);
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.cutAndMove = true;
    r.tools.setFixedOptions(o);
    for (const FixedTool tool : {FixedTool::Marquee, FixedTool::Lasso, FixedTool::Move}) {
        SCOPED_TRACE(fixedToolKey(tool).toStdString());
        (void)r.doc.setSelection(selection::marquee(r.doc.size(), empty.topLeft(), empty.bottomRight()));  // NoChange after the first
        ASSERT_EQ(r.doc.selection()->bounds(true), empty);
        r.use(tool);
        QStringList said;
        const QMetaObject::Connection heard =
            QObject::connect(&r.canvas, &CanvasView::message, [&said](const QString& text) { said << text; });
        const int steps = r.steps();
        r.press({105.5, 45.5});
        for (int i = 1; i <= 4; ++i)
            r.move(QPointF(105.5, 45.5) + QPointF(5, 5) * i);
        EXPECT_EQ(r.canvas.transformSession(), nullptr);
        r.release({125.5, 65.5});
        QObject::disconnect(heard);
        EXPECT_EQ(said, QStringList{QStringLiteral("There are no pixels in the selection to move")});
        EXPECT_EQ(r.steps(), steps);
        EXPECT_EQ(r.doc.selection()->bounds(true), empty) << "the selection stays";
        EXPECT_EQ(r.content(), paint);
    }

    o.marquee.moveOutlineOnly = true;
    r.tools.setFixedOptions(o);
    r.use(FixedTool::Marquee);
    SignalCounter messages(&r.canvas, &CanvasView::message);
    r.drag({105.5, 45.5}, {125.5, 65.5});
    EXPECT_EQ(messages.count(), 0);
    EXPECT_EQ(r.doc.selection()->bounds(true), empty.translated(20, 20));
}

// A plain Rectangle drag hides the old selection from its press; the document keeps it until the release, so Esc brings it back,
// and the new one is one undo step, as before.
TEST_F(CanvasToolsTest, NewMarqueeHidesTheOld) {
    r.use(FixedTool::Marquee);
    r.marquee({20, 20}, {79, 59});
    ASSERT_TRUE(r.canvas.showsSelection());
    r.press({120.5, 90.5});
    EXPECT_FALSE(r.canvas.showsSelection()) << "hidden on the press";
    EXPECT_TRUE(r.doc.selection()) << "kept by the document while the new one is drawn";
    r.move({150.5, 120.5});
    EXPECT_FALSE(r.canvas.showsSelection());
    r.key(Qt::Key_Escape);
    EXPECT_TRUE(r.canvas.showsSelection()) << "Esc brings it back";
    r.release({150.5, 120.5});
    const int steps = r.steps();
    r.marquee({120, 90}, {149, 119});
    EXPECT_TRUE(r.canvas.showsSelection());
    EXPECT_EQ(r.steps(), steps + 1);
    EXPECT_EQ(r.selected(), 30 * 30);
}

// Add, Subtract and Intersect combine with the old selection, so it stays shown while they're drawn; a press inside it with Cut
// and move on moves it, shown.
TEST_F(CanvasToolsTest, CombiningKeepsTheOldShown) {
    r.paint(QRect(20, 20, 60, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({20, 20}, {79, 59});
    for (const Qt::KeyboardModifiers mods : {Qt::KeyboardModifiers(Qt::ShiftModifier), Qt::KeyboardModifiers(Qt::AltModifier),
                                             Qt::ShiftModifier | Qt::AltModifier}) {
        r.press({120.5, 90.5}, mods);
        r.move({150.5, 120.5}, mods);
        EXPECT_TRUE(r.canvas.showsSelection()) << mods.toInt();
        r.key(Qt::Key_Escape);
        r.release({150.5, 120.5}, mods);
    }
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.cutAndMove = true;
    r.tools.setFixedOptions(o);
    r.press({40.5, 40.5});
    EXPECT_TRUE(r.canvas.transformSession()) << "moving";
    EXPECT_TRUE(r.canvas.showsSelection()) << "shown at the press (the drag's GPU preview hides it while it moves)";
    r.move({50.5, 40.5});
    r.release({50.5, 40.5});
    EXPECT_EQ(r.content(), QRect(30, 20, 60, 40));
}

// The Lasso hides the old selection from its first press to the path's close (a polygon's clicks between), unless it combines.
TEST_F(CanvasToolsTest, NewLassoHidesTheOld) {
    r.use(FixedTool::Marquee);
    r.marquee({20, 20}, {79, 59});
    FixedToolOptions o = r.tools.fixedOptions();
    o.lasso.mode = LassoMode::Polygonal;
    r.tools.setFixedOptions(o);
    r.use(FixedTool::Lasso);
    r.click({100.5, 80.5});
    EXPECT_FALSE(r.canvas.showsSelection());
    r.click({180.5, 80.5});
    EXPECT_FALSE(r.canvas.showsSelection()) << "between the polygon's clicks";
    r.key(Qt::Key_Escape);
    EXPECT_TRUE(r.canvas.showsSelection()) << "Esc brings it back";
    r.click({100.5, 80.5}, Qt::ShiftModifier);
    EXPECT_TRUE(r.canvas.showsSelection()) << "adding to it";
    r.key(Qt::Key_Escape);
    r.click({100.5, 80.5});
    r.click({180.5, 80.5});
    r.click({140.5, 140.5});
    r.key(Qt::Key_Return);
    EXPECT_TRUE(r.canvas.showsSelection());
    EXPECT_EQ(r.doc.selection()->at(30, 30), 0) << "replaced";
}

// "If the lasso tool is chosen, and a tap happens inside an existing selection, it should move whatever is inside, similar to
// the behavior of the rectangular tool." It always moves, with no option for it; a drag from outside the selection selects.
TEST_F(CanvasToolsTest, LassoDragInsideMoves) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), QPoint(60, 40), QPoint(99, 79))));
    r.use(FixedTool::Lasso);
    const int steps = r.steps();
    r.drag({70.5, 50.5}, {90.5, 50.5});
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40));
    EXPECT_EQ(r.steps(), steps + 1);
    EXPECT_FALSE(r.canvas.transformSession()) << "the move ends with the drag";

    r.tap({150.5, 100.5}, {QPointF(30, 0), QPointF(30, 30), QPointF(0, 30)}, false);
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40)) << "from outside it selects";
    ASSERT_TRUE(r.doc.selection());
    EXPECT_GT(r.doc.selection()->at(175, 110), 0);
    EXPECT_EQ(r.doc.selection()->at(90, 50), 0);
}

// A tap inside the selection moves nothing, and starts no move.
TEST_F(CanvasToolsTest, LassoTapInsideMovesNothing) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Lasso);
    for (const bool withPen : {false, true}) {
        ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), QPoint(60, 40), QPoint(99, 79))));
        r.tap({70.5, 50.5}, tapWobble(), withPen);
        EXPECT_EQ(r.content(), QRect(60, 40, 40, 40)) << (withPen ? "pen" : "mouse");
        EXPECT_FALSE(r.canvas.transformSession());
    }
}

// Polygonal, with no outline started: a drag from inside the selection moves it, and a click there starts the outline as before.
// A click inside it once the outline has begun is a corner.
TEST_F(CanvasToolsTest, PolygonLassoDragInsideMoves) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), QPoint(60, 40), QPoint(99, 79))));
    FixedToolOptions o = r.tools.fixedOptions();
    o.lasso.mode = LassoMode::Polygonal;
    r.tools.setFixedOptions(o);
    r.use(FixedTool::Lasso);
    r.drag({70.5, 50.5}, {90.5, 50.5});
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40));

    r.click({90.5, 50.5});
    r.click({180.5, 50.5});
    r.click({180.5, 140.5});
    r.key(Qt::Key_Return);
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40));
    ASSERT_TRUE(r.doc.selection());
    EXPECT_GT(r.doc.selection()->at(170, 60), 0) << "the click inside began the outline";
    EXPECT_EQ(r.doc.selection()->at(85, 70), 0) << "replaced";

    r.click({10.5, 10.5});
    r.click({170.5, 70.5});  // inside the new selection: a corner
    r.click({10.5, 140.5});
    r.key(Qt::Key_Return);
    EXPECT_EQ(r.content(), QRect(80, 40, 40, 40));
    EXPECT_GT(r.doc.selection()->at(30, 70), 0);
}

// Shift or Alt at a press inside the selection still adds or subtracts.
TEST_F(CanvasToolsTest, LassoShiftInsideAdds) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    const QRect old(60, 40, 40, 40);
    r.use(FixedTool::Lasso);
    for (const Qt::KeyboardModifier key : {Qt::ShiftModifier, Qt::AltModifier}) {
        ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), old.topLeft(), old.bottomRight())));
        r.tap({70.5, 50.5}, {QPointF(100, 0), QPointF(100, 60), QPointF(0, 60)}, false, key);
        EXPECT_EQ(r.content(), old) << int(key);
        if (key == Qt::ShiftModifier)
            EXPECT_GT(r.selected(), old.width() * old.height());
        else
            EXPECT_LT(r.selected(), old.width() * old.height());
    }
}

// Esc during a Lasso move drops it, as during the Rectangle's (EscapeDropsAMarqueeMoveDrag).
TEST_F(CanvasToolsTest, EscapeDropsALassoMoveDrag) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), QPoint(60, 40), QPoint(99, 79))));
    r.use(FixedTool::Lasso);
    const int before = r.steps();
    r.press({70.5, 50.5});
    r.move({90.5, 70.5});
    ASSERT_TRUE(r.canvas.transformSession()) << "moving";
    r.key(Qt::Key_Escape);
    r.release({90.5, 70.5});
    EXPECT_EQ(r.steps(), before);
    EXPECT_EQ(r.content(), QRect(60, 40, 40, 40));
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
    EXPECT_FALSE(r.doc.selection()->isEmpty()) << "the selection stays";
}

// As MarqueeDragOutlivesCommit: the move committed under the Lasso's drag just ends, and the next drag draws an outline.
TEST_F(CanvasToolsTest, LassoDragOutlivesCommit) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), QPoint(60, 40), QPoint(99, 79))));
    r.use(FixedTool::Lasso);
    r.press({70.5, 50.5});
    r.move({80.5, 50.5});
    ASSERT_TRUE(r.canvas.transformSession());
    r.canvas.commitTransform();
    r.move({90.5, 50.5});
    r.release({90.5, 50.5});
    EXPECT_EQ(r.content(), QRect(70, 40, 40, 40));
    EXPECT_EQ(r.canvas.transformSession(), nullptr);

    r.tap({150.5, 100.5}, {QPointF(30, 0), QPointF(30, 30), QPointF(0, 30)}, false);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_GT(r.doc.selection()->at(175, 110), 0) << "a new outline";
}

// A drag from inside the selection on a locked layer is a refused move: it says why, nothing changes, and the Lasso carries on.
TEST_F(CanvasToolsTest, LassoMoveOnLockedIsRefused) {
    SignalCounter messages(&r.canvas, &CanvasView::message);
    const QRect old(60, 40, 40, 40);
    r.paint(old, Qt::red);
    LayerProps props = r.doc.currentLayer()->props;
    props.locked = true;
    ASSERT_TRUE(r.doc.setLayerProps(r.doc.currentLayerId(), props));
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), old.topLeft(), old.bottomRight())));
    r.use(FixedTool::Lasso);
    const int steps = r.steps();
    r.drag({70.5, 50.5}, {90.5, 50.5});
    EXPECT_EQ(messages.count(), 1);
    EXPECT_EQ(r.steps(), steps);
    EXPECT_EQ(r.content(), old);
    EXPECT_EQ(r.selected(), old.width() * old.height());
    EXPECT_EQ(r.canvas.transformSession(), nullptr);

    r.tap({150.5, 100.5}, {QPointF(30, 0), QPointF(30, 30), QPointF(0, 30)}, false);
    ASSERT_TRUE(r.doc.selection());
    EXPECT_GT(r.doc.selection()->at(175, 110), 0) << "a drag from outside still selects";
}

// Ctrl+Shift moves from anywhere, as with the Rectangle.
TEST_F(CanvasToolsTest, LassoCtrlShiftDragMoves) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Lasso);
    r.drag({20.5, 20.5}, {30.5, 30.5}, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(r.content(), QRect(70, 50, 40, 40));
    EXPECT_FALSE(r.doc.selection());
}

// Over the selection the Lasso shows the move cursor, as the Rectangle does.
TEST_F(CanvasToolsTest, LassoShowsMoveCursorInside) {
    ASSERT_TRUE(r.doc.setSelection(selection::marquee(r.doc.size(), QPoint(60, 40), QPoint(99, 79))));
    r.use(FixedTool::Lasso);
    r.move({70.5, 50.5});
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::SizeAllCursor);
    r.move({150.5, 100.5});
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::CrossCursor);
}

TEST_F(CanvasToolsTest, CtrlShiftDragMoves) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.drag({70.5, 50.5}, {80.5, 60.5}, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(r.content(), QRect(70, 50, 40, 40));
    EXPECT_FALSE(r.doc.selection());
}

TEST_F(CanvasToolsTest, ArrowKeysNudge) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({60, 40}, {79, 59});
    const int before = r.steps();
    r.key(Qt::Key_Right, Qt::ControlModifier);
    EXPECT_EQ(r.steps(), before + 1);
    EXPECT_EQ(r.doc.currentLayer()->pixels.pixel(60, 50)[3], 0);
    EXPECT_EQ(r.doc.currentLayer()->pixels.pixel(80, 50)[3], kOne);
    EXPECT_EQ(r.doc.selection()->bounds(true), QRect(61, 40, 20, 20));
    r.key(Qt::Key_Down, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(r.doc.selection()->bounds(true), QRect(61, 50, 20, 20));

    const TiledImage layerBefore = r.doc.currentLayer()->pixels;
    r.key(Qt::Key_Left, Qt::AltModifier);
    EXPECT_EQ(r.doc.selection()->bounds(true), QRect(60, 50, 20, 20));
    EXPECT_EQ(r.doc.currentLayer()->pixels.tiles(), layerBefore.tiles());
    EXPECT_EQ(r.doc.undoStack()->undoText(), QStringLiteral("Nudge Selection"));
}

TEST_F(CanvasToolsTest, ArrowsNudgeOrScroll) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    const QPointF pan = r.doc.view().pan;
    r.key(Qt::Key_Right);
    EXPECT_NE(r.doc.view().pan, pan);
    EXPECT_EQ(r.content(), QRect(60, 40, 40, 40));
    r.use(FixedTool::Move);
    r.key(Qt::Key_Right);
    EXPECT_EQ(r.content(), QRect(61, 40, 40, 40));
    r.key(Qt::Key_Up, Qt::ShiftModifier);
    EXPECT_EQ(r.content(), QRect(61, 30, 40, 40));
}

TEST_F(CanvasToolsTest, TransformAppliesOnEnter) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    SignalCounter changes(&r.canvas, &CanvasView::transformChanged);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    EXPECT_TRUE(r.canvas.hasTransform());
    EXPECT_EQ(changes.count(), 1);
    const int before = r.steps();
    r.drag({140, 100}, {180, 140});
    EXPECT_EQ(r.steps(), before);
    EXPECT_NEAR(r.canvas.transformSession()->quad().corner[2].x(), 180, 1e-6);
    r.key(Qt::Key_Return);
    EXPECT_FALSE(r.canvas.hasTransform());
    EXPECT_EQ(changes.count(), 2);
    EXPECT_EQ(r.steps(), before + 1);
    // With the default Final quality's soft edge (Bicubic), which reaches past the box at twice the size.
    EXPECT_EQ(r.content(), QRect(100, 60, 80, 80).adjusted(-3, -3, 3, 3));
    ASSERT_TRUE(r.doc.undo());
    EXPECT_EQ(r.content(), QRect(100, 60, 40, 40));
}

TEST_F(CanvasToolsTest, EscapeAndCancelRestoreTheLayer) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    const int before = r.steps();
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    r.drag({140, 100}, {180, 140});
    r.key(Qt::Key_Escape);
    EXPECT_FALSE(r.canvas.hasTransform());
    EXPECT_EQ(r.steps(), before);
    EXPECT_EQ(r.content(), QRect(100, 60, 40, 40));

    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Rotate));
    r.drag({300, 100}, {300, 200});
    r.canvas.cancelTransform();
    EXPECT_FALSE(r.canvas.hasTransform());
    EXPECT_EQ(r.steps(), before);
}

TEST_F(CanvasToolsTest, TransformFollowsOptions) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    ASSERT_TRUE(r.canvas.beginTransform());
    EXPECT_EQ(r.canvas.transformSession()->mode(), TransformMode::Resize);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Deform));
    EXPECT_EQ(r.canvas.transformSession()->mode(), TransformMode::Deform);
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.perspective = 60;
    o.marquee.final = transform::Interpolation::Lanczos2;
    r.tools.setFixedOptions(o);
    EXPECT_NEAR(r.canvas.transformSession()->perspective(), 0.6, 1e-9);
    EXPECT_EQ(r.canvas.transformSession()->options().final, transform::Interpolation::Lanczos2);
}

TEST_F(CanvasToolsTest, TransformRefusesEmptyOrLocked) {
    SignalCounter messages(&r.canvas, &CanvasView::message);
    EXPECT_FALSE(r.canvas.beginTransform());
    EXPECT_EQ(messages.count(), 1);
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    LayerProps props = r.doc.currentLayer()->props;
    props.locked = true;
    ASSERT_TRUE(r.doc.setLayerProps(r.doc.currentLayerId(), props));
    EXPECT_FALSE(r.canvas.beginTransform());
    EXPECT_EQ(messages.count(), 2);
}

// A selection over none of the layer's pixels: Transform refuses it, as Move does, where it opened on the empty selection's box.
TEST_F(CanvasToolsTest, TransformRefusesEmptyPick) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({10, 10}, {29, 29});
    QStringList said;
    QObject::connect(&r.canvas, &CanvasView::message, &r.canvas, [&said](const QString& text) { said << text; });
    EXPECT_FALSE(r.canvas.beginTransform());
    EXPECT_EQ(r.canvas.transformSession(), nullptr);
    EXPECT_EQ(said, QStringList{QStringLiteral("There are no pixels in the selection to transform")});
    r.marquee({90, 50}, {119, 79});
    EXPECT_TRUE(r.canvas.beginTransform()) << "with some of its pixels in the selection it opens";
}

// Ctrl+T on a folder: the canvas opens it, a drag inside the box slides the layers in it, and Enter applies that as one undo step.
TEST_F(CanvasToolsTest, TransformTakesAFolder) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    const LayerId layer = r.doc.currentLayerId();
    const LayerId folder = r.doc.addFolder().value();
    ASSERT_TRUE(r.doc.moveLayer(layer, folder, 0));
    r.doc.setCurrentLayer(folder);
    const int before = r.steps();
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    r.drag({110, 70}, {130, 80});
    r.key(Qt::Key_Return);
    EXPECT_FALSE(r.canvas.hasTransform());
    EXPECT_EQ(r.doc.layer(layer)->pixels.contentBounds(true), QRect(120, 70, 40, 40));
    EXPECT_EQ(r.steps(), before + 1);
}

// The canvas says why, in the wording asked for on 2026-12-21.
TEST_F(CanvasToolsTest, HiddenInFolderIsSaid) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    const LayerId layer = r.doc.currentLayerId();
    const LayerId folder = r.doc.addFolder().value();
    ASSERT_TRUE(r.doc.moveLayer(layer, folder, 0));
    LayerProps props = r.doc.layer(layer)->props;
    props.visible = false;
    ASSERT_TRUE(r.doc.setLayerProps(layer, props));
    r.doc.setCurrentLayer(folder);
    QStringList said;
    QObject::connect(&r.canvas, &CanvasView::message, &r.canvas, [&said](const QString& text) { said << text; });
    EXPECT_FALSE(r.canvas.beginTransform());
    EXPECT_EQ(said, QStringList{QStringLiteral("You cannot transform a hidden layer. This folder contains at least one hidden layer.")});
}

TEST_F(CanvasToolsTest, DocChangeDropsTransform) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    ASSERT_TRUE(r.doc.addLayer());
    EXPECT_FALSE(r.canvas.hasTransform());
}

TEST_F(CanvasToolsTest, TransformMovesTheSelectionToo) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({100, 60}, {119, 79});
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    r.drag({110, 70}, {160, 70});
    r.canvas.commitTransform();
    EXPECT_EQ(r.doc.selection()->bounds(true), QRect(150, 60, 20, 20));
    EXPECT_EQ(r.doc.currentLayer()->pixels.pixel(160, 70)[3], kOne);
}

TEST_F(CanvasToolsTest, HandleDragUsesGpuPreview) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Freeform));
    TransformSession* s = r.canvas.transformSession();
    ASSERT_NE(s, nullptr);
    EXPECT_TRUE(s->gpuPreview());
    const std::uint64_t cpu = s->cpuPreviewCount();

    r.press({140, 100});
    for (int i = 1; i <= 8; ++i)
        r.move(QPointF(140, 100) + QPointF(5, 4) * i);
    EXPECT_EQ(s->cpuPreviewCount(), cpu);
    EXPECT_EQ(s->gpuPreviewSteps(), 8u);
    EXPECT_TRUE(s->gpuPreviewActive());
    EXPECT_NEAR(s->floatingQuad().corner[2].x(), 180, 1e-6);
    EXPECT_NEAR(s->floatingQuad().corner[2].y(), 132, 1e-6);

    r.release({180, 132});
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 1);
    EXPECT_FALSE(s->gpuPreviewActive());
    const int before = r.steps();
    r.key(Qt::Key_Return);
    EXPECT_EQ(r.steps(), before + 1);
    EXPECT_EQ(r.content(), QRect(100, 60, 80, 72).adjusted(-3, -3, 4, 3)) << "with Bicubic's soft edge";
}

// A warp dragged through the tool is drawn by the GPU, through the canvas's own painting, close to the picture the CPU makes when
// the drag ends (the box drawn over both alike), Bicubic in every quality. Measured on Mesa: within 12 levels but at 6 pixels, up
// to 54 at the blue square's hard edge where the drag shrinks the picture, as for a shrunk quad: a mipmap level stands in for part
// of the kernel's widening.
TEST_F(CanvasToolsTest, WarpDragDrawsOnGl) {
    DOODLEBOLD_NEEDS_OPENGL();
    constexpr int kNearLevels = 12;  // of 255, what nearly every pixel keeps within
    constexpr int kMostPastNear = 20;  // pixels past it, at hard edges where the picture shrinks
    constexpr int kMostLevels = 64;  // and the most there, with room over Mesa's for another renderer's rounding
    r.paint(QRect(60, 40, 80, 60), Qt::red);
    r.paint(QRect(80, 55, 30, 25), Qt::blue);
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.dragging = o.marquee.preview = o.marquee.final = transform::Interpolation::Bicubic;
    r.tools.setFixedOptions(o);
    r.canvas.show();
    QElapsedTimer shown;
    shown.start();
    while (!r.canvas.isValid() && shown.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    ASSERT_TRUE(r.canvas.isValid());
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Warp));
    TransformSession* s = r.canvas.transformSession();
    ASSERT_TRUE(s && s->warping() && s->gpuPreview());
    const QImage before = r.canvas.grabFramebuffer();
    const QPointF point = s->warp().at(2, 1);  // an inner point
    r.press(point);
    for (int i = 1; i <= 4; ++i)
        r.move(point + QPointF(5, 4) * i);
    ASSERT_TRUE(s->gpuPreviewActive());
    const QImage dragged = r.canvas.grabFramebuffer();
    r.release(point + QPointF(20, 16));
    ASSERT_FALSE(s->gpuPreviewActive());
    const QImage settled = r.canvas.grabFramebuffer();
    ASSERT_EQ(dragged.size(), settled.size());
    int most = 0, pastNear = 0, moved = 0;
    for (int y = 0; y < dragged.height(); ++y)
        for (int x = 0; x < dragged.width(); ++x) {
            const QRgb a = dragged.pixel(x, y), b = settled.pixel(x, y);
            const int by = std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
            most = std::max(most, by);
            pastNear += by > kNearLevels ? 1 : 0;
            moved += before.pixel(x, y) != b ? 1 : 0;
        }
    EXPECT_GT(moved, 100) << "the warp shows";
    EXPECT_LE(pastNear, kMostPastNear);
    EXPECT_LE(most, kMostLevels);
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(dragged), QStringLiteral("warp_drag_gpu")));
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(settled), QStringLiteral("warp_drag_settled")));
}

TEST_F(CanvasToolsTest, PausedDragGetsCpuPreview) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Freeform));
    TransformSession* s = r.canvas.transformSession();
    const std::uint64_t cpu = s->cpuPreviewCount();
    r.press({140, 100});
    QElapsedTimer waited;
    waited.start();  // before the move, which starts the wait it measures and can itself take a while
    r.move({160, 120});
    ASSERT_TRUE(s->gpuPreviewActive());
    while (s->gpuPreviewActive() && waited.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    EXPECT_FALSE(s->gpuPreviewActive());
    EXPECT_EQ(s->cpuPreviewCount(), cpu + 1);
    EXPECT_GE(waited.elapsed(), CanvasView::kSettleMs - 20);
    r.release({160, 120});
}

// The Perspective slider moved after a Deform draws its steps as a drag does, and the Preview quality comes once it rests, through
// the canvas's settle timer.
TEST_F(CanvasToolsTest, PerspectiveSettlesAfterSliding) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Deform));
    TransformSession* s = r.canvas.transformSession();
    r.drag({100, 60}, {112, 70});  // the top-left corner pulled in
    ASSERT_FALSE(s->isIdentity());
    const std::uint64_t cpu = s->cpuPreviewCount();
    FixedToolOptions o = r.tools.fixedOptions();
    constexpr int kSteps = 3;
    for (int i = 1; i <= kSteps; ++i) {
        o.marquee.perspective = 10 * i;
        r.tools.setFixedOptions(o);
    }
    EXPECT_TRUE(s->previewUnsettled());
    const std::uint64_t stepped = s->gpuPreview() ? 0 : kSteps;  // without the GPU, each step in the Dragging quality
    EXPECT_EQ(s->cpuPreviewCount(), cpu + stepped);
    QElapsedTimer waited;
    waited.start();
    while (s->previewUnsettled() && waited.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    EXPECT_FALSE(s->previewUnsettled());
    EXPECT_EQ(s->cpuPreviewCount(), cpu + stepped + 1);
}

// "When I'm dragging a selection, the selection outline should not disappear": while the GPU draws the dragged pixels, the
// outline is drawn where they are, the whole drag.
TEST_F(CanvasToolsTest, OutlineStaysWhileMoving) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({60, 40}, {99, 79});
    FixedToolOptions o = r.tools.fixedOptions();
    o.marquee.cutAndMove = true;
    r.tools.setFixedOptions(o);
    r.press({70.5, 50.5});
    r.move({85.5, 70.5});
    r.move({100.5, 100.5});
    ASSERT_NE(r.canvas.transformSession(), nullptr);
    ASSERT_TRUE(r.canvas.transformSession()->gpuPreviewActive());
    EXPECT_TRUE(r.canvas.showsSelection());
    const QImage moved = antsOf(r.canvas);
    // The top edge, from y = 40 to 90 and x 60–99 to 90–129: widget row 315, columns 390–429 (Rig::w).
    EXPECT_TRUE(antsAcross(moved, 315, 395, 425)) << "drawn where the pixels are";
    EXPECT_FALSE(antsAcross(moved, 265, 365, 395)) << "not where they were";
    r.release({100.5, 100.5});
    EXPECT_TRUE(r.canvas.showsSelection());
    EXPECT_TRUE(antsAcross(antsOf(r.canvas), 315, 395, 425)) << "and after";
}

// The selection's outline, carried with a Deform box while a corner is dragged, stays within the box's outline (and a line's width
// round it) when the corner is pulled past the diagonal and the box folds: its inner edges had been carried past it.
TEST_F(CanvasToolsTest, CarriedOutlineStaysInTheBox) {
    r.paint(QRect(10, 10, 180, 130), Qt::red);
    // Notched at the bottom-left, so the outline also runs inside the box next to the corner pulled in, where the fold carries it.
    const SelectionMask top = selection::marquee(kDoc, QPoint(10, 10), QPoint(189, 119));
    ASSERT_TRUE(r.doc.setSelection(
        selection::combine(top, selection::marquee(kDoc, QPoint(30, 120), QPoint(189, 139)), selection::CombineMode::Add)));
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Deform));
    TransformSession* s = r.canvas.transformSession();
    r.press({10, 140});
    r.move({70, 100});
    r.move({130, 60});  // the bottom-left corner past the diagonal from the top-left to the bottom-right
    ASSERT_TRUE(s->gpuPreviewActive());
    ASSERT_FALSE(transform::isConvex(s->floatingQuad()));
    const QImage ants = antsOf(r.canvas);
    const transform::Quad q = s->floatingQuad();
    const QPolygonF outline({Rig::w(q.corner[0]), Rig::w(q.corner[1]), Rig::w(q.corner[2]), Rig::w(q.corner[3])});
    constexpr double kAllowed = 3.0;  // screen pixels: the clip's 2 round the outline, and the ants' own pixel
    int past = 0;
    for (int y = 0; y < ants.height(); ++y)
        for (int x = 0; x < ants.width(); ++x) {
            const QPointF c(x + 0.5, y + 0.5);
            if (qAlpha(ants.pixel(x, y)) == 0 || outline.containsPoint(c, Qt::OddEvenFill))
                continue;
            double least = 1e30;
            for (int k = 0; k < 4; ++k) {
                const QPointF a = outline[k], ab = outline[(k + 1) % 4] - a;
                const double t = std::clamp(QPointF::dotProduct(c - a, ab) / QPointF::dotProduct(ab, ab), 0.0, 1.0);
                least = std::min(least, QLineF(c, a + ab * t).length());
            }
            past += least > kAllowed ? 1 : 0;
        }
    EXPECT_EQ(past, 0);
    r.release({130, 60});
}

// The same for a Lasso's move and a transform's handles; the selection is the Magic Wand's.
TEST_F(CanvasToolsTest, OutlineStaysForEveryDrag) {
    r.paint(QRect(60, 40, 40, 40), Qt::red);
    r.use(FixedTool::MagicWand);
    FixedToolOptions o = r.tools.fixedOptions();
    o.wand.mode = selection::WandMode::SimilarColour;
    r.tools.setFixedOptions(o);
    r.click({70.5, 50.5});
    ASSERT_TRUE(r.doc.selection());
    r.use(FixedTool::Lasso);
    r.press({70.5, 50.5});
    for (int i = 1; i <= 4; ++i)
        r.move(QPointF(70.5, 50.5) + QPointF(10, 0) * i);
    ASSERT_NE(r.canvas.transformSession(), nullptr);
    ASSERT_TRUE(r.canvas.transformSession()->gpuPreviewActive());
    EXPECT_TRUE(r.canvas.showsSelection());
    EXPECT_TRUE(antsAcross(antsOf(r.canvas), 265, 405, 435)) << "the top edge, 40 px right";
    r.release({110.5, 50.5});

    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Freeform));
    r.press({140, 80});  // the bottom right corner, now at (140, 80)
    r.move({160, 100});
    ASSERT_TRUE(r.canvas.transformSession()->gpuPreviewActive());
    EXPECT_TRUE(r.canvas.showsSelection());
    const QImage dragged = antsOf(r.canvas);
    EXPECT_TRUE(antsAcross(dragged, 265, 405, 435)) << "the top edge stays";
    // The bottom edge now runs from (100, 80) to (160, 100): at x 120–135 it is 7–12 px lower, and at x 130 it is at y 90.
    EXPECT_FALSE(antsAcross(dragged, 305, 420, 435)) << "the bottom edge went with its corner";
    EXPECT_TRUE(antsAcross(dragged, 315, 429, 431)) << "to here";
    r.release({160, 100});
}

TEST_F(CanvasToolsTest, NavigationToolsUseLeftButton) {
    r.paint(QRect(0, 0, 200, 150), QColor(30, 60, 90));
    r.use(FixedTool::Hand);
    const QPointF pan = r.doc.view().pan;
    r.drag({100, 75}, {130, 95});
    EXPECT_EQ(r.doc.view().pan, pan + QPointF(30, 20));

    r.use(FixedTool::Zoom);
    const double zoom = r.doc.view().zoom;
    r.drag({100, 75}, {200, 75});
    EXPECT_GT(r.doc.view().zoom, zoom);

    r.use(FixedTool::Rotate);
    r.drag({150, 75}, {100, 125});
    EXPECT_NE(r.doc.view().rotationDeg, 0.0);

    r.canvas.resetAngle();
    r.canvas.resetView();
    r.use(FixedTool::Eyedropper);
    r.click({50.5, 50.5});
    EXPECT_EQ(r.tools.color(), QColor(30, 60, 90));
}

TEST(SelectionOverlayTest, AntsHaveEightPixelPeriod) {
    const SelectionMask rect = selection::marquee(QSize(100, 60), QPoint(10, 10), QPoint(49, 29));
    SelectionOverlay overlay;
    QImage img(100, 60, QImage::Format_ARGB32);
    img.fill(Qt::gray);
    {
        QPainter p(&img);
        overlay.paint(p, QTransform(), 0, &rect);
    }
    EXPECT_TRUE(overlay.hasOutline());
    // Along the top edge (y = 10): 4 px of black dashes, 4 px of the white line below them, repeating.
    int black = 0, white = 0;
    for (int x = 12; x < 40; ++x) {
        const QRgb c = img.pixel(x, 10) != QColor(Qt::gray).rgb() ? img.pixel(x, 10) : img.pixel(x, 9);
        black += qGray(c) < 60;
        white += qGray(c) > 200;
    }
    EXPECT_GT(black, 8);
    EXPECT_GT(white, 8);
    EXPECT_NEAR(double(black) / white, 1.0, 0.35);
    EXPECT_EQ(img.pixel(30, 20), QColor(Qt::gray).rgb());
    EXPECT_EQ(img.pixel(80, 50), QColor(Qt::gray).rgb());
}

TEST(SelectionOverlayTest, FollowsTheViewTransformAndMarches) {
    const SelectionMask rect = selection::marquee(QSize(100, 60), QPoint(10, 10), QPoint(19, 19));
    SelectionOverlay overlay;
    const auto render = [&](const QTransform& t, int phase) {
        QImage img(200, 120, QImage::Format_ARGB32);
        img.fill(Qt::gray);
        QPainter p(&img);
        overlay.paint(p, t, phase, &rect);
        return img;
    };
    const QImage plain = render(QTransform(), 0);
    const QImage zoomed = render(QTransform::fromScale(2, 2), 0);
    const QImage later = render(QTransform(), 3);
    EXPECT_NE(plain, zoomed);
    EXPECT_NE(plain, later);
    const auto columnHasInk = [](const QImage& img, int x) {
        for (int y = 0; y < img.height(); ++y)
            if (img.pixel(x, y) != QColor(Qt::gray).rgb())
                return true;
        return false;
    };
    EXPECT_TRUE(columnHasInk(plain, 10) || columnHasInk(plain, 9));
    EXPECT_FALSE(columnHasInk(plain, 30));
    EXPECT_TRUE(columnHasInk(zoomed, 30));
    EXPECT_FALSE(columnHasInk(zoomed, 15));
}

// A carried outline is drawn where the carry puts it, from the outline already built.
TEST(SelectionOverlayTest, DrawsTheOutlineCarried) {
    const SelectionMask rect = selection::marquee(QSize(100, 60), QPoint(10, 10), QPoint(19, 19));
    SelectionOverlay overlay;
    QImage img(100, 60, QImage::Format_ARGB32);
    img.fill(Qt::gray);
    {
        QPainter p(&img);
        overlay.paint(p, QTransform(), 0, &rect, [](const QPointF& d) { return d + QPointF(40, 20); });
    }
    const auto inkNear = [&img](int x, int y) {
        for (int dy = -1; dy <= 1; ++dy)
            if (img.pixel(x, y + dy) != QColor(Qt::gray).rgb())
                return true;
        return false;
    };
    EXPECT_TRUE(inkNear(55, 30)) << "the top edge, carried";
    EXPECT_FALSE(inkNear(15, 10)) << "not where it was";
}

TEST(SelectionOverlayTest, RebuildsOnlyWhenInvalid) {
    const SelectionMask a = selection::marquee(QSize(100, 60), QPoint(10, 10), QPoint(19, 19));
    const SelectionMask b = selection::marquee(QSize(100, 60), QPoint(40, 30), QPoint(59, 49));
    SelectionOverlay overlay;
    QImage img(100, 60, QImage::Format_ARGB32);
    QPainter p(&img);
    overlay.paint(p, QTransform(), 0, &a);
    EXPECT_TRUE(overlay.hasOutline());
    overlay.paint(p, QTransform(), 0, &b);  // not invalidated: still draws the old outline (the owner must invalidate)
    overlay.invalidate();
    overlay.paint(p, QTransform(), 0, nullptr);
    EXPECT_FALSE(overlay.hasOutline());
}

TEST_F(CanvasToolsTest, SelectionVisibilityIsPerCanvas) {
    EXPECT_TRUE(r.canvas.selectionVisible());
    r.canvas.setSelectionVisible(false);
    EXPECT_FALSE(r.canvas.selectionVisible());
    r.use(FixedTool::Marquee);
    r.marquee({20, 20}, {79, 59});
    EXPECT_TRUE(r.doc.selection());
    r.canvas.setSelectionVisible(true);
    EXPECT_TRUE(r.canvas.selectionVisible());
}

TEST_F(CanvasToolsTest, SpaceShowsTheHand) {
    r.use(FixedTool::Lasso);
    const auto key = [&](QEvent::Type type, int k, Qt::KeyboardModifiers mods) {
        QKeyEvent e(type, k, mods);
        QCoreApplication::sendEvent(&r.canvas, &e);
    };
    key(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::OpenHandCursor);
    key(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    // Ctrl pressed and released (its own key event need not carry Ctrl): Space afterwards is the hand again.
    key(QEvent::KeyPress, Qt::Key_Control, Qt::NoModifier);
    key(QEvent::KeyPress, Qt::Key_Space, Qt::ControlModifier);
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::SizeHorCursor);
    key(QEvent::KeyRelease, Qt::Key_Space, Qt::ControlModifier);
    key(QEvent::KeyRelease, Qt::Key_Control, Qt::ControlModifier);
    key(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::OpenHandCursor);
    key(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
}

namespace {

void penHover(CanvasView& canvas, const QPointF& at) {
    QTabletEvent pen(QEvent::TabletMove, QPointingDevice::primaryPointingDevice(), at, at, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, Qt::NoModifier,
                     Qt::NoButton, Qt::NoButton);
    QCoreApplication::sendEvent(&canvas, &pen);
}

}

// Moving the pen from a panel onto the canvas without touching the tablet hides the system cursor the moment it crosses the
// canvas's edge, and brings it back the moment it leaves; it had waited for a tap.
TEST_F(CanvasToolsTest, HoverHidesTheCursor) {
    r.stats.setProximity(true, InputDeviceInfo{});
    penHover(r.canvas, {-20.0, -20.0});
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
    penHover(r.canvas, Rig::w({50.5, 50.5}));
    ASSERT_NE(QGuiApplication::overrideCursor(), nullptr);
    EXPECT_EQ(QGuiApplication::overrideCursor()->shape(), Qt::BlankCursor);
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::BlankCursor);
    penHover(r.canvas, {-20.0, -20.0});
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
    r.stats.setProximity(false, InputDeviceInfo{});
}

// Feedback: "Im still seeing the cursor when using the mouse". On a desktop where the pen and the mouse share one pointer, the
// pen's own cursor showed as an arrow on top of the mouse's brush circle and hand: it was set back to an arrow whenever the mouse
// moved. It now stays hidden while the pen is over the canvas, whichever was used last.
TEST_F(CanvasToolsTest, MouseLeavesPenCursorHidden) {
    r.stats.setProximity(true, InputDeviceInfo{});
    const QPointF at = Rig::w({50.5, 50.5});
    penHover(r.canvas, at);
    EXPECT_TRUE(r.canvas.penCursorHidden());
    QMouseEvent mouse(QEvent::MouseMove, at, at, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&r.canvas, &mouse);
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr) << "the mouse's own cursor shows";
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::None);
    EXPECT_TRUE(r.canvas.penCursorHidden()) << "no arrow on top of it";
    penHover(r.canvas, {-20.0, -20.0});
    EXPECT_FALSE(r.canvas.penCursorHidden()) << "the pen off the canvas shows its arrow";
    r.stats.setProximity(false, InputDeviceInfo{});
}

// A pen already in range when the program started sends no proximity event: its first event says it's there.
TEST_F(CanvasToolsTest, PenInRangeKnownAtOnce) {
    ASSERT_FALSE(r.stats.inProximity());
    r.use(FixedTool::Lasso);
    penHover(r.canvas, Rig::w({50.5, 50.5}));
    EXPECT_TRUE(r.stats.inProximity());
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::Cross);
    r.stats.setProximity(false, InputDeviceInfo{});
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
}

// A canvas opened while the pen is hovering knows the pen is there.
TEST_F(CanvasToolsTest, NewCanvasKnowsThePen) {
    r.use(FixedTool::Lasso);
    r.stats.setProximity(true, InputDeviceInfo{});
    Document doc(kDoc, Qt::white);
    {
        CanvasView canvas(&doc, &r.stats);
        canvas.setToolBox(&r.tools);
        canvas.resize(400, 300);
        penHover(canvas, QPointF(100.5, 100.5));
        EXPECT_EQ(canvas.drawnCursor(), CanvasGlyph::Cross);
    }
    r.stats.setProximity(false, InputDeviceInfo{});
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
}

TEST_F(CanvasToolsTest, PenCursorIsDrawnByCanvas) {
    // Qt on Wayland can set the pen's cursor only while the mouse pointer is over the window (CanvasCursor.h): the
    // canvas draws the cursor and a blank override hides the pen's system cursor where Qt can reach it.
    r.use(FixedTool::Lasso);
    r.stats.setProximity(true, InputDeviceInfo{});
    const QPointF at = Rig::w({50.5, 50.5});
    QTabletEvent pen(QEvent::TabletMove, QPointingDevice::primaryPointingDevice(), at, at, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, Qt::NoModifier,
                     Qt::NoButton, Qt::NoButton);
    QCoreApplication::sendEvent(&r.canvas, &pen);
    ASSERT_NE(QGuiApplication::overrideCursor(), nullptr);
    EXPECT_EQ(QGuiApplication::overrideCursor()->shape(), Qt::BlankCursor);
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::Cross);
    QKeyEvent space(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    QCoreApplication::sendEvent(&r.canvas, &space);
    EXPECT_EQ(QGuiApplication::overrideCursor()->shape(), Qt::BlankCursor);
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::OpenHand);
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::BlankCursor) << "one hand, the drawn one";
    QMouseEvent mouse(QEvent::MouseMove, at, at, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&r.canvas, &mouse);
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::OpenHandCursor);
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::None);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    QCoreApplication::sendEvent(&r.canvas, &release);
    r.stats.setProximity(false, InputDeviceInfo{});
}

// "On Windows, when selecting something the cursor seems to disappear." The selection pens ask for no cursor, as the brush
// outline stands in for it; with the outline turned off nothing showed at all, with the mouse or the pen.
TEST_F(CanvasToolsTest, SelectionPensShowCross) {
    for (const ToolType type : {ToolType::SelectionPen, ToolType::SelectionEraser}) {
        r.tools.selectOrCreateToolOfType(type);
        r.canvas.setBrushOutline(true);
        r.move({10.5, 10.5});
        EXPECT_EQ(r.canvas.cursor().shape(), Qt::BlankCursor) << "the outline is the cursor";
        r.canvas.setBrushOutline(false);
        EXPECT_EQ(r.canvas.cursor().shape(), Qt::CrossCursor);
        r.press({10.5, 10.5});
        r.move({60.5, 60.5});
        EXPECT_EQ(r.canvas.cursor().shape(), Qt::CrossCursor) << "while it selects";
        r.release({60.5, 60.5});
        waitUntilPainted(r.doc);
        EXPECT_EQ(r.canvas.cursor().shape(), Qt::CrossCursor) << "after it selected";

        r.stats.setProximity(true, InputDeviceInfo{});
        penHover(r.canvas, Rig::w({30.5, 30.5}));
        EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::Cross) << "the pen's cursor, drawn by the canvas";
        r.stats.setProximity(false, InputDeviceInfo{});
        EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
    }
}

// The pen's blank cursor over the canvas is the whole program's. A pen that left the canvas by a leave event, before any other
// widget had a tablet event (off the window, or onto another one), kept it: no cursor anywhere until the pen went out of range.
TEST_F(CanvasToolsTest, LeavingRestoresCursor) {
    r.use(FixedTool::Lasso);
    r.stats.setProximity(true, InputDeviceInfo{});
    const QPointF at = Rig::w({50.5, 50.5});
    penHover(r.canvas, at);
    ASSERT_NE(QGuiApplication::overrideCursor(), nullptr);
    QEvent leave(QEvent::Leave);
    QCoreApplication::sendEvent(&r.canvas, &leave);
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::CrossCursor);
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::None);
    EXPECT_FALSE(r.canvas.penCursorHidden());
    // Where the mouse leaves while the pen still hovers (the pen and the mouse apart), the pen's next move hides it again.
    penHover(r.canvas, at);
    ASSERT_NE(QGuiApplication::overrideCursor(), nullptr);
    EXPECT_EQ(QGuiApplication::overrideCursor()->shape(), Qt::BlankCursor);
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::Cross);
    r.stats.setProximity(false, InputDeviceInfo{});
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
}

// The recording of "when selecting something the cursor seems to disappear" (Windows, the pen): over a selection's transform box
// the cursor went whenever the pen crossed out of the box. Outside it the tool asks for the arrow, which has no drawn glyph,
// and with the pen the system's cursor was blanked, so nothing showed. The pen now has the system's arrow there.
TEST_F(CanvasToolsTest, PenOutsideBoxShowsArrow) {
    r.paint(QRect(100, 60, 40, 40), Qt::red);
    r.use(FixedTool::Marquee);
    r.marquee({100, 60}, {139, 99});
    ASSERT_TRUE(r.canvas.beginTransform(TransformMode::Resize));
    r.stats.setProximity(true, InputDeviceInfo{});

    penHover(r.canvas, Rig::w({120.5, 80.5}));
    ASSERT_NE(QGuiApplication::overrideCursor(), nullptr);
    EXPECT_EQ(QGuiApplication::overrideCursor()->shape(), Qt::BlankCursor) << "inside, the canvas draws the move glyph";
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::Move);

    penHover(r.canvas, Rig::w({60.5, 80.5}));
    ASSERT_NE(QGuiApplication::overrideCursor(), nullptr);
    EXPECT_EQ(QGuiApplication::overrideCursor()->shape(), Qt::ArrowCursor) << "outside the box";
    EXPECT_EQ(r.canvas.cursor().shape(), Qt::ArrowCursor);
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::None);
    EXPECT_FALSE(r.canvas.penCursorHidden());

    penHover(r.canvas, Rig::w({120.5, 80.5}));
    EXPECT_EQ(QGuiApplication::overrideCursor()->shape(), Qt::BlankCursor) << "back inside";
    EXPECT_EQ(r.canvas.drawnCursor(), CanvasGlyph::Move);
    EXPECT_TRUE(r.canvas.penCursorHidden());
    r.stats.setProximity(false, InputDeviceInfo{});
    EXPECT_EQ(QGuiApplication::overrideCursor(), nullptr);
}

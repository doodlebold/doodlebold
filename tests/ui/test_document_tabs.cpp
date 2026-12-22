#include "CrashStack.h"
#include "ScreenshotSupport.h"
#include "core/document/Document.h"
#include "core/paint/StrokeMemory.h"
#include "core/input/TabletStats.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/DoodleboldStyle.h"
#include "ui/Theme.h"
#include "ui/ViewSelector.h"

#include <QAccessible>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QMouseEvent>
#include <QSettings>
#include <QTemporaryDir>
#include <QLayout>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QPainter>
#include <QRandomGenerator>
#include <QStyle>
#include <QUndoCommand>

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

class TestTabs : public DocumentTabs {
public:
    using DocumentTabs::DocumentTabs;
    bool answer = false;
    std::optional<UnsavedChoice> choice;
    int asked = 0;

protected:
    UnsavedChoice askUnsaved(const Document*) override {
        ++asked;
        return choice ? *choice : (answer ? UnsavedChoice::Discard : UnsavedChoice::Cancel);
    }
};

Document* newDoc() {
    return new Document(QSize(32, 32), Qt::white);
}

void makeModified(Document* doc) {
    doc->undoStack()->push(new QUndoCommand(QStringLiteral("edit")));
}

QString title(const DocumentTabs& tabs, int i) {
    return tabs.windowAt(i)->windowTitle();
}

}

TEST(DocumentTabs, TitlesAndTabsFollowDocument) {
    TestTabs tabs(nullptr);
    Document* a = newDoc();
    Document* b = newDoc();
    Document* c = newDoc();
    tabs.addDocument(a);
    tabs.addDocument(b);
    tabs.addDocument(c);
    ASSERT_EQ(tabs.count(), 3);
    EXPECT_EQ(tabs.currentDocument(), c);
    const ViewSelector& sel = *tabs.viewSelector();
    ASSERT_EQ(sel.count(), 3);
    EXPECT_EQ(sel.current(), 2);
    EXPECT_EQ(sel.item(1).name, b->displayName());
    EXPECT_EQ(sel.item(1).zoom, QStringLiteral("100%"));
    EXPECT_EQ(sel.item(1).toolTip, b->displayName());
    EXPECT_EQ(title(tabs, 1), b->displayName() + QStringLiteral(" (100%) (32 × 32 px / 72 dpi)"));

    makeModified(b);
    EXPECT_EQ(title(tabs, 1), b->displayName() + QStringLiteral(" (*) (100%) (32 × 32 px / 72 dpi)"));
    EXPECT_EQ(sel.item(1).name, b->displayName());
    EXPECT_EQ(title(tabs, 0), a->displayName() + QStringLiteral(" (100%) (32 × 32 px / 72 dpi)"));
    b->undoStack()->undo();
    EXPECT_EQ(title(tabs, 1), b->displayName() + QStringLiteral(" (100%) (32 × 32 px / 72 dpi)"));

    b->setFilePath(QStringLiteral("/tmp/some/dir/painting.doodle"));
    EXPECT_EQ(sel.item(1).name, QStringLiteral("painting.doodle"));
    EXPECT_EQ(sel.item(1).toolTip, QStringLiteral("/tmp/some/dir/painting.doodle"));

    tabs.canvasAt(1)->setZoom(0.25, QPointF(16, 16));
    EXPECT_EQ(title(tabs, 1), QStringLiteral("painting.doodle (25%) (32 × 32 px / 72 dpi)"));
    EXPECT_EQ(sel.item(1).zoom, QStringLiteral("25%"));
}

// The canvas's size and resolution in another set of brackets, kept up to date when the canvas's size changes.
TEST(DocumentTabs, TitleShowsSizeAndResolution) {
    TestTabs tabs(nullptr);
    auto* doc = new Document(QSize(40, 30), CanvasBackground::fromPaper(Qt::white), 350.0);
    tabs.addDocument(doc);
    EXPECT_EQ(title(tabs, 0), doc->displayName() + QStringLiteral(" (100%) (40 × 30 px / 350 dpi)"));
    ASSERT_TRUE(doc->rotateCanvas(true).ok());
    EXPECT_EQ(title(tabs, 0), doc->displayName() + QStringLiteral(" (*) (100%) (30 × 40 px / 350 dpi)")) << "rotating it is a change";
    ASSERT_TRUE(doc->scaleImage(doc->size(), transform::ScaleFilter::Nearest, 300.0).ok());
    EXPECT_EQ(title(tabs, 0), doc->displayName() + QStringLiteral(" (*) (100%) (30 × 40 px / 300 dpi)")) << "the resolution alone";
    ASSERT_TRUE(doc->undo());
    EXPECT_EQ(title(tabs, 0), doc->displayName() + QStringLiteral(" (*) (100%) (30 × 40 px / 350 dpi)"));
}

TEST(DocumentTabs, WindowsOpenMaximizedThenCascade) {
    TestTabs tabs(nullptr);
    tabs.resize(1200, 800);
    tabs.layout()->activate();  // laid out without being shown: the offscreen platform cannot draw the canvases
    tabs.addDocument(newDoc());
    EXPECT_TRUE(tabs.windowAt(0)->isMaximized());
    tabs.windowAt(0)->showNormal();
    QCoreApplication::processEvents();
    tabs.addDocument(newDoc());
    tabs.addDocument(newDoc());
    EXPECT_FALSE(tabs.windowAt(1)->isMaximized());
    EXPECT_FALSE(tabs.windowAt(2)->isMaximized());
    EXPECT_EQ(tabs.windowAt(2)->pos() - tabs.windowAt(1)->pos(), QPoint(DocumentTabs::kCascadeStep, DocumentTabs::kCascadeStep));
    tabs.windowAt(2)->showMaximized();
    QCoreApplication::processEvents();
    tabs.addDocument(newDoc());
    EXPECT_TRUE(tabs.windowAt(3)->isMaximized());
}

TEST(DocumentTabs, TabsWrapIntoRowsAndScroll) {
    TestTabs tabs(nullptr);
    tabs.resize(ViewSelector::kTabWidth * 6 + ViewSelector::kArrowWidth, 600);
    tabs.layout()->activate();
    for (int i = 0; i < 14; ++i)
        tabs.addDocument(newDoc());
    const ViewSelector& sel = *tabs.viewSelector();
    EXPECT_EQ(sel.tabsPerRow(), 6);
    EXPECT_EQ(sel.rowCount(), 3);
    EXPECT_EQ(sel.sizeHint().height(), 3 * ViewSelector::kRowHeight + 2);
    EXPECT_EQ(sel.itemAt(sel.itemRect(7).center()), 7);
    for (int i = 0; i < 10; ++i)
        tabs.addDocument(newDoc());
    EXPECT_EQ(sel.rowCount(), 4);
    EXPECT_EQ(sel.visibleRows(), ViewSelector::kMaxRows);
    EXPECT_FALSE(sel.itemRect(23).isEmpty());
    EXPECT_TRUE(sel.itemRect(0).isEmpty());
    tabs.setCurrentIndex(0);
    EXPECT_FALSE(sel.itemRect(0).isEmpty());
}

TEST(DocumentTabs, CloseButtonAsksIfModified) {
    TestTabs tabs(nullptr);
    Document* a = newDoc();
    tabs.addDocument(a);
    makeModified(a);
    tabs.windowAt(0)->close();
    QCoreApplication::sendPostedEvents();
    EXPECT_EQ(tabs.asked, 1);
    EXPECT_EQ(tabs.count(), 1);
    tabs.answer = true;
    tabs.windowAt(0)->close();
    QCoreApplication::sendPostedEvents();
    EXPECT_EQ(tabs.count(), 0);
}

// Qt's accessibility cache forgets a window when the window's destroyed() reaches it. If it never does, a later window made at the
// same address is handed the dead one's interface, and Qt 6.8's setWindowTitle crashes reading its title.
TEST(DocumentTabs, ClosedWindowLeavesNoA11y) {
    TestTabs tabs(nullptr);
    tabs.addDocument(newDoc());
    const QAccessible::Id id = QAccessible::uniqueId(QAccessible::queryAccessibleInterface(tabs.windowAt(0)));
    ASSERT_TRUE(tabs.requestCloseTab(0));
    EXPECT_EQ(QAccessible::accessibleInterface(id), nullptr);
}

TEST(DocumentTabs, RemovedTabsLeaveNoA11y) {
    QAccessible::Id id = 0;
    {
        TestTabs tabs(nullptr);
        tabs.addDocument(newDoc());
        id = QAccessible::uniqueId(QAccessible::queryAccessibleInterface(tabs.windowAt(0)));
    }
    EXPECT_EQ(QAccessible::accessibleInterface(id), nullptr);
}

TEST(DocumentTabs, CloseModifiedTabAsks) {
    TestTabs tabs(nullptr);
    Document* a = newDoc();
    Document* b = newDoc();
    tabs.addDocument(a);
    tabs.addDocument(b);
    makeModified(b);

    tabs.answer = false;
    EXPECT_FALSE(tabs.requestCloseTab(1));
    EXPECT_EQ(tabs.asked, 1);
    EXPECT_EQ(tabs.count(), 2);

    tabs.answer = true;
    EXPECT_TRUE(tabs.requestCloseTab(1));
    EXPECT_EQ(tabs.asked, 2);
    ASSERT_EQ(tabs.count(), 1);
    EXPECT_EQ(tabs.currentDocument(), a);

    EXPECT_TRUE(tabs.requestCloseTab(0));
    EXPECT_EQ(tabs.asked, 2);
    EXPECT_EQ(tabs.count(), 0);
}

// A closed canvas's memory is handed back to the system once it is gone: once for a tab closed, once for all of Close All (quitting
// too), even when it stops at a canvas kept; nothing when nothing closed.
TEST(DocumentTabs, CloseGivesMemoryBackOnce) {
    TestTabs tabs(nullptr);
    for (int i = 0; i < 4; ++i)
        tabs.addDocument(newDoc());
    const int before = stroke_memory::givenBackBetweenStrokes();
    EXPECT_TRUE(tabs.requestCloseTab(0));
    EXPECT_EQ(stroke_memory::givenBackBetweenStrokes(), before + 1);

    makeModified(tabs.canvasAt(2)->document());
    tabs.answer = false;  // the third is kept: Close All stops there
    EXPECT_FALSE(tabs.requestCloseAll());
    EXPECT_EQ(tabs.count(), 1);
    EXPECT_EQ(stroke_memory::givenBackBetweenStrokes(), before + 2);

    EXPECT_FALSE(tabs.requestCloseTab(0));
    EXPECT_FALSE(tabs.requestCloseAll());
    EXPECT_EQ(stroke_memory::givenBackBetweenStrokes(), before + 2);

    tabs.answer = true;
    EXPECT_TRUE(tabs.requestCloseAll());
    EXPECT_EQ(tabs.count(), 0);
    EXPECT_EQ(stroke_memory::givenBackBetweenStrokes(), before + 3);
}

TEST(DocumentTabs, FailedSaveKeepsTheTab) {
    TestTabs tabs(nullptr);
    Document* a = newDoc();
    tabs.addDocument(a);
    makeModified(a);
    std::vector<Document*> saved;
    bool succeed = false;
    tabs.setSaveHandler([&](Document* d) {
        saved.push_back(d);
        return succeed;
    });
    tabs.choice = DocumentTabs::UnsavedChoice::Save;

    EXPECT_FALSE(tabs.requestCloseTab(0));
    EXPECT_EQ(tabs.count(), 1);
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_EQ(saved[0], a);

    succeed = true;
    EXPECT_TRUE(tabs.requestCloseTab(0));
    EXPECT_EQ(saved.size(), 2u);
    EXPECT_EQ(tabs.count(), 0);
}

TEST(DocumentTabs, SaveWithoutAHandlerIsRefused) {
    TestTabs tabs(nullptr);
    tabs.addDocument(newDoc());
    makeModified(tabs.currentDocument());
    tabs.choice = DocumentTabs::UnsavedChoice::Save;
    EXPECT_FALSE(tabs.requestCloseTab(0));
    EXPECT_EQ(tabs.count(), 1);
}

TEST(DocumentTabs, CloseAllStopsAtFirstRefusal) {
    TestTabs tabs(nullptr);
    Document* a = newDoc();
    Document* b = newDoc();
    Document* c = newDoc();
    tabs.addDocument(a);
    tabs.addDocument(b);
    tabs.addDocument(c);
    makeModified(b);

    tabs.answer = false;
    EXPECT_FALSE(tabs.requestCloseAll());
    ASSERT_EQ(tabs.count(), 2);
    EXPECT_EQ(tabs.canvasAt(0)->document(), b);
    EXPECT_EQ(tabs.canvasAt(1)->document(), c);

    tabs.answer = true;
    EXPECT_TRUE(tabs.requestCloseAll());
    EXPECT_EQ(tabs.count(), 0);
}

TEST(DocumentTabs, NextAndPreviousWrapAround) {
    TestTabs tabs(nullptr);
    for (int i = 0; i < 3; ++i)
        tabs.addDocument(newDoc());
    tabs.setCurrentIndex(0);
    tabs.selectPreviousTab();
    EXPECT_EQ(tabs.currentIndex(), 2);
    tabs.selectNextTab();
    EXPECT_EQ(tabs.currentIndex(), 0);
    tabs.selectNextTab();
    EXPECT_EQ(tabs.currentIndex(), 1);
}

TEST(DocumentTabs, CurrentChangedEndsWithNull) {
    TestTabs tabs(nullptr);
    std::vector<Document*> seen;
    QObject::connect(&tabs, &DocumentTabs::currentDocumentChanged, &tabs, [&seen](Document* d) { seen.push_back(d); });
    Document* a = newDoc();
    Document* b = newDoc();
    tabs.addDocument(a);
    tabs.addDocument(b);
    ASSERT_EQ(seen.size(), 2u);
    EXPECT_EQ(seen[0], a);
    EXPECT_EQ(seen[1], b);

    tabs.selectNextTab();
    ASSERT_EQ(seen.size(), 3u);
    EXPECT_EQ(seen[2], a);

    tabs.requestCloseTab(0);
    ASSERT_EQ(seen.size(), 4u);
    EXPECT_EQ(seen[3], b);

    tabs.requestCloseTab(0);
    ASSERT_EQ(seen.size(), 5u);
    EXPECT_EQ(seen[4], nullptr);
    EXPECT_EQ(tabs.currentDocument(), nullptr);
}

TEST(DocumentTabs, MiddleClickClosesTab) {
    TestTabs tabs(nullptr);
    tabs.resize(600, 300);
    tabs.layout()->activate();
    tabs.addDocument(newDoc());
    tabs.addDocument(newDoc());
    ViewSelector* sel = tabs.viewSelector();
    const QPoint pos = sel->itemRect(0).center();
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(pos), QPointF(sel->mapToGlobal(pos)), Qt::MiddleButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(sel, &release);
    QCoreApplication::sendPostedEvents();
    EXPECT_EQ(tabs.count(), 1);
}

TEST(DocumentTabs, ClickingATabMakesItsCanvasCurrent) {
    TestTabs tabs(nullptr);
    tabs.resize(800, 400);
    tabs.layout()->activate();
    Document* a = newDoc();
    tabs.addDocument(a);
    tabs.addDocument(newDoc());
    ViewSelector* sel = tabs.viewSelector();
    const QPoint pos = sel->itemRect(0).center();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(pos), QPointF(sel->mapToGlobal(pos)), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(sel, &press);
    EXPECT_EQ(tabs.currentDocument(), a);
    EXPECT_EQ(sel->current(), 0);
}

TEST(DocumentTabs, ClickSwitchesWithoutPainting) {
    TabletStats stats;
    TestTabs tabs(&stats);
    tabs.resize(800, 600);
    tabs.layout()->activate();
    Document* a = newDoc();
    Document* b = newDoc();
    tabs.addDocument(a);
    tabs.addDocument(b);
    ASSERT_EQ(tabs.currentDocument(), b);
    CanvasView* view = tabs.canvasAt(0);
    view->resize(200, 200);
    const QPointF pos(100, 100);
    QMouseEvent press(QEvent::MouseButtonPress, pos, view->mapToGlobal(pos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, view->mapToGlobal(pos), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view, &release);
    EXPECT_EQ(tabs.currentDocument(), a);
    EXPECT_EQ(a->undoStack()->count(), 0) << "the activating click painted";

    QCoreApplication::sendEvent(view, &press);
    QCoreApplication::sendEvent(view, &release);
    EXPECT_EQ(a->undoStack()->count(), 1);
}

TEST(DocumentTabs, DocumentsKeepIndependentUndoAndView) {
    TestTabs tabs(nullptr);
    Document* a = newDoc();
    Document* b = newDoc();
    tabs.addDocument(a);
    tabs.addDocument(b);
    a->view().zoom = 3.0;
    makeModified(a);
    EXPECT_DOUBLE_EQ(b->view().zoom, 1.0);
    EXPECT_FALSE(b->isModified());
    EXPECT_NE(a->undoStack(), b->undoStack());
}

namespace {

// The screen the UI tests open on offscreen when DOODLEBOLD_TEST_SCREEN names none: 1920 x 1080 px, as the OpenGL tests' virtual
// display has, sized for the 100 % UI size.
constexpr int kDefaultScreenWidth = 1920;
constexpr int kDefaultScreenHeight = 1080;
constexpr int kDefaultScreenUiSize = 100;  // %

// The default screen grown with a UI size above 100 %, as the 150 % run's 2880 x 1620 screen is (tests/CMakeLists.txt). Without it a
// panel a test sizes at 600 px of the 100 % design is 1,800 px tall at 300 %, past the 1080 px screen, and the offscreen platform
// leaves what lies past its screen unpainted: 11 of the Layers panel's tests found black or cut-off rows there. Written into `folder`
// and named from it, as the fixtures are. An empty name keeps the 1920 x 1080 fixture.
QString screenGrownFor(int uiSize, const QTemporaryDir& folder) {
    if (uiSize <= kDefaultScreenUiSize || !folder.isValid())
        return {};
    const int width = kDefaultScreenWidth * uiSize / kDefaultScreenUiSize;
    const int height = kDefaultScreenHeight * uiSize / kDefaultScreenUiSize;
    const QString name = QStringLiteral("desktop-%1x%2.json").arg(width).arg(height);
    QFile file(folder.filePath(name));
    if (!file.open(QIODevice::WriteOnly))
        return {};
    file.write(QStringLiteral(R"({"screens": [{"name": "desktop-%1x%2", "x": 0, "y": 0, "width": %1, "height": %2, )"
                              R"("logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1.0}]})")
                   .arg(width)
                   .arg(height)
                   .toUtf8());
    return name;
}

}

int main(int argc, char** argv) {
    printCrashStacks();
    // Qt's messages to stderr, not journald, whose socket libsystemd opens without a lock (tests/unit/StderrLogging.cpp).
    qputenv("QT_FORCE_STDERR_LOGGING", "1");
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    // Offscreen, a screen from tests/fixtures/screens (copied into the build folder): the file DOODLEBOLD_TEST_SCREEN names, or a
    // 1920 x 1080 one grown with the UI size (screenGrownFor). Qt's own offscreen screen is 800 x 800, and every window opens
    // within its screen (WindowFit). A screen QT_QPA_PLATFORM names itself (tools/screen_fit.py's) is kept. The file is named
    // from its own folder, there only while the application is made: Qt splits the platform's arguments at colons, which a
    // Windows drive letter has. The variable is put back after, for the programs a test starts.
    const QByteArray platform = qgetenv("QT_QPA_PLATFORM");
    const bool plainOffscreen = platform == "offscreen";
    const QString folder = QDir::currentPath();
    const QTemporaryDir grownScreenFolder;
    if (plainOffscreen) {
        const QString grown = qEnvironmentVariableIsSet("DOODLEBOLD_TEST_SCREEN")
                                  ? QString()
                                  : screenGrownFor(qEnvironmentVariableIntValue("DOODLEBOLD_TEST_UI_SIZE"), grownScreenFolder);
        const QString screen =
            grown.isEmpty() ? qEnvironmentVariable("DOODLEBOLD_TEST_SCREEN", QStringLiteral("desktop-1920x1080.json")) : grown;
        qputenv("QT_QPA_PLATFORM", "offscreen:configfile=" + screen.toUtf8());
        QDir::setCurrent(grown.isEmpty() ? QStringLiteral(DOODLEBOLD_SCREENS_DIR) : grownScreenFolder.path());
    }
    QApplication app(argc, argv);
    if (plainOffscreen) {
        QDir::setCurrent(folder);
        qputenv("QT_QPA_PLATFORM", platform);
    }
    // The UI size the whole run draws at, as Options › View › UI size sets it in the program: DOODLEBOLD_TEST_UI_SIZE=75 runs
    // every test at 75 %. Set before any widget is made, as the program does.
    if (const int uiSize = qEnvironmentVariableIntValue("DOODLEBOLD_TEST_UI_SIZE"); uiSize > 0)
        Theme::setUiSize(uiSize);
    // Each shard's files go to a folder of its own, named after the program: on Windows Qt doesn't follow the HOME the shard is given, and
    // one shard deleted tools.json while another was about to read it.
    QCoreApplication::setApplicationName(QCoreApplication::applicationName() + qEnvironmentVariable("DOODLEBOLD_UI_SHARD"));
    // Settings go to an ini file in a folder of their own: Qt's native format is the registry on Windows and the preferences
    // on macOS, which setPath() does not move, so the tests would share (and leave behind) the machine's settings.
    // (The code under test opens QSettings with QSettings::defaultFormat().)
    QTemporaryDir settingsDir;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

namespace {

// A shown area with one canvas window in its normal state, so moves and resizes reach the window as they do on screen.
struct LooseWindow {
    TestTabs tabs{nullptr};
    QMdiSubWindow* window = nullptr;

    LooseWindow() {
        tabs.resize(test::px(900), test::px(700));
        tabs.show();
        tabs.addDocument(newDoc());
        window = tabs.windowAt(0);
        window->showNormal();
        window->setGeometry(test::px(100), test::px(100), test::px(400), test::px(300));
        QCoreApplication::processEvents();
    }
    QSize room() const { return tabs.area()->viewport()->size(); }
    // The title bar as it shows, in the area's coordinates.
    QRect titleBar() const {
        const int margin = DoodleboldStyle::frameMargin();
        return QRect(window->pos() + QPoint(margin, margin),
                     QSize(window->width() - 2 * margin, DoodleboldStyle::kTitleBarHeight - margin));
    }
    // Up to half of a window may go behind the panels, "as long as we can see the canvas window controls":
    // the title bar's right end, with the buttons, is in, as is its height and at least half of its width.
    bool controlsShow() const {
        const QRect bar = titleBar();
        return bar.top() >= 0 && bar.bottom() < room().height() && bar.right() < room().width() && bar.left() >= -bar.width() / 2;
    }
};

}

// Feedback: "I can resize a canvas window very small, and move it behind the color / navigation panel, where i can no
// longer move or close the window."
TEST(DocumentTabs, CanvasWindowKeepsTitle) {
    LooseWindow w;
    w.window->resize(10, 10);
    QCoreApplication::processEvents();
    EXPECT_EQ(w.window->size(), DocumentTabs::minimumWindowSize());
    EXPECT_GE(w.window->widget()->height(), DocumentTabs::kMinimumCanvasHeight - 2) << "a little of the canvas shows";
    EXPECT_GE(w.window->width(), 2 * DoodleboldStyle::frameMargin() + DocumentTabs::kMinimumTitleWidth + 3 * DoodleboldStyle::kButtonSize);
}

TEST(DocumentTabs, WindowKeepsButtonsInView) {
    LooseWindow w;
    w.window->move(-600, -600);
    QCoreApplication::processEvents();
    EXPECT_TRUE(w.controlsShow());
    EXPECT_EQ(w.titleBar().left(), -w.titleBar().width() / 2) << "half of it behind the panels on the left";
    EXPECT_EQ(w.titleBar().top(), 0);
    for (const QPoint to : {QPoint(5000, 40), QPoint(40, 5000), QPoint(5000, 5000)}) {
        w.window->move(to);
        QCoreApplication::processEvents();
        EXPECT_TRUE(w.controlsShow()) << to.x() << ", " << to.y();
    }
    EXPECT_EQ(w.titleBar().right(), w.room().width() - 1) << "the buttons stop at the right edge";
    w.window->move(w.room().width() - w.window->width(), w.room().height() - test::px(60));
    QCoreApplication::processEvents();
    EXPECT_GT(w.window->geometry().bottom(), w.room().height()) << "only the title bar has to stay in: the rest may hang below";

    const auto dragBy = [&](QPoint by) {
        // Near the title's start: the timeline buttons and the pill sit further right in the title bar. Its middle as the
        // window's own style makes it: these tests run without Doodlebold's theme, so the desktop's style draws the title bar.
        const int titleMiddle = w.window->style()->pixelMetric(QStyle::PM_TitleBarHeight, nullptr, w.window) / 2;
        const QPoint grab(w.titleBar().left() + test::px(24) - w.window->x(), titleMiddle);
        // The window chooses what a press does from where the pointer hovers, as on screen.
        QMouseEvent hover(QEvent::MouseMove, grab, w.window->mapToGlobal(grab), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w.window, &hover);
        QMouseEvent press(QEvent::MouseButtonPress, grab, w.window->mapToGlobal(grab), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w.window, &press);
        const QPoint to = grab + by;
        QMouseEvent move(QEvent::MouseMove, to, w.window->mapToGlobal(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w.window, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, to, w.window->mapToGlobal(to), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(w.window, &release);
        QCoreApplication::processEvents();
    };
    w.window->move(200, 200);
    QCoreApplication::processEvents();
    dragBy({40, 30});
    ASSERT_EQ(w.window->pos(), QPoint(240, 230)) << "the drag reaches the window";
    dragBy({3000, 3000});
    EXPECT_TRUE(w.controlsShow()) << "dragged by its title bar";
    dragBy({-5000, -3000});
    EXPECT_TRUE(w.controlsShow()) << "dragged by its title bar";
    EXPECT_LT(w.titleBar().left(), 0) << "partly behind the panels (how far a drag goes, Qt bounds by the pointer)";
}

TEST(DocumentTabs, WindowMovesInOnShrink) {
    LooseWindow w;
    w.window->move(w.room().width() - w.window->width(), w.room().height() - 80);
    QCoreApplication::processEvents();
    const QSize size = w.window->size();
    w.tabs.resize(500, 300);  // a panel opened or widened, or the main window got smaller
    QCoreApplication::processEvents();
    EXPECT_TRUE(w.controlsShow());
    EXPECT_EQ(w.window->size(), size) << "moved, not resized";

    w.tabs.resize(300, 300);
    QCoreApplication::processEvents();
    EXPECT_EQ(w.titleBar().right(), w.room().width() - 1) << "wider than the area: its buttons' end stays in";
    EXPECT_EQ(w.window->size(), size);
}

TEST(DocumentTabs, WideWindowKeepsItsWidth) {
    LooseWindow w;
    w.window->resize(3000, 300);
    QCoreApplication::processEvents();
    EXPECT_EQ(w.window->width(), 3000);
    EXPECT_EQ(w.titleBar().right(), w.room().width() - 1);
}

namespace {

// Noise with lines through it, so a different way of scaling it down shows.
QImage iconPattern(const QSize& size) {
    QImage img(size, QImage::Format_RGBA8888_Premultiplied);
    QRandomGenerator random(5);
    for (int y = 0; y < size.height(); ++y)
        for (int x = 0; x < size.width(); ++x)
            img.setPixel(x, y, qPremultiply(QRgb(random.generate() | 0xff000000u)));
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < 12; ++i) {
        p.setPen(QPen(QColor::fromHsv(i * 30, 255, 200), 1 + size.width() / 40));
        p.drawLine(QPointF(i * size.width() / 12.0, 0), QPointF(size.width() - i * size.width() / 20.0, size.height()));
    }
    return img;
}

// The most any channel of `a` is from `b`'s, in levels of 255.
int levelsApart(const QImage& a, const QImage& b) {
    int most = 0;
    const QImage x = a.convertToFormat(QImage::Format_RGBA8888_Premultiplied), y = b.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    for (int row = 0; row < x.height(); ++row)
        for (int i = 0; i < x.width() * 4; ++i)
            most = std::max(most, std::abs(int(x.constScanLine(row)[i]) - int(y.constScanLine(row)[i])));
    return most;
}

// The icon from the projection's reduced picture may differ from the whole picture scaled down by a level or two (the owner's
// decision): the reduced picture rounds each 2^level block on its way.
constexpr int kIconLevelsApart = 2;

QImage wholeScaled(Document& doc) {
    return doc.projection().scaled(ViewSelector::kIconSize, ViewSelector::kIconSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

}

TEST(DocumentTabs, TabIconIsTheWholePicture) {
    const QImage field(QStringLiteral(DOODLEBOLD_FIXTURE_DIR "/brush-pixels/strokes/field-3k.png"));
    for (const bool noise : {false, true})
        for (const QSize size : {QSize(3000, 3000), QSize(3000, 2000), QSize(1000, 1000), QSize(2001, 999), QSize(100, 40), QSize(15, 9)}) {
            Document doc(size, Qt::white);
            doc.paintTarget(doc.currentLayerId())
                .value()
                ->writeImage(noise ? iconPattern(size) : field.copy(QRect(QPoint(0, 0), size)), {0, 0});
            doc.notifyPixelsChanged(doc.currentLayerId(), doc.rect());
            const QImage want = wholeScaled(doc);
            const QImage icon = DocumentTabs::iconOf(&doc);
            ASSERT_EQ(icon.size(), want.size()) << size.width() << " x " << size.height();
            EXPECT_LE(levelsApart(icon, want), kIconLevelsApart) << size.width() << " x " << size.height() << (noise ? " noise" : " field");
        }
}

TEST(DocumentTabs, TabIconFollowsChanges) {
    auto* doc = new Document(QSize(3000, 2000), Qt::white);
    doc->paintTarget(doc->currentLayerId()).value()->writeImage(iconPattern(doc->size()), {0, 0});
    doc->notifyPixelsChanged(doc->currentLayerId(), doc->rect());
    TestTabs tabs(nullptr);
    tabs.addDocument(doc);
    EXPECT_EQ(tabs.viewSelector()->item(0).icon, DocumentTabs::iconOf(doc));
    const QImage before = DocumentTabs::iconOf(doc);
    QImage red(1500, 1000, QImage::Format_RGBA8888_Premultiplied);
    red.fill(Qt::red);
    doc->paintTarget(doc->currentLayerId()).value()->writeImage(red, {700, 500});
    doc->notifyPixelsChanged(doc->currentLayerId(), QRect(QPoint(700, 500), red.size()));
    const QImage after = DocumentTabs::iconOf(doc);
    EXPECT_NE(after, before);
    EXPECT_LE(levelsApart(after, wholeScaled(*doc)), kIconLevelsApart);
}

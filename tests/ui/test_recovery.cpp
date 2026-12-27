#include "ScreenshotSupport.h"

#include "core/brush/BrushSettings.h"
#include "core/document/Document.h"
#include "core/input/InputSample.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/RecoveryStore.h"
#include "core/options/AppOptions.h"
#include "core/paint/StrokeController.h"
#include "core/tools/ToolBoxStore.h"
#include "ui/CanvasPicture.h"
#include "ui/CrashReportDialog.h"
#include "ui/CanvasView.h"
#include "ui/DocumentTabs.h"
#include "ui/MainWindow.h"
#include "ui/OptionsDialog.h"
#include "ui/RecoveryController.h"
#include "ui/RecoveryDialog.h"
#include "ui/Toast.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>

using namespace doodlebold;

namespace {

template <typename T> T* find(QObject* parent, const char* name) {
    T* w = parent->findChild<T*>(QString::fromLatin1(name));
    EXPECT_NE(w, nullptr) << name;
    return w;
}

// A canvas a crash left in `root`: a run that ended without end(), with one copy of it.
void leaveACrashedCanvas(const QString& root, const RecoveryManifest& manifest, const QImage& picture = QImage()) {
    RecoveryStore crashed(root);
    const Document canvas(QSize(64, 48), QColor(Qt::white));
    ASSERT_TRUE(crashed.writeCopy(QStringLiteral("canvas-1"), canvas.content(), manifest, AppOptions::kDefaultRecoveryCopiesKept, picture));
}

// The picture a copy of a canvas painted with `layer` keeps, made as the recovery copies make theirs.
QImage pictureOfACanvas(const QImage& layer) {
    Document doc(layer.size(), QColor(Qt::white));
    doc.paintTarget(doc.currentLayerId()).value()->writeImage(layer, {0, 0});
    doc.notifyPixelsChanged(doc.currentLayerId(), doc.rect());
    return canvasPicture(&doc, RecoveryDialog::kPictureSide * RecoveryDialog::kPicturePixelsPerPoint);
}

QImage filled(const QSize& size, const QColor& colour) {
    QImage image(size, QImage::Format_RGBA8888_Premultiplied);
    image.fill(colour);
    return image;
}

RecoveryManifest portrait() {
    return {QStringLiteral("Portrait.doodle"), QStringLiteral("C:/Art/Portrait.doodle"), QDateTime::currentDateTimeUtc()};
}

QList<QWidget*> rowsOf(const RecoveryDialog* dialog) {
    QList<QWidget*> shown;
    for (QWidget* row : dialog->findChildren<QWidget*>(QStringLiteral("recoveryRow")))
        if (!row->isHidden())
            shown << row;
    return shown;
}

class RecoveryTest : public testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        test::applyTheme();
        QFile::remove(ToolBoxStore::defaultPath());
        AppOptions::Values v = AppOptions().values();
        v.recoveryFolder = root.path();
        AppOptions().setValues(v);
    }
    void TearDown() override {
        window.reset();
        QFile::remove(ToolBoxStore::defaultPath());
    }

    void openWindow() {
        window = std::make_unique<MainWindow>();
        window->show();
        QCoreApplication::processEvents();
    }
    Document* newCanvas() {
        window->newDocument();
        return window->tabs()->currentDocument();
    }
    RecoveryController* recovery() const { return window->recovery(); }
    QString canvasFolder() const { return recovery()->runFolder() + QStringLiteral("/canvas-1"); }
    std::vector<RecoveryCopy> copies() const { return RecoveryStore::copiesIn(canvasFolder()); }
    RecoveryDialog* offer() {
        window->offerRecovery();
        return window->findChild<RecoveryDialog*>();
    }

    QTemporaryDir settingsDir;
    QTemporaryDir root;
    std::unique_ptr<MainWindow> window;
};

}

TEST_F(RecoveryTest, TheRecoveryPageHoldsItsDefaults) {
    OptionsDialog dlg(AppOptions::Values{});
    auto* pages = find<QListWidget>(&dlg, "optionsPages");
    ASSERT_TRUE(pages);
    const QList<QListWidgetItem*> recovery = pages->findItems(QStringLiteral("Recovery"), Qt::MatchExactly);
    ASSERT_EQ(recovery.size(), 1);
    pages->setCurrentItem(recovery[0]);
    QWidget* page = dlg.findChild<QStackedWidget*>()->currentWidget();

    auto* save = find<QCheckBox>(page, "saveRecoveryCopiesCheck");
    auto* minutes = find<QSpinBox>(page, "recoveryMinutesSpin");
    auto* kept = find<QSpinBox>(page, "recoveryCopiesKeptSpin");
    auto* folder = find<QLineEdit>(page, "recoveryFolderEdit");
    auto* browse = find<QPushButton>(page, "recoveryFolderBrowse");
    ASSERT_TRUE(save && minutes && kept && folder && browse);
    EXPECT_TRUE(save->isChecked());
    EXPECT_EQ(minutes->value(), 5);
    EXPECT_EQ(minutes->minimum(), 1);
    EXPECT_EQ(minutes->maximum(), 60);
    EXPECT_EQ(kept->value(), 3);
    EXPECT_EQ(kept->minimum(), 1);
    EXPECT_EQ(kept->maximum(), 20);
    EXPECT_EQ(QDir::fromNativeSeparators(folder->text()), AppOptions::defaultRecoveryFolder());
    EXPECT_TRUE(AppOptions::defaultRecoveryFolder().endsWith(QStringLiteral("/recovery")));
    EXPECT_EQ(browse->text(), QStringLiteral("Browse…"));

    save->setChecked(false);
    for (QWidget* control : std::initializer_list<QWidget*>{minutes, kept, folder, browse})
        EXPECT_FALSE(control->isEnabled()) << control->objectName().toStdString();
    save->setChecked(true);
    EXPECT_TRUE(folder->isEnabled());
    dlg.resize(960, 640);
    EXPECT_TRUE(test::saveScreenshot(dlg.grab(), QStringLiteral("options_recovery")));
}

TEST_F(RecoveryTest, OptionsFollowControls) {
    OptionsDialog dlg(AppOptions::Values{});
    find<QCheckBox>(&dlg, "saveRecoveryCopiesCheck")->setChecked(false);
    find<QSpinBox>(&dlg, "recoveryMinutesSpin")->setValue(12);
    find<QSpinBox>(&dlg, "recoveryCopiesKeptSpin")->setValue(7);
    find<QLineEdit>(&dlg, "recoveryFolderEdit")->setText(QDir::toNativeSeparators(root.filePath(QStringLiteral("mine"))));
    const AppOptions::Values v = dlg.values();
    EXPECT_FALSE(v.saveRecoveryCopies);
    EXPECT_EQ(v.recoveryMinutes, 12);
    EXPECT_EQ(v.recoveryCopiesKept, 7);
    EXPECT_EQ(v.recoveryFolder, root.filePath(QStringLiteral("mine")));

    AppOptions().setValues(v);
    const AppOptions reread;
    EXPECT_FALSE(reread.values().saveRecoveryCopies);
    EXPECT_EQ(reread.values().recoveryMinutes, 12);
    EXPECT_EQ(reread.values().recoveryCopiesKept, 7);
    EXPECT_EQ(reread.values().recoveryFolder, root.filePath(QStringLiteral("mine")));

    find<QLineEdit>(&dlg, "recoveryFolderEdit")->clear();
    AppOptions::Values cleared = dlg.values();
    cleared.recoveryMinutes = 500;
    cleared.recoveryCopiesKept = 0;
    AppOptions().setValues(cleared);
    EXPECT_EQ(AppOptions().values().recoveryFolder, AppOptions::defaultRecoveryFolder()) << "left empty: the default";
    EXPECT_EQ(AppOptions().values().recoveryMinutes, AppOptions::kMostRecoveryMinutes);
    EXPECT_EQ(AppOptions().values().recoveryCopiesKept, AppOptions::kLeastRecoveryCopiesKept);
    EXPECT_FALSE(AppOptions::settings().contains(QStringLiteral("options/recoveryFolder"))) << "the default isn't written down";
}

TEST_F(RecoveryTest, OneCopyPerChange) {
    openWindow();
    Document* doc = newCanvas();
    ASSERT_TRUE(doc);
    recovery()->saveCopies();
    recovery()->waitForWrites();
    EXPECT_TRUE(copies().empty()) << "nothing unsaved";

    ASSERT_TRUE(doc->addLayer());
    recovery()->saveCopies();
    recovery()->waitForWrites();
    ASSERT_EQ(copies().size(), 1u);
    EXPECT_EQ(copies()[0].manifest.name, doc->displayName());
    EXPECT_TRUE(copies()[0].manifest.originalPath.isEmpty());
    EXPECT_TRUE(recovery()->runFolder().startsWith(root.path() + QStringLiteral("/run-")));

    recovery()->saveCopies();
    recovery()->waitForWrites();
    EXPECT_EQ(copies().size(), 1u) << "nothing changed since";
}

// Image Size without resampling changes the resolution alone, which is a change to copy too.
TEST_F(RecoveryTest, ACopyKeepsTheResolution) {
    openWindow();
    Document* doc = newCanvas();
    ASSERT_TRUE(doc->scaleImage(doc->size(), transform::ScaleFilter::Nearest, 345.0));
    recovery()->saveCopies();
    recovery()->waitForWrites();
    ASSERT_EQ(copies().size(), 1u);
    const FileResult<LoadedDocument> copy = DoodleFormat::loadRecoveryCopy(copies().front().file);
    ASSERT_TRUE(copy.ok());
    EXPECT_EQ(copy.value().content.resolution, 345.0);
}

// Each copy keeps a small picture of the canvas in its shape, taken as the tab's icon is.
TEST_F(RecoveryTest, ACopyKeepsAPictureOfTheCanvas) {
    openWindow();
    Document* doc = newCanvas();
    ASSERT_TRUE(doc);
    doc->paintTarget(doc->currentLayerId()).value()->writeImage(filled(doc->size(), Qt::red), {0, 0});
    doc->notifyPixelsChanged(doc->currentLayerId(), doc->rect());
    ASSERT_TRUE(doc->addLayer());
    recovery()->saveCopies();
    recovery()->waitForWrites();
    ASSERT_EQ(copies().size(), 1u);
    const QImage picture(RecoveryStore::pictureOf(copies()[0].file));
    const int side = RecoveryDialog::kPictureSide * RecoveryDialog::kPicturePixelsPerPoint;
    ASSERT_EQ(picture.size(), doc->size().scaled(side, side, Qt::KeepAspectRatio));
    EXPECT_EQ(picture.pixelColor(picture.rect().center()), QColor(Qt::red));
}

TEST_F(RecoveryTest, CopiedWhenStrokeEnds) {
    openWindow();
    Document* doc = newCanvas();
    ASSERT_TRUE(doc->addLayer());
    doc->setPainting(true);
    recovery()->saveCopies();
    recovery()->waitForWrites();
    EXPECT_TRUE(copies().empty());
    doc->setPainting(false);
    recovery()->waitForWrites();
    EXPECT_EQ(copies().size(), 1u);
}

// A copy begun just before a stroke is written while it paints, on fewer threads (parallelForGivingWay): it must still be whole, and
// hold the canvas as it was when it began.
TEST_F(RecoveryTest, CopyDuringStrokeIsWhole) {
    openWindow();
    Document* doc = newCanvas();
    ASSERT_TRUE(doc->addLayer());
    const LayerId layer = doc->currentLayerId();
    TiledImage* pixels = doc->paintTarget(layer).value();
    pixels->fill(QColor(40, 120, 200));  // a tile for every 64 px square: work enough for every thread
    pixels->fill(QRect(300, 200, 700, 500), QColor(220, 60, 30));  // and tiles unlike the others, so a misplaced one would show
    const QImage before = doc->layer(layer)->pixels.toImage();
    recovery()->saveCopies();

    StrokeController stroke(doc);
    stroke.paintInBackground({}, {});
    InputSample sample;
    sample.pos = QPointF(100.5, 100.5);
    ASSERT_TRUE(stroke.begin(sample, Qt::black, defaultSettings(ToolType::Pencil)));
    for (int i = 1; i <= 40; ++i) {
        sample.pos += QPointF(20.0, 10.0);
        sample.timestampMs = static_cast<std::uint64_t>(i) * 8u;
        stroke.add(sample);
    }
    recovery()->waitForWrites();  // with the stroke still painting
    stroke.finish();
    ASSERT_NE(doc->layer(layer)->pixels.toImage(), before) << "the stroke painted";

    ASSERT_EQ(copies().size(), 1u);
    const FileResult<LoadedDocument> loaded = io::loadFile(copies()[0].file);
    ASSERT_TRUE(loaded);
    const Document copy(loaded.value().content);
    ASSERT_TRUE(copy.layer(layer));
    EXPECT_EQ(copy.layer(layer)->pixels.toImage(), before);
}

TEST_F(RecoveryTest, SaveAndCloseDeleteCopies) {
    openWindow();
    Document* doc = newCanvas();
    ASSERT_TRUE(doc->addLayer());
    recovery()->saveCopies();
    recovery()->waitForWrites();
    ASSERT_EQ(copies().size(), 1u);
    doc->undoStack()->setClean();  // as a save leaves it
    recovery()->waitForWrites();
    EXPECT_FALSE(QDir(canvasFolder()).exists());

    ASSERT_TRUE(doc->addLayer());
    recovery()->saveCopies();
    recovery()->waitForWrites();
    ASSERT_EQ(copies().size(), 1u);
    doc->undoStack()->setClean();
    ASSERT_TRUE(window->tabs()->requestCloseTab(0));
    recovery()->waitForWrites();
    EXPECT_FALSE(QDir(canvasFolder()).exists());

    ASSERT_TRUE(newCanvas()->addLayer());
    recovery()->saveCopies();
    recovery()->waitForWrites();
    const QString run = recovery()->runFolder();
    EXPECT_FALSE(QDir(run).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
    window.reset();
    EXPECT_FALSE(QDir(run).exists());
    EXPECT_TRUE(RecoveryStore::leftovers(root.path()).empty());
}

// Options' folder is typed freely, so it can be one that can't be made (a typo, a drive that's gone). The run then went on
// nowhere: its copies were deleted, and no copy was made for the rest of the session, without a word.
TEST_F(RecoveryTest, BadFolderKeepsCopies) {
    openWindow();
    Document* doc = newCanvas();
    ASSERT_TRUE(doc->addLayer());
    recovery()->saveCopies();
    recovery()->waitForWrites();
    ASSERT_EQ(copies().size(), 1u);
    const QString run = recovery()->runFolder();

    QFile file(root.filePath(QStringLiteral("a-file")));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.close();
    AppOptions::Values v = window->options()->values();
    v.recoveryFolder = root.filePath(QStringLiteral("a-file/recovery"));
    window->options()->setValues(v);
    recovery()->waitForWrites();
    EXPECT_EQ(recovery()->runFolder(), run);
    EXPECT_EQ(copies().size(), 1u);

    ASSERT_TRUE(doc->addLayer());
    recovery()->saveCopies();
    recovery()->waitForWrites();
    EXPECT_EQ(copies().size(), std::min<std::size_t>(2u, std::size_t(v.recoveryCopiesKept))) << "copies are still made";
}

// Windows shutting down closed the program with its canvases unsaved, before it had asked and with no copy of them.
TEST_F(RecoveryTest, SessionEndAsksAboutUnsaved) {
    openWindow();
    ASSERT_TRUE(newCanvas()->addLayer());
    ASSERT_TRUE(copies().empty());
    std::size_t copiesWhenAsked = 0;
    const auto answer = [&](QMessageBox::StandardButton button) {
        QTimer::singleShot(0, window.get(), [this, button, &copiesWhenAsked] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            ASSERT_TRUE(box);
            copiesWhenAsked = copies().size();
            box->button(button)->click();
        });
        return window->readyForSessionEnd(true);
    };
    EXPECT_FALSE(answer(QMessageBox::Cancel)) << "the session goes on";
    EXPECT_EQ(copiesWhenAsked, 1u) << "a copy is there before the question, which may go unanswered";
    EXPECT_EQ(window->tabs()->count(), 1);
    EXPECT_TRUE(answer(QMessageBox::Discard));
    EXPECT_EQ(window->tabs()->count(), 0);
}

TEST_F(RecoveryTest, SessionEndLeavesOpenDialogs) {
    openWindow();
    Document* doc = newCanvas();
    QDialog dialog(window.get());
    dialog.setModal(true);
    dialog.show();
    ASSERT_EQ(QApplication::activeModalWidget(), &dialog);
    EXPECT_TRUE(window->readyForSessionEnd(true)) << "nothing to lose";
    ASSERT_TRUE(doc->addLayer());
    EXPECT_FALSE(window->readyForSessionEnd(true));
    EXPECT_EQ(window->tabs()->count(), 1) << "no canvas closes under a dialog";
    EXPECT_EQ(copies().size(), 1u);
}

TEST_F(RecoveryTest, TurningCopiesOffEndsTheRun) {
    openWindow();
    const QString run = recovery()->runFolder();
    ASSERT_TRUE(QDir(run).exists());
    AppOptions::Values v = window->options()->values();
    v.saveRecoveryCopies = false;
    window->options()->setValues(v);
    recovery()->waitForWrites();
    EXPECT_FALSE(QDir(run).exists());
    EXPECT_TRUE(recovery()->runFolder().isEmpty());
}

TEST_F(RecoveryTest, NothingToRecoverShowsNoDialog) {
    openWindow();
    EXPECT_EQ(offer(), nullptr);
}

TEST_F(RecoveryTest, RestoreOpensUnsaved) {
    leaveACrashedCanvas(root.path(), portrait());
    openWindow();
    RecoveryDialog* dialog = offer();
    ASSERT_TRUE(dialog);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(dialog->windowModality(), Qt::WindowModal);
    const QList<QWidget*> rows = rowsOf(dialog);
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(find<QLabel>(rows[0], "recoveryName")->text(), QStringLiteral("Portrait.doodle"));
    const QString details = find<QLabel>(rows[0], "recoveryDetails")->text();
    EXPECT_TRUE(details.contains(QDir::toNativeSeparators(QStringLiteral("C:/Art/Portrait.doodle")))) << details.toStdString();
    dialog->resize(560, 260);
    EXPECT_TRUE(test::saveScreenshot(dialog->grab(), QStringLiteral("recovery_dialog")));

    const int before = window->tabs()->count();
    find<QPushButton>(rows[0], "recoveryRestore")->click();
    ASSERT_EQ(window->tabs()->count(), before + 1);
    Document* restored = window->tabs()->currentDocument();
    EXPECT_TRUE(restored->isModified());
    EXPECT_TRUE(restored->filePath().isEmpty()) << "Save asks where: the original is never overwritten unasked";
    EXPECT_EQ(restored->displayName(), QStringLiteral("Portrait (recovered)"));
    EXPECT_EQ(restored->size(), QSize(64, 48));
    EXPECT_FALSE(dialog->isVisible()) << "closed with its last canvas";

    EXPECT_TRUE(RecoveryStore::leftovers(root.path()).empty()) << "its copy is the running run's now";
    ASSERT_EQ(copies().size(), 1u);
    EXPECT_EQ(copies()[0].manifest.originalPath, QStringLiteral("C:/Art/Portrait.doodle"));
}

// A copy an earlier version made with a hidden track's layer on the canvas (test_older_files.cpp): the layer is put in its track,
// which the window says.
TEST_F(RecoveryTest, RestoreTellsOfHiddenLayer) {
    leaveACrashedCanvas(root.path(), portrait());
    const QString copy = RecoveryStore::leftovers(root.path()).at(0).copies.at(0).file;
    ASSERT_TRUE(QFile::remove(copy));
    ASSERT_TRUE(QFile::copy(QStringLiteral(DOODLEBOLD_FIXTURE_DIR "/older-doodle/0.1.52/hidden-layer.doodle"), copy));
    openWindow();
    RecoveryDialog* dialog = offer();
    ASSERT_TRUE(dialog);
    const int before = window->tabs()->count();
    find<QPushButton>(rowsOf(dialog).at(0), "recoveryRestore")->click();
    ASSERT_EQ(window->tabs()->count(), before + 1);
    const QList<Toast*>& toasts = window->findChild<ToastStack*>()->toasts();
    EXPECT_EQ(std::ranges::count_if(toasts, [](const Toast* t) { return t->text().contains(QStringLiteral("“Track 2” was hidden")); }), 1);
}

// Each row shows its newest copy's picture at its left, as it is; a copy from before pictures were kept leaves the frame empty.
TEST_F(RecoveryTest, RowsShowTheirPictures) {
    QImage painted(640, 400, QImage::Format_RGBA8888_Premultiplied);
    {
        QPainter p(&painted);
        QLinearGradient sky(0, 0, 0, painted.height());
        sky.setColorAt(0, QColor(70, 130, 200));
        sky.setColorAt(1, QColor(250, 210, 150));
        p.fillRect(painted.rect(), sky);
        p.setBrush(QColor(40, 90, 60));
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPoint(320, 520), 420, 220);
    }
    leaveACrashedCanvas(root.path(), portrait(), pictureOfACanvas(painted));
    leaveACrashedCanvas(root.path(), {QStringLiteral("NewCanvas2"), QString(), QDateTime::currentDateTimeUtc().addSecs(-60)});
    openWindow();
    RecoveryDialog* dialog = offer();
    ASSERT_TRUE(dialog);
    const QList<QWidget*> rows = rowsOf(dialog);
    ASSERT_EQ(rows.size(), 2);
    auto* withPicture = find<QLabel>(rows[0], "recoveryPicture");
    auto* without = find<QLabel>(rows[1], "recoveryPicture");
    ASSERT_TRUE(withPicture && without);
    EXPECT_EQ(find<QLabel>(rows[0], "recoveryName")->text(), QStringLiteral("Portrait.doodle"));
    EXPECT_EQ(withPicture->size(), QSize(RecoveryDialog::kPictureSide, RecoveryDialog::kPictureSide));
    EXPECT_FALSE(withPicture->pixmap().isNull());
    EXPECT_TRUE(without->pixmap().isNull()) << "an empty frame";
    EXPECT_EQ(without->size(), withPicture->size());
    QCoreApplication::processEvents();
    auto* list = find<QScrollArea>(dialog, "recoveryList");
    ASSERT_TRUE(list);
    EXPECT_FALSE(list->verticalScrollBar()->isVisible()) << "it opens with room for both rows, the pictures beside their text";
    EXPECT_TRUE(test::saveScreenshot(dialog->grab(), QStringLiteral("recovery_dialog_pictures")));
}

TEST_F(RecoveryTest, DiscardDeletesCopies) {
    leaveACrashedCanvas(root.path(), portrait());
    openWindow();
    RecoveryDialog* dialog = offer();
    ASSERT_TRUE(dialog);
    const int before = window->tabs()->count();
    find<QPushButton>(rowsOf(dialog)[0], "recoveryDiscard")->click();
    EXPECT_EQ(window->tabs()->count(), before);
    EXPECT_TRUE(RecoveryStore::leftovers(root.path()).empty());
    EXPECT_EQ(QDir(root.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot), QStringList{QFileInfo(recovery()->runFolder()).fileName()})
        << "only the running run is left";
}

TEST_F(RecoveryTest, UnreadableCopyStays) {
    leaveACrashedCanvas(root.path(), portrait());
    const std::vector<LeftoverCanvas> left = RecoveryStore::leftovers(root.path());
    ASSERT_EQ(left.size(), 1u);
    QFile damaged(left[0].copies[0].file);
    ASSERT_TRUE(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
    damaged.write("not a canvas");
    damaged.close();
    openWindow();
    RecoveryDialog* dialog = offer();
    ASSERT_TRUE(dialog);
    QWidget* row = rowsOf(dialog).value(0);
    ASSERT_TRUE(row);
    find<QPushButton>(row, "recoveryRestore")->click();
    EXPECT_EQ(window->tabs()->count(), 0);
    EXPECT_FALSE(find<QPushButton>(row, "recoveryRestore")->isEnabled());
    EXPECT_EQ(rowsOf(dialog).size(), 1) << "still there to be discarded";
    EXPECT_TRUE(dialog->isVisible());
    find<QPushButton>(row, "recoveryDiscard")->click();
    EXPECT_TRUE(RecoveryStore::leftovers(root.path()).empty());
}

TEST_F(RecoveryTest, AllButtonsSettleAll) {
    leaveACrashedCanvas(root.path(), portrait());
    leaveACrashedCanvas(root.path(), {QStringLiteral("NewCanvas2"), QString(), QDateTime::currentDateTimeUtc()});
    openWindow();
    RecoveryDialog* dialog = offer();
    ASSERT_TRUE(dialog);
    ASSERT_EQ(rowsOf(dialog).size(), 2);
    EXPECT_TRUE(find<QPushButton>(dialog, "recoveryRestoreAll")->isDefault());
    const int before = window->tabs()->count();
    find<QPushButton>(dialog, "recoveryRestoreAll")->click();
    EXPECT_EQ(window->tabs()->count(), before + 2);
    EXPECT_TRUE(RecoveryStore::leftovers(root.path()).empty());
    QStringList names;
    for (int i = 0; i < window->tabs()->count(); ++i)
        names << window->tabs()->canvasAt(i)->document()->displayName();
    EXPECT_TRUE(names.contains(QStringLiteral("NewCanvas2 (recovered)")));

    window.reset();
    leaveACrashedCanvas(root.path(), portrait());
    leaveACrashedCanvas(root.path(), portrait());
    openWindow();
    dialog = offer();
    ASSERT_TRUE(dialog);
    find<QPushButton>(dialog, "recoveryDiscardAll")->click();
    EXPECT_EQ(window->tabs()->count(), 0);
    EXPECT_TRUE(RecoveryStore::leftovers(root.path()).empty());
}

TEST_F(RecoveryTest, CrashReportComesFirst) {
    leaveACrashedCanvas(root.path(), portrait());
    openWindow();
    window->showStartDialogs(QStringLiteral("Doodlebold crash report\n"));
    auto* crash = window->findChild<CrashReportDialog*>();
    ASSERT_TRUE(crash);
    EXPECT_EQ(window->findChild<RecoveryDialog*>(), nullptr) << "not both at once";
    crash->reject();
    auto* dialog = window->findChild<RecoveryDialog*>();
    ASSERT_TRUE(dialog);
    EXPECT_TRUE(dialog->isVisible());
}

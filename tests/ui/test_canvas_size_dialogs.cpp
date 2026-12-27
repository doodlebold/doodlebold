#include "core/document/Document.h"
#include "core/io/FileLimits.h"
#include "core/paint/StrokeMemory.h"
#include "ui/CanvasSizeDialogs.h"
#include "ui/FrameProgress.h"
#include "ui/NewCanvasDialog.h"
#include "ui/PointingTip.h"
#include "ui/Theme.h"
#include "ui/Toast.h"
#include "ScreenshotSupport.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QPainter>
#include <QProgressDialog>
#include <QWidget>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QToolButton>

#include <gtest/gtest.h>

using namespace doodlebold;
using transform::ScaleFilter;

namespace {

// As typing does: the text, then textEdited.
void type(QLineEdit* edit, const QString& text) {
    edit->setText(text);
    emit edit->textEdited(text);
}

// A small painting for the previews: a sky, a sun and a ground, with one-pixel stripes that resampling shows.
QImage painting(const QSize& size) {
    QImage image(size, QImage::Format_RGBA8888_Premultiplied);
    image.fill(QColor(110, 170, 230));
    QPainter p(&image);
    p.fillRect(QRect(0, size.height() * 2 / 3, size.width(), size.height() / 3), QColor(70, 140, 60));
    p.setBrush(QColor(250, 210, 60));
    p.setPen(Qt::NoPen);
    p.drawEllipse(QPoint(size.width() * 2 / 3, size.height() / 3), size.height() / 6, size.height() / 6);
    for (int x = 0; x < size.width(); x += 2)
        p.fillRect(QRect(x, size.height() / 2 - 4, 1, 8), Qt::black);
    return image;
}

Backdrop white() {
    return Backdrop{};
}

const QString kPastLimit = QStringLiteral("Canvases are at most 16384 × 16384 pixels.");

QRect onScreen(const QWidget* widget) {
    return {widget->mapToGlobal(QPoint(0, 0)), widget->size()};
}

// Shown and the active window, as it is when someone types in it, and all of it on the screen.
void open(QWidget& dialog) {
    dialog.move(dialog.screen()->availableGeometry().topLeft());
    dialog.show();
    dialog.activateWindow();
    QCoreApplication::processEvents();
}

QImage shown(const QLabel* label) {
    return label->pixmap().toImage();
}

class CanvasSizeDialogs : public testing::Test {
protected:
    void SetUp() override { test::applyTheme(); }
};

}

TEST_F(CanvasSizeDialogs, CanvasSizeStartsCentred) {
    CanvasSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    EXPECT_EQ(dialog.findChild<QLabel*>(QStringLiteral("currentSizeLabel"))->text(), QStringLiteral("Current Size: 200 × 150 pixels"));
    EXPECT_EQ(dialog.newSize(), QSize(200, 150));
    EXPECT_EQ(dialog.anchor(), Qt::AlignCenter);
    EXPECT_TRUE(dialog.anchorButton(4)->isChecked());
    EXPECT_FALSE(dialog.linkButton()->isChecked()) << "one side changes alone at first";
    EXPECT_TRUE(dialog.okButton()->isEnabled());
    EXPECT_FALSE(dialog.preview()->pixmap().isNull());
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("canvas-size-dialog")));
    // Wider and taller, kept at the middle of the right side, as the screenshot sent in had it.
    type(dialog.widthEdit(), QStringLiteral("300"));
    type(dialog.heightEdit(), QStringLiteral("250"));
    dialog.anchorButton(5)->click();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("canvas-size-dialog-right")));
    type(dialog.widthEdit(), QStringLiteral("120"));
    type(dialog.heightEdit(), QStringLiteral("100"));
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("canvas-size-dialog-cut")));
}

// "I can't see anything to click on when I click on a corner": every cell has a raised fill, chosen or not, arrow or not.
TEST_F(CanvasSizeDialogs, EveryAnchorCellLooksLikeAButton) {
    CanvasSizeDialog dialog(QSize(200, 150));
    dialog.anchorButton(0)->click();
    for (int cell = 0; cell < 9; ++cell)
        EXPECT_EQ(dialog.anchorButton(cell)->property("role").toString(), QStringLiteral("anchorCell")) << cell;
    EXPECT_EQ(dialog.anchorButton(8)->text(), QString()) << "two cells away: no arrow, but the cell's fill";
}

TEST_F(CanvasSizeDialogs, CanvasSizePreviewFollows) {
    CanvasSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    const QImage centred = shown(dialog.preview());
    type(dialog.widthEdit(), QStringLiteral("400"));
    const QImage wider = shown(dialog.preview());
    EXPECT_NE(wider, centred);
    dialog.anchorButton(3)->click();
    EXPECT_NE(shown(dialog.preview()), wider) << "the picture moves to the left side";
    type(dialog.widthEdit(), QStringLiteral("0"));
    EXPECT_EQ(shown(dialog.preview()), centred) << "a size no canvas can have shows the canvas as it is";
}

TEST_F(CanvasSizeDialogs, PreviewKeepsItsMiddleWhole) {
    const CanvasPicture picture = canvasPicture(painting(QSize(3000, 1000)), white());
    const int thumbnail = 2 * test::px(160);  // the preview box's side, drawn at twice the screen's pixels
    EXPECT_EQ(picture.thumbnail.width(), thumbnail);
    EXPECT_NEAR(picture.thumbnail.height(), 1000 * thumbnail / 3000, 1) << "in proportion";
    EXPECT_EQ(picture.centre.size(), QSize(512, 512));
    const CanvasPicture smallCanvas = canvasPicture(painting(QSize(40, 30)), white());
    EXPECT_EQ(smallCanvas.centre.size(), QSize(40, 30));
}

TEST_F(CanvasSizeDialogs, CanvasSizeLinkKeepsProportion) {
    CanvasSizeDialog dialog(QSize(200, 100));
    type(dialog.widthEdit(), QStringLiteral("300"));
    EXPECT_EQ(dialog.newSize(), QSize(300, 100));
    dialog.linkButton()->setChecked(true);
    type(dialog.widthEdit(), QStringLiteral("400"));
    EXPECT_EQ(dialog.newSize(), QSize(400, 200));
    type(dialog.heightEdit(), QStringLiteral("25"));
    EXPECT_EQ(dialog.newSize(), QSize(50, 25));
}

// Percent is of the current size, starting at 100, and New Size says what it comes to in pixels.
TEST_F(CanvasSizeDialogs, CanvasSizeTakesPercent) {
    CanvasSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 200 × 150 pixels"));
    dialog.unitCombo()->setCurrentIndex(1);
    EXPECT_EQ(dialog.widthEdit()->text(), QStringLiteral("100"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("100"));
    EXPECT_EQ(dialog.newSize(), QSize(200, 150)) << "the unit alone changes nothing";
    const QImage before = shown(dialog.preview());
    type(dialog.widthEdit(), QStringLiteral("150"));
    EXPECT_EQ(dialog.newSize(), QSize(300, 150));
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 300 × 150 pixels"));
    const QImage wider = shown(dialog.preview());
    EXPECT_NE(wider, before);
    dialog.anchorButton(3)->click();
    EXPECT_NE(shown(dialog.preview()), wider) << "the picture moves to the left side";
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("canvas-size-dialog-percent")));
    dialog.unitCombo()->setCurrentIndex(0);
    EXPECT_EQ(dialog.widthEdit()->text(), QStringLiteral("300")) << "the size typed, now in pixels";
    EXPECT_EQ(dialog.newSize(), QSize(300, 150));
}

TEST_F(CanvasSizeDialogs, CanvasSizeLinksPercent) {
    CanvasSizeDialog dialog(QSize(200, 100));
    dialog.unitCombo()->setCurrentIndex(1);
    dialog.linkButton()->setChecked(true);
    type(dialog.widthEdit(), QStringLiteral("50"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("50"));
    EXPECT_EQ(dialog.newSize(), QSize(100, 50));
}

TEST_F(CanvasSizeDialogs, CanvasSizeLimitsPercent) {
    CanvasSizeDialog dialog(QSize(200, 150));
    dialog.unitCombo()->setCurrentIndex(1);
    type(dialog.widthEdit(), QStringLiteral("10000"));
    EXPECT_FALSE(dialog.okButton()->isEnabled()) << "20,000 pixels wide";
    EXPECT_EQ(dialog.tip()->text(), kPastLimit) << "and says why";
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 20000 × 150 pixels")) << "still the size typed";
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("canvas-size-dialog-limit")));
    type(dialog.widthEdit(), QString());
    EXPECT_FALSE(dialog.okButton()->isEnabled());
    EXPECT_EQ(dialog.tip()->text(), QString());
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("Enter a width and a height."));
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("canvas-size-dialog-empty")));
}

TEST_F(CanvasSizeDialogs, AnchorShowsGrowthDirection) {
    CanvasSizeDialog dialog(QSize(200, 150));
    dialog.anchorButton(8)->click();
    EXPECT_EQ(dialog.anchor(), Qt::AlignRight | Qt::AlignBottom);
    EXPECT_TRUE(dialog.anchorButton(8)->isChecked());
    EXPECT_FALSE(dialog.anchorButton(4)->isChecked());
    EXPECT_EQ(dialog.anchorButton(8)->text(), QStringLiteral("●"));
    EXPECT_EQ(dialog.anchorButton(4)->text(), QStringLiteral("↖"));
    EXPECT_EQ(dialog.anchorButton(5)->text(), QStringLiteral("↑"));
    EXPECT_EQ(dialog.anchorButton(0)->text(), QString()) << "two cells away: no arrow";
    dialog.anchorButton(1)->click();
    EXPECT_EQ(dialog.anchor(), Qt::AlignHCenter | Qt::AlignTop);
}

TEST_F(CanvasSizeDialogs, CanvasSizeRefusesWhatNoCanvasCanBe) {
    CanvasSizeDialog dialog(QSize(200, 150));
    type(dialog.widthEdit(), QString());
    EXPECT_FALSE(dialog.okButton()->isEnabled());
    type(dialog.widthEdit(), QStringLiteral("0"));
    EXPECT_FALSE(dialog.okButton()->isEnabled());
    type(dialog.widthEdit(), QString::number(kMaxCanvasSide + 1));
    EXPECT_FALSE(dialog.okButton()->isEnabled());
    EXPECT_EQ(dialog.tip()->text(), kPastLimit) << "and says why";
    type(dialog.widthEdit(), QString::number(kMaxCanvasSide));
    EXPECT_TRUE(dialog.okButton()->isEnabled());
    EXPECT_EQ(dialog.tip()->text(), QString());
}

TEST_F(CanvasSizeDialogs, ImageSizeKeepsProportion) {
    ImageSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    EXPECT_TRUE(dialog.linkButton()->isChecked());
    EXPECT_EQ(dialog.filter(), ScaleFilter::Bicubic);
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 200 × 150 pixels, prints at 7.1 × 5.3 cm"));
    type(dialog.widthEdit(), QStringLiteral("400"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("300"));
    EXPECT_EQ(dialog.newSize(), QSize(400, 300));
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 400 × 300 pixels, prints at 14.1 × 10.6 cm"));
    ASSERT_EQ(dialog.filterCombo()->count(), 3);
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("image-size-dialog")));
    dialog.filterCombo()->setCurrentIndex(0);
    EXPECT_EQ(dialog.filter(), ScaleFilter::Nearest);
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("image-size-dialog-nearest")));
}

TEST_F(CanvasSizeDialogs, ImageSizePreviewFollows) {
    ImageSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    const QImage whole = shown(dialog.preview());
    dialog.linkButton()->setChecked(false);
    type(dialog.widthEdit(), QStringLiteral("400"));
    EXPECT_NE(shown(dialog.preview()), whole) << "the new proportions";
    type(dialog.heightEdit(), QStringLiteral("600"));
    dialog.filterCombo()->setCurrentIndex(dialog.filterCombo()->findData(static_cast<int>(ScaleFilter::Nearest)));
    const QImage nearest = shown(dialog.sample());
    dialog.filterCombo()->setCurrentIndex(dialog.filterCombo()->findData(static_cast<int>(ScaleFilter::Bilinear)));
    const QImage bilinear = shown(dialog.sample());
    dialog.filterCombo()->setCurrentIndex(dialog.filterCombo()->findData(static_cast<int>(ScaleFilter::Bicubic)));
    EXPECT_NE(nearest, bilinear) << "the detail shows the resampling";
    EXPECT_NE(shown(dialog.sample()), bilinear);
    EXPECT_NE(shown(dialog.preview()), whole);
}

TEST_F(CanvasSizeDialogs, ImageSizePercentStartsAt100) {
    ImageSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    dialog.unitCombo()->setCurrentIndex(1);
    EXPECT_EQ(dialog.widthEdit()->text(), QStringLiteral("100"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("100"));
    EXPECT_EQ(dialog.newSize(), QSize(200, 150));
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("image-size-dialog-percent")));
}

TEST_F(CanvasSizeDialogs, ImageSizeTakesPercent) {
    ImageSizeDialog dialog(QSize(200, 150));
    type(dialog.widthEdit(), QStringLiteral("400"));
    dialog.unitCombo()->setCurrentIndex(1);
    EXPECT_EQ(dialog.widthEdit()->text(), QStringLiteral("200")) << "the size typed, now in percent";
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("200"));
    type(dialog.widthEdit(), QStringLiteral("50"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("50"));
    EXPECT_EQ(dialog.newSize(), QSize(100, 75));
    dialog.linkButton()->setChecked(false);
    type(dialog.heightEdit(), QStringLiteral("10"));
    EXPECT_EQ(dialog.newSize(), QSize(100, 15));
    type(dialog.widthEdit(), QStringLiteral("10000"));
    EXPECT_FALSE(dialog.okButton()->isEnabled()) << "20,000 pixels wide";
    EXPECT_EQ(dialog.tip()->text(), kPastLimit);
    dialog.unitCombo()->setCurrentIndex(0);
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("15"));
}

TEST_F(CanvasSizeDialogs, ImageSizeSetsTheResolution) {
    ImageSizeDialog dialog(QSize(2000, 1500), canvasPicture(painting(QSize(2000, 1500)), white()), 350.0);
    EXPECT_EQ(dialog.findChild<QLabel*>(QStringLiteral("currentSizeLabel"))->text(),
              QStringLiteral("Current Size: 2000 × 1500 pixels, 350 pixels/inch"));
    EXPECT_EQ(dialog.resolutionEdit()->text(), QStringLiteral("350"));
    EXPECT_TRUE(dialog.resampleCheck()->isChecked());
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 2000 × 1500 pixels, prints at 14.5 × 10.9 cm"));
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("image-size-dialog-opened")));
    type(dialog.resolutionEdit(), QStringLiteral("175.25"));
    EXPECT_EQ(dialog.resolution(), 175.25) << "as typed";
    EXPECT_EQ(dialog.newSize(), QSize(2000, 1500)) << "the pixels don't follow it";
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 2000 × 1500 pixels, prints at 29.0 × 21.7 cm"));
}

// The field rounds what it shows, so an untouched one must not become the resolution.
TEST_F(CanvasSizeDialogs, UntouchedResolutionStays) {
    ImageSizeDialog dialog(QSize(200, 150), {}, 299.9994);
    EXPECT_EQ(dialog.resolutionEdit()->text(), QStringLiteral("300"));
    type(dialog.widthEdit(), QStringLiteral("400"));
    EXPECT_EQ(dialog.resolution(), 299.9994);
}

TEST_F(CanvasSizeDialogs, WithoutResamplingSizeStays) {
    ImageSizeDialog dialog(QSize(2000, 1500), canvasPicture(painting(QSize(2000, 1500)), white()), 350.0);
    const QImage before = shown(dialog.preview());
    type(dialog.widthEdit(), QStringLiteral("99999"));
    EXPECT_FALSE(dialog.okButton()->isEnabled());
    dialog.resampleCheck()->setChecked(false);
    const std::initializer_list<QWidget*> sizing{dialog.widthEdit(), dialog.heightEdit(), dialog.unitCombo(), dialog.linkButton(),
                                                 dialog.filterCombo()};
    for (const QWidget* w : sizing)
        EXPECT_FALSE(w->isEnabled()) << w->objectName().toStdString();
    EXPECT_TRUE(dialog.resolutionEdit()->isEnabled());
    EXPECT_EQ(dialog.newSize(), QSize(2000, 1500)) << "whatever the greyed fields hold";
    EXPECT_TRUE(dialog.okButton()->isEnabled());
    EXPECT_EQ(dialog.tip()->text(), QString());
    EXPECT_EQ(shown(dialog.preview()), before);
    type(dialog.resolutionEdit(), QStringLiteral("300"));
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 2000 × 1500 pixels, prints at 16.9 × 12.7 cm"));
    dialog.resampleCheck()->setChecked(true);
    for (const QWidget* w : sizing)
        EXPECT_TRUE(w->isEnabled()) << w->objectName().toStdString();
    EXPECT_EQ(dialog.widthEdit()->text(), QStringLiteral("99999")) << "still what was typed";
    type(dialog.widthEdit(), QStringLiteral("2000"));
    dialog.resampleCheck()->setChecked(false);
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("image-size-dialog-no-resampling")));
}

TEST_F(CanvasSizeDialogs, ImageSizeNeedsAResolution) {
    ImageSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    const QString ask = QStringLiteral("Enter a size and a resolution.");
    for (const double wrong : {0.0, file_limits::kLeastResolution / 2, file_limits::kMostResolution + 1}) {
        type(dialog.resolutionEdit(), QString::number(wrong, 'f', 1));
        EXPECT_FALSE(dialog.okButton()->isEnabled()) << wrong;
        EXPECT_EQ(dialog.pixelsLabel()->text(), ask) << wrong;
    }
    for (const double most : {file_limits::kLeastResolution, file_limits::kMostResolution}) {
        type(dialog.resolutionEdit(), QString::number(most, 'f', 0));
        EXPECT_TRUE(dialog.okButton()->isEnabled()) << most;
    }
    type(dialog.resolutionEdit(), QString());
    EXPECT_FALSE(dialog.okButton()->isEnabled());
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("image-size-dialog-empty")));
    type(dialog.resolutionEdit(), QStringLiteral("72"));
    type(dialog.widthEdit(), QString());
    EXPECT_EQ(dialog.pixelsLabel()->text(), ask);
    type(dialog.widthEdit(), QString::number(kMaxCanvasSide + 1));
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("New Size: 16385 × 12289 pixels, prints at 578.0 × 433.5 cm"))
        << "still the size typed";
    EXPECT_EQ(dialog.tip()->text(), kPastLimit);
    dialog.adjustSize();
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("image-size-dialog-limit")));
}

TEST_F(CanvasSizeDialogs, TipPointsAtOk) {
    CanvasSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    open(dialog);
    EXPECT_FALSE(dialog.tip()->isVisible());
    type(dialog.widthEdit(), QStringLiteral("99999"));
    ASSERT_TRUE(dialog.tip()->isVisible()) << "by itself";
    EXPECT_EQ(dialog.okButton()->accessibleDescription(), kPastLimit);
    const QRect ok = onScreen(dialog.okButton());
    const PointingTip& tip = *dialog.tip();
    EXPECT_EQ(tip.pos() + tip.point(), QPoint(ok.center().x(), ok.bottom() + 1)) << "its arrow touches OK's bottom edge at its middle";
    EXPECT_GT(tip.y() + tip.bubble().top(), ok.bottom()) << "it covers no field or button";
    EXPECT_EQ(tip.geometry().right(), onScreen(dialog.preview()).right()) << "no further right than the fields and buttons";
    EXPECT_TRUE(dialog.isActiveWindow()) << "it doesn't take the keyboard";
    EXPECT_TRUE(test::saveScreenshot(test::grabWithTip(dialog, *dialog.tip()), QStringLiteral("canvas-size-dialog-limit")));

    const QPoint before = tip.pos();
    dialog.move(dialog.pos() + QPoint(30, 20));
    QCoreApplication::processEvents();
    EXPECT_EQ(tip.pos(), before + QPoint(30, 20)) << "it goes with the dialog";
    type(dialog.widthEdit(), QStringLiteral("300"));
    EXPECT_FALSE(tip.isVisible());
    EXPECT_EQ(dialog.okButton()->accessibleDescription(), QString());
}

TEST_F(CanvasSizeDialogs, TipGoesAboveAtScreenBottom) {
    CanvasSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    open(dialog);
    type(dialog.widthEdit(), QStringLiteral("99999"));
    dialog.move(dialog.x(), dialog.screen()->availableGeometry().bottom() + 1 - dialog.height());
    QCoreApplication::processEvents();
    const QRect ok = onScreen(dialog.okButton());
    const PointingTip& tip = *dialog.tip();
    ASSERT_TRUE(tip.isVisible());
    EXPECT_EQ(tip.pos() + tip.point(), QPoint(ok.center().x(), ok.top())) << "its arrow, now below it, touches OK's top edge";
    EXPECT_LT(tip.y() + tip.bubble().bottom(), ok.top());
    EXPECT_TRUE(test::saveScreenshot(test::grabWithTip(dialog, *dialog.tip()), QStringLiteral("canvas-size-dialog-tip-above")));
}

TEST_F(CanvasSizeDialogs, TipOnlyOnTheActiveWindow) {
    ImageSizeDialog dialog(QSize(200, 150));
    type(dialog.widthEdit(), QStringLiteral("99999"));
    EXPECT_FALSE(dialog.tip()->isVisible()) << "the dialog isn't on the screen yet";
    open(dialog);
    EXPECT_TRUE(dialog.tip()->isVisible());
    QWidget other;
    open(other);
    EXPECT_FALSE(dialog.tip()->isVisible());
    dialog.activateWindow();
    QCoreApplication::processEvents();
    EXPECT_TRUE(dialog.tip()->isVisible());
    dialog.reject();
    EXPECT_FALSE(dialog.tip()->isVisible());
}

// Nothing typed changes a dialog's size, in any unit: a size past the limit, the largest number a field takes, or none.
TEST_F(CanvasSizeDialogs, TypingKeepsEveryDialogsSize) {
    const auto check = [](QDialog& dialog, QLineEdit* width, QLineEdit* height, QComboBox* unit) {
        open(dialog);
        const QSize size = dialog.size();
        for (int entry = 0; entry < unit->count(); ++entry) {
            unit->setCurrentIndex(entry);
            for (const auto& [w, h] : {std::pair{"16000", "160000"}, {"9999999", "9999999"}, {"16384", "16384"}, {"1", "1"}, {"", ""}}) {
                type(width, QString::fromLatin1(w));
                type(height, QString::fromLatin1(h));
                QCoreApplication::processEvents();
                EXPECT_EQ(dialog.size(), size) << w << " × " << h << ' ' << unit->currentText().toStdString();
            }
        }
    };
    CanvasSizeDialog canvas(QSize(2000, 1500));
    check(canvas, canvas.widthEdit(), canvas.heightEdit(), canvas.unitCombo());
    ImageSizeDialog image(QSize(2000, 1500));
    image.linkButton()->setChecked(false);
    check(image, image.widthEdit(), image.heightEdit(), image.unitCombo());
    NewCanvasDialog fresh(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    check(fresh, fresh.fields()->widthEdit(), fresh.fields()->heightEdit(), fresh.fields()->sizeUnitCombo());
}

// The largest canvas's lines show whole, and so does a size a little past it, if not all of what it prints at.
TEST_F(CanvasSizeDialogs, ReadoutsShowWhole) {
    CanvasSizeDialog canvas(QSize(2000, 1500));
    ImageSizeDialog image(QSize(2000, 1500));
    NewCanvasDialog fresh(QStringLiteral("NewCanvas1"), NewCanvasValues{}, defaultCanvasPresets());
    image.linkButton()->setChecked(false);
    for (QDialog* d : std::initializer_list<QDialog*>{&canvas, &image, &fresh})
        open(*d);
    const auto* metrics = fresh.findChild<QLabel*>(QStringLiteral("metricsLabel"));
    const auto fits = [](const QLabel* label, const QString& text) {
        EXPECT_TRUE(label->text().startsWith(text)) << label->text().toStdString();
        EXPECT_LE(label->fontMetrics().horizontalAdvance(text), label->width()) << text.toStdString();
    };
    for (const auto& [w, h] : {std::pair{"16384", "16384"}, {"16000", "160000"}}) {
        for (QLineEdit* e : {canvas.widthEdit(), image.widthEdit(), fresh.fields()->widthEdit()})
            type(e, QString::fromLatin1(w));
        for (QLineEdit* e : {canvas.heightEdit(), image.heightEdit(), fresh.fields()->heightEdit()})
            type(e, QString::fromLatin1(h));
        const QString size = QStringLiteral("%1 × %2").arg(QLatin1String(w), QLatin1String(h));
        const bool possible = canvas.okButton()->isEnabled();
        fits(canvas.pixelsLabel(), QStringLiteral("New Size: ") + size + QStringLiteral(" pixels"));
        fits(image.pixelsLabel(), possible ? image.pixelsLabel()->text() : QStringLiteral("New Size: ") + size + QStringLiteral(" pixels"));
        fits(fresh.findChild<QLabel*>(QStringLiteral("pixelsLabel")), size);
        if (possible)
            fits(metrics, metrics->text());
    }
}

// A side kept in proportion can be past what an int holds; it stays the number it is.
TEST_F(CanvasSizeDialogs, ProportionPastAnIntHolds) {
    ImageSizeDialog dialog(QSize(1, 10000));
    type(dialog.widthEdit(), QStringLiteral("9999999"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("99999990000"));
    EXPECT_EQ(dialog.tip()->text(), kPastLimit);
    EXPECT_FALSE(dialog.okButton()->isEnabled());
}

// Every state of the previews, as the approved mock has them.
TEST_F(CanvasSizeDialogs, PreviewsShowBothSizes) {
    const QSize old(2000, 1500);
    const CanvasPicture picture = canvasPicture(painting(old), white());
    CanvasSizeDialog canvas(old, picture);
    canvas.anchorButton(3)->click();
    open(canvas);
    EXPECT_EQ(canvas.preview()->height(), test::px(160));
    EXPECT_EQ(onScreen(canvas.preview()).right(), onScreen(canvas.linkButton()).right()) << "as wide as the rows";
    const QRect box = canvas.preview()->geometry();
    const auto canvasAt = [&](const char* w, const char* h, const char* name) {
        type(canvas.widthEdit(), QString::fromLatin1(w));
        type(canvas.heightEdit(), QString::fromLatin1(h));
        QCoreApplication::processEvents();
        EXPECT_EQ(canvas.preview()->geometry(), box) << w << " × " << h;
        EXPECT_TRUE(test::saveScreenshot(test::grabWithTip(canvas, *canvas.tip()), QString::fromLatin1(name)));
        return shown(canvas.preview());
    };
    const auto at = [](const QImage& image, double x, double y) {
        return image.pixelColor(int(image.width() * x), int(image.height() * y));
    };
    const QImage grown = canvasAt("2600", "1500", "canvas-size-grown");
    const QImage cut = canvasAt("1200", "1500", "canvas-size-cut");
    canvasAt("2000", "3500", "canvas-size-taller");
    const QImage tooLarge = canvasAt("16000", "160000", "canvas-size-too-large");
    EXPECT_EQ(tooLarge, canvasAt("2000", "1500", "canvas-size-same")) << "the current picture alone";
    // The box's middle is the middle of both sizes together: grown, white from 2000 of 2600 px on; cut, dark from 1200 of 2000 px on.
    const auto across = [&](double canvasX, double widest) {
        const double scale = (test::px(160) - 1 - 2.0 * Theme::kSpace2) / old.height();
        return 0.5 + (canvasX - widest / 2) * scale / box.width();
    };
    EXPECT_EQ(at(grown, across(2300, 2600), 0.3), QColor(Qt::white));
    EXPECT_NE(at(grown, across(1000, 2600), 0.2), QColor(Qt::white));
    EXPECT_GT(at(cut, across(600, 2000), 0.2).blue(), 200);
    EXPECT_LT(at(cut, across(1600, 2000), 0.2).blue(), 100) << "what is cut off is darkened";

    ImageSizeDialog image(old, picture, 350.0);
    image.linkButton()->setChecked(false);
    open(image);
    const auto imageAt = [&](const char* w, const char* h, const char* name) {
        type(image.widthEdit(), QString::fromLatin1(w));
        type(image.heightEdit(), QString::fromLatin1(h));
        QCoreApplication::processEvents();
        EXPECT_EQ(image.preview()->size(), QSize(test::px(160), test::px(160)));
        EXPECT_TRUE(test::saveScreenshot(test::grabWithTip(image, *image.tip()), QString::fromLatin1(name)));
        return shown(image.preview());
    };
    const QImage same = imageAt("2000", "1500", "image-size-same");
    const QImage half = imageAt("1000", "750", "image-size-half");
    imageAt("3000", "1500", "image-size-wider");
    EXPECT_EQ(imageAt("16000", "160000", "image-size-too-large"), same);
    EXPECT_NE(at(same, 0.15, 0.5), Theme::color(Theme::Token::Window));
    EXPECT_EQ(at(half, 0.15, 0.5), Theme::color(Theme::Token::Window)) << "half the size shows as half";
    EXPECT_NE(at(half, 0.4, 0.5), Theme::color(Theme::Token::Window));
}

// Tab goes down the rows as they are shown, from the width, where the dialog opens with its text selected.
void expectTabsDown(QDialog& dialog, const QList<QWidget*>& rows) {
    open(dialog);
    const QWidget* at = dialog.focusWidget();
    ASSERT_EQ(at, rows.first());
    const auto* width = qobject_cast<const QLineEdit*>(at);
    EXPECT_EQ(width->selectedText(), width->text());
    for (QWidget* next : rows.sliced(1)) {
        do
            at = at->nextInFocusChain();
        while (!(at->focusPolicy() & Qt::TabFocus) || !at->isVisible());
        EXPECT_EQ(at, next) << at->objectName().toStdString() << " before " << next->objectName().toStdString();
        at = next;
    }
}

TEST_F(CanvasSizeDialogs, ImageSizeTabsDownItsRows) {
    ImageSizeDialog dialog(QSize(200, 150));
    expectTabsDown(dialog, {dialog.widthEdit(), dialog.heightEdit(), dialog.linkButton(), dialog.unitCombo(), dialog.resolutionEdit(),
                            dialog.resampleCheck(), dialog.filterCombo(), dialog.okButton()});
}

TEST_F(CanvasSizeDialogs, CanvasSizeTabsDownItsRows) {
    CanvasSizeDialog dialog(QSize(200, 150));
    QList<QWidget*> rows{dialog.widthEdit(), dialog.heightEdit(), dialog.linkButton(), dialog.unitCombo()};
    for (int cell = 0; cell < 9; ++cell)
        rows.append(dialog.anchorButton(cell));
    rows.append(dialog.okButton());
    expectTabsDown(dialog, rows);
}

// The rows of each, from the top, and the edges Canvas Size's share.
TEST_F(CanvasSizeDialogs, RowsStandInOrder) {
    const auto expectDown = [](const QWidget& dialog, const QList<const QWidget*>& rows) {
        for (qsizetype i = 1; i < rows.size(); ++i)
            EXPECT_GT(onScreen(rows[i]).top(), onScreen(rows[i - 1]).bottom()) << dialog.windowTitle().toStdString() << ", row " << i;
    };
    CanvasSizeDialog canvas(QSize(2000, 1500));
    open(canvas);
    const auto* current = canvas.findChild<QLabel*>(QStringLiteral("currentSizeLabel"));
    expectDown(canvas, {current, canvas.preview(), canvas.pixelsLabel(), canvas.widthEdit(), canvas.heightEdit(), canvas.unitCombo(),
                        canvas.anchorButton(0), canvas.okButton()});
    const QRect width = onScreen(canvas.widthEdit()), height = onScreen(canvas.heightEdit()), link = onScreen(canvas.linkButton());
    for (const QWidget* w : std::initializer_list<QWidget*>{canvas.heightEdit(), canvas.unitCombo()}) {
        EXPECT_EQ(onScreen(w).left(), width.left());
        EXPECT_EQ(onScreen(w).right(), width.right());
    }
    EXPECT_EQ(link.right(), onScreen(canvas.preview()).right());
    EXPECT_NEAR(link.center().y(), width.united(height).center().y(), 1);

    ImageSizeDialog image(QSize(2000, 1500), {}, 350.0);
    open(image);
    const auto* imageCurrent = image.findChild<QLabel*>(QStringLiteral("currentSizeLabel"));
    const QFrame* divider = nullptr;
    for (const QFrame* f : image.findChildren<QFrame*>())
        if (f->property("role") == QLatin1String("divider"))
            divider = f;
    ASSERT_TRUE(divider);
    expectDown(image, {imageCurrent, image.preview(), divider, image.pixelsLabel(), image.widthEdit(), image.heightEdit(),
                       image.resolutionEdit(), image.resampleCheck(), image.filterCombo(), image.okButton()});
    EXPECT_EQ(divider->height(), Theme::kBorder);
    const QRect content = image.layout()->contentsRect();
    EXPECT_EQ(divider->geometry().left(), content.left());
    EXPECT_EQ(divider->geometry().right(), content.right());
    EXPECT_EQ(image.preview()->y() - imageCurrent->geometry().bottom(), canvas.preview()->y() - current->geometry().bottom());
}

// The anchor's cells stand in the middle of the dialog, under the preview's middle, with their label centred above them.
TEST_F(CanvasSizeDialogs, AnchorStandsInTheMiddle) {
    CanvasSizeDialog dialog(QSize(2000, 1500));
    open(dialog);
    const QLabel* label = nullptr;
    for (const QLabel* l : dialog.findChildren<QLabel*>())
        if (l->text() == QLatin1String("Anchor"))
            label = l;
    ASSERT_TRUE(label);
    const QRect cells = onScreen(dialog.anchorButton(0)).united(onScreen(dialog.anchorButton(8))), name = onScreen(label);
    const int middle = onScreen(&dialog).center().x();
    EXPECT_NEAR(cells.center().x(), middle, 1);
    EXPECT_NEAR(onScreen(dialog.preview()).center().x(), middle, 1);
    EXPECT_NEAR(name.center().x(), middle, 1);
    EXPECT_EQ(cells.top() - name.bottom() - 1, Theme::comfortable::kLabelGap);
    EXPECT_EQ(name.top() - onScreen(dialog.unitCombo()).bottom() - 1, Theme::comfortable::kRowGap);
}

// Fonts draw here, unlike in the unit tests: a text layer moves with the picture and keeps its text.
TEST_F(CanvasSizeDialogs, TextLayersMoveAndScale) {
    Document doc(QSize(200, 150), Qt::white);
    TextContent content;
    content.origin = QPointF(20, 30);
    TextStyle style;
    style.sizePx = 24.0;
    content.insert(0, QStringLiteral("Hi"), style);
    const LayerId id = doc.addTextLayer(content).value();
    const QRect ink = doc.layer(id)->pixels.contentBounds(true);
    ASSERT_FALSE(ink.isEmpty());
    ASSERT_TRUE(doc.resizeCanvas(QSize(300, 250), Qt::AlignRight | Qt::AlignBottom));
    EXPECT_EQ(doc.layer(id)->text->origin, QPointF(120, 130));
    EXPECT_EQ(doc.layer(id)->pixels.contentBounds(true), ink.translated(100, 100));
    ASSERT_TRUE(doc.scaleImage(QSize(600, 500), ScaleFilter::Bilinear));
    EXPECT_EQ(doc.layer(id)->text->origin, QPointF(240, 260));
    EXPECT_DOUBLE_EQ(doc.layer(id)->text->runs.front().style.sizePx, 48.0);
    EXPECT_EQ(doc.layer(id)->text->plainText(), QStringLiteral("Hi"));
}

// The progress of an edit on every frame says what runs on how many frames, and how far it got, in the locale's numbers.
TEST_F(CanvasSizeDialogs, EveryFrameProgressSaysWhat) {
    QWidget window;
    QString label;
    const EditResult<> done = withFrameProgress(&window, QStringLiteral("Flip Horizontal"), QStringLiteral("Flipping all %1 frames"), 1440,
                                                [&](const Document::FrameProgress& progress) {
                                                    EXPECT_TRUE(progress(312, 1439));
                                                    const auto* dialog =
                                                        window.findChild<QProgressDialog*>(QStringLiteral("frameProgressDialog"));
                                                    label = dialog ? dialog->labelText() : QString();
                                                    return EditResult<>{};
                                                });
    EXPECT_TRUE(done);
    const QLocale locale;
    EXPECT_EQ(label, QStringLiteral("Flipping all %1 frames\n%2 of %1 frames. Cancel leaves the canvas as it was.")
                         .arg(locale.toString(1440), locale.toString(312)));
    // Every drawn track's frames count, a picture's one.
    Document d(QSize(32, 32), Qt::white);
    EXPECT_EQ(everyFrameCount(d.animation()), 1);
    ASSERT_TRUE(d.newFrame());
    ASSERT_TRUE(d.addTrack());
    EXPECT_EQ(everyFrameCount(d.animation()), 3);
}

// Asked of a canvas, both dialogs grey OK for a size that needs more memory than is left, and show the canvas as it is. A size no
// larger, or a new resolution alone, is never refused, however little is left.
TEST_F(CanvasSizeDialogs, TooMuchMemoryGreysOk) {
    Document doc(QSize(500, 400), Qt::white);
    const auto check = [](auto& dialog) {
        const QString needs = QStringLiteral("This size needs about ");
        const QImage before = shown(dialog.preview());
        const auto ask = [&](const char* w, const char* h) {
            type(dialog.widthEdit(), QString::fromLatin1(w));
            type(dialog.heightEdit(), QString::fromLatin1(h));
        };
        constexpr std::int64_t kRoom = std::int64_t{500} << 20;
        stroke_memory::setPolicy({stroke_memory::heldBytes() + kRoom, true});
        dialog.linkButton()->setChecked(false);
        ask("16000", "16000");
        EXPECT_FALSE(dialog.okButton()->isEnabled());
        EXPECT_TRUE(dialog.tip()->text().startsWith(needs)) << dialog.tip()->text().toStdString();
        EXPECT_EQ(shown(dialog.preview()), before);
        ask("16000", "160000");
        EXPECT_EQ(dialog.tip()->text(), kPastLimit) << "the limit's text alone";
        ask("600", "500");
        EXPECT_TRUE(dialog.okButton()->isEnabled());
        stroke_memory::setPolicy({1, true});
        ask("600", "501");
        EXPECT_FALSE(dialog.okButton()->isEnabled());
        for (const auto& [w, h] : {std::pair{"500", "400"}, {"300", "400"}, {"10", "10"}}) {
            ask(w, h);
            EXPECT_TRUE(dialog.okButton()->isEnabled()) << w << " x " << h;
            EXPECT_EQ(dialog.tip()->text(), QString());
        }
    };
    int asked = 0;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<CanvasSizeDialog*>(QApplication::activeModalWidget());
        ASSERT_TRUE(dialog);
        ++asked;
        check(*dialog);
        dialog->reject();
    });
    EXPECT_FALSE(askCanvasSize(doc, nullptr, {}));
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<ImageSizeDialog*>(QApplication::activeModalWidget());
        ASSERT_TRUE(dialog);
        ++asked;
        check(*dialog);
        type(dialog->widthEdit(), QStringLiteral("9000"));
        EXPECT_FALSE(dialog->okButton()->isEnabled());
        dialog->findChild<QCheckBox*>(QStringLiteral("resampleCheck"))->setChecked(false);
        type(dialog->resolutionEdit(), QStringLiteral("600"));
        EXPECT_TRUE(dialog->okButton()->isEnabled()) << "the resolution alone";
        dialog->reject();
    });
    EXPECT_FALSE(askImageSize(doc, nullptr, {}));
    EXPECT_EQ(asked, 2);
    stroke_memory::setPolicy({});
}

// Frames that wait in a file are counted only as they are scaled: the edit stops with the tip's words, and nothing has changed.
TEST_F(CanvasSizeDialogs, StoppedPartwaySaysWhy) {
    Document drawn(QSize(1500, 1500), Qt::white);
    for (int i = 0; i < 12; ++i)
        ASSERT_TRUE(drawn.newFrame());
    DocumentContent content = drawn.content();
    for (AnimationFrame& f : content.state.animation.tracks.front().frames)
        if (f.layers)
            f.layers = FrameLayers::fromFile(*f.layers->outline(), true, [](const FrameNodes& outline) {
                FrameNodes nodes = outline;
                nodes.front().pixels.fill(Qt::blue);
                return std::optional(nodes);
            });
    Document doc(std::move(content));
    constexpr std::int64_t kRoom = std::int64_t{300} << 20;  // some of the frames' 50 MB, not twelve
    stroke_memory::setPolicy({stroke_memory::heldBytes() + kRoom, true});
    QString said;
    // The progress bar, which opens after the dialog, is passed by.
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, [&] {
        if (auto* dialog = qobject_cast<ImageSizeDialog*>(QApplication::activeModalWidget())) {
            type(dialog->widthEdit(), QStringLiteral("2500"));
            EXPECT_TRUE(dialog->okButton()->isEnabled()) << dialog->tip()->text().toStdString();
            dialog->okButton()->isEnabled() ? dialog->accept() : dialog->reject();
        }
    });
    watch.start(1);
    const EditResult<> done = askImageSize(doc, nullptr, [&](const QString& why) { said = why; });
    stroke_memory::setPolicy({});
    ASSERT_FALSE(done);
    EXPECT_EQ(done.error(), EditError::NoChange) << "it has been said";
    EXPECT_TRUE(said.startsWith(QStringLiteral("This size needs about "))) << said.toStdString();
    EXPECT_EQ(doc.size(), QSize(1500, 1500));
    // As the window shows it, where every refused edit is said.
    QWidget window;
    window.resize(test::px(700), test::px(200));
    ToastStack toasts(&window, &window);
    window.show();
    toasts.showMessage(said);
    ASSERT_EQ(toasts.toasts().size(), 1);
    // Faded in and in place.
    QElapsedTimer sinceShown;
    sinceShown.start();
    while (sinceShown.elapsed() < 2 * Theme::kMotionSlow)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    EXPECT_TRUE(window.rect().contains(QRect(QPoint(0, 0), toasts.toasts().front()->size()))) << "all of it fits";
    EXPECT_TRUE(test::saveScreenshot(window.grab(), QStringLiteral("image-size-stopped-partway")));
    EXPECT_EQ(doc.undoStack()->count(), 0);
}

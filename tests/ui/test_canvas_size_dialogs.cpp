#include "core/document/Document.h"
#include "core/io/FileLimits.h"
#include "ui/CanvasSizeDialogs.h"
#include "ui/FrameProgress.h"
#include "ScreenshotSupport.h"

#include <QComboBox>
#include <QLabel>
#include <QPainter>
#include <QProgressDialog>
#include <QWidget>
#include <QLineEdit>
#include <QPushButton>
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
    EXPECT_EQ(dialog.findChild<QLabel*>(QStringLiteral("currentSizeLabel"))->text(), QStringLiteral("200 × 150 pixels"));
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
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("200 × 150 pixels"));
    dialog.unitCombo()->setCurrentIndex(1);
    EXPECT_EQ(dialog.widthEdit()->text(), QStringLiteral("100"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("100"));
    EXPECT_EQ(dialog.newSize(), QSize(200, 150)) << "the unit alone changes nothing";
    const QImage before = shown(dialog.preview());
    type(dialog.widthEdit(), QStringLiteral("150"));
    EXPECT_EQ(dialog.newSize(), QSize(300, 150));
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("300 × 150 pixels"));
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
    EXPECT_FALSE(dialog.limitLabel()->isHidden()) << "and says why";
    EXPECT_EQ(dialog.pixelsLabel()->text(), QString());
    EXPECT_TRUE(test::saveScreenshot(dialog.grab(), QStringLiteral("canvas-size-dialog-limit")));
    type(dialog.widthEdit(), QString());
    EXPECT_FALSE(dialog.okButton()->isEnabled());
    EXPECT_TRUE(dialog.limitLabel()->isHidden());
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
    EXPECT_FALSE(dialog.limitLabel()->isHidden()) << "and says why";
    type(dialog.widthEdit(), QString::number(kMaxCanvasSide));
    EXPECT_TRUE(dialog.okButton()->isEnabled());
    EXPECT_TRUE(dialog.limitLabel()->isHidden());
}

TEST_F(CanvasSizeDialogs, ImageSizeKeepsProportion) {
    ImageSizeDialog dialog(QSize(200, 150), canvasPicture(painting(QSize(200, 150)), white()));
    EXPECT_TRUE(dialog.linkButton()->isChecked());
    EXPECT_EQ(dialog.filter(), ScaleFilter::Bicubic);
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("200 × 150 pixels"));
    type(dialog.widthEdit(), QStringLiteral("400"));
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("300"));
    EXPECT_EQ(dialog.newSize(), QSize(400, 300));
    EXPECT_EQ(dialog.pixelsLabel()->text(), QStringLiteral("400 × 300 pixels"));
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
    EXPECT_FALSE(dialog.limitLabel()->isHidden());
    dialog.unitCombo()->setCurrentIndex(0);
    EXPECT_EQ(dialog.heightEdit()->text(), QStringLiteral("15"));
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

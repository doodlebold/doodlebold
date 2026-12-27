#include "core/document/Document.h"
#include "core/selection/SelectionOps.h"

#include <QPainter>

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>

using namespace doodlebold;

// A frame's thumbnail in the timeline (Document::cellThumbnail) against what the canvas shows.
namespace {

constexpr QSize kThumbCanvas(64, 48);
constexpr int kThumbHeight = 48;  // px: the canvas's own, so a thumbnail's pixels are the canvas's

void fillWhole(Document& doc, const QColor& colour) {
    ASSERT_TRUE(doc.fillLayer(doc.currentLayerId(), colour).ok());
}

void changeProps(Document& doc, LayerId id, const std::function<void(LayerProps&)>& change) {
    LayerProps props = doc.layer(id)->props;
    change(props);
    if (props != doc.layer(id)->props) {
        ASSERT_TRUE(doc.setLayerProps(id, props).ok());
    }
}

// The current layer in a new folder at `opacity` percent.
LayerId inFolder(Document& doc, LayerId id, int opacity) {
    const auto folder = doc.addFolder();
    EXPECT_TRUE(folder.ok());
    EXPECT_TRUE(doc.moveLayer(id, folder.value(), 0).ok());
    changeProps(doc, folder.value(), [opacity](LayerProps& p) { p.opacity = opacity; });
    return folder.value();
}

int thumbnailGrey(const Document& doc) {
    return doc.cellThumbnail(0, 0, kThumbHeight).pixelColor(kThumbCanvas.width() / 2, kThumbCanvas.height() / 2).red();
}

int canvasGrey(Document& doc) {
    return doc.displayImage().pixelColor(kThumbCanvas.width() / 2, kThumbCanvas.height() / 2).red();
}

constexpr int kRounding = 1;  // of 255: the thumbnail fades in 8 bits, the canvas in 16

}

// A folder's opacity counts once in a frame's thumbnail, nested or not, whatever its blend mode, as on the canvas.
TEST(CellThumbnail, FoldersFadeOnce) {
    for (const BlendMode mode : {BlendMode::Normal, BlendMode::PassThrough, BlendMode::Multiply}) {
        SCOPED_TRACE(int(mode));
        Document doc(kThumbCanvas, Qt::white);
        fillWhole(doc, Qt::black);
        const LayerId inner = inFolder(doc, doc.currentLayerId(), 50);
        changeProps(doc, inner, [mode](LayerProps& p) { p.mode = mode; });
        EXPECT_NEAR(canvasGrey(doc), 128, kRounding);
        EXPECT_NEAR(thumbnailGrey(doc), canvasGrey(doc), kRounding) << "one folder";
        inFolder(doc, inner, 50);
        EXPECT_NEAR(canvasGrey(doc), 191, kRounding);
        EXPECT_NEAR(thumbnailGrey(doc), canvasGrey(doc), kRounding) << "in another";
    }
}

TEST(CellThumbnail, ClippingFolderFadesOnce) {
    Document doc(kThumbCanvas, Qt::white);
    fillWhole(doc, Qt::white);  // what the folder clips to
    const auto top = doc.addLayer();
    ASSERT_TRUE(top.ok());
    fillWhole(doc, Qt::black);
    const LayerId folder = inFolder(doc, top.value(), 50);
    changeProps(doc, folder, [](LayerProps& p) { p.clipping = true; });
    EXPECT_NEAR(canvasGrey(doc), 128, kRounding);
    EXPECT_NEAR(thumbnailGrey(doc), canvasGrey(doc), kRounding);
}

// Plain layers are drawn as they were, to the pixel: each layer's own thumbnail at its opacity over the paper.
TEST(CellThumbnail, PlainLayersAreUnchanged) {
    constexpr int kSmall = 20;  // px high, so pixels are averaged
    Document doc(kThumbCanvas, Qt::white);
    ASSERT_TRUE(doc.fillArea(doc.currentLayerId(), Qt::darkGreen, selection::rectangle(kThumbCanvas, QRect(3, 5, 30, 21), false)));
    const LayerId below = doc.currentLayerId();
    changeProps(doc, below, [](LayerProps& p) { p.opacity = 70; });
    const LayerId above = doc.addLayer().value();
    ASSERT_TRUE(doc.fillArea(above, Qt::red, selection::rectangle(kThumbCanvas, QRect(17, 11, 40, 30), false)));
    changeProps(doc, above, [](LayerProps& p) { p.opacity = 35; });
    const QImage thumbnail = doc.cellThumbnail(0, 0, kSmall);
    QImage expected(thumbnail.size(), thumbnail.format());
    expected.fill(Qt::white);
    QPainter p(&expected);
    for (const LayerId id : {below, above}) {
        p.setOpacity(doc.layer(id)->props.opacity / 100.0);
        p.drawImage(0, 0, doc.layer(id)->pixels.thumbnail(std::max(thumbnail.width(), thumbnail.height())));
    }
    p.end();
    EXPECT_EQ(thumbnail, expected);
}

// A composite's faded track is a faded folder in what its block shows.
TEST(CellThumbnail, CompositeTrackFadesOnce) {
    Document doc(kThumbCanvas, Qt::white);
    fillWhole(doc, Qt::black);
    const auto made = doc.makeComposite({{0, 0}});
    ASSERT_TRUE(made.ok());
    ASSERT_TRUE(doc.openComposite(made.value()).ok());
    ASSERT_TRUE(doc.setTrackOpacity(0, 50).ok());
    ASSERT_TRUE(doc.closeComposite().ok());
    EXPECT_NEAR(canvasGrey(doc), 128, kRounding);
    EXPECT_NEAR(thumbnailGrey(doc), canvasGrey(doc), kRounding);
}

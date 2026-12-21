#include "ScreenshotSupport.h"
#include "core/document/TransformSession.h"
#include "core/document/Document.h"
#include "core/io/DoodleFormat.h"
#include "core/io/FileIo.h"
#include "core/io/FileLimits.h"
#include "core/io/FormatRegistry.h"
#include "core/io/PluginFormat.h"
#include "core/io/PluginHost.h"
#include "core/io/PluginLoader.h"
#include "core/text/TextLayout.h"
#include "core/tools/ToolBox.h"
#include "ui/CanvasView.h"
#include "ui/tools/TextTool.h"

#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QPainter>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>

using namespace doodlebold;

namespace {

TextStyle style(double size = 20.0, bool bold = false, QColor colour = Qt::black) {
    TextStyle s;
    s.font = QFontDatabase::systemFont(QFontDatabase::GeneralFont).family();
    s.sizePx = size;
    s.bold = bold;
    s.colour = colour;
    return s;
}

TextContent text(const QString& s, QPointF origin = {40, 30}, const TextStyle& st = style()) {
    TextContent t;
    t.origin = origin;
    t.emptyStyle = st;
    t.insert(0, s, st);
    return t;
}

QRect inkBounds(const TiledImage& img) {
    return img.contentBounds(true);
}

class Host : public ToolHost {
public:
    explicit Host(Document* doc) : m_doc(doc) {}
    Document* toolDocument() override { return m_doc; }
    ToolBox* toolBox() override { return &tools; }
    double docPerPixel() const override { return 1.0; }
    void toolChanged() override { ++changes; }
    void toolMessage(const QString& t) override { messages << t; }
    TransformSession* session() override { return nullptr; }
    bool startMoveSession() override { return false; }
    void finishSession(bool) override {}
    bool isCurrentCanvas() const override { return current; }

    ToolBox tools;
    bool current = true;
    int changes = 0;
    QStringList messages;

private:
    Document* m_doc;
};

ToolPointer at(QPointF doc, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    ToolPointer p;
    p.doc = doc;
    p.widget = doc;
    p.modifiers = mods;
    return p;
}

void type(TextTool& tool, const QString& s) {
    for (QChar c : s) {
        QKeyEvent e(QEvent::KeyPress, c == QLatin1Char('\n') ? Qt::Key_Return : 0, Qt::NoModifier,
                    c == QLatin1Char('\n') ? QString() : QString(c));
        EXPECT_TRUE(tool.wantsKey(&e));
        EXPECT_TRUE(tool.keyPress(&e));
    }
}

void key(TextTool& tool, int k, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QKeyEvent e(QEvent::KeyPress, k, mods);
    tool.keyPress(&e);
}

// A format plugin in this process (format_plugin.h), reading with `g_pluginRead`.
std::function<int(const doodlebold_read_host*)> g_pluginRead;

int pluginRead(const doodlebold_read_host* host) {
    return g_pluginRead(host);
}

FileResult<LoadedDocument> readWithPlugin(std::function<int(const doodlebold_read_host*)> read) {
    g_pluginRead = std::move(read);
    doodlebold_format f{};
    f.struct_size = sizeof f;
    f.id = "text-drawing-test";
    f.name = "Text drawing test";
    f.extensions = "textdrawingtest";
    f.read = pluginRead;
    const PluginFormat plugin = PluginFormat::fromFunctionsForTests(f);
    QBuffer buf;
    buf.setData("anything");
    buf.open(QIODevice::ReadOnly);
    auto result = plugin.read(buf);
    g_pluginRead = nullptr;  // it may refer to the caller's variables
    return result;
}

// Where oneTextLayer's text starts, in canvas px.
constexpr double kPluginTextOrigin = 20.0;

// A plugin's one-run text layer of `text` in `font` (NULL: the system's), at `size` px, from kPluginTextOrigin each way, on a
// 300 × 120 canvas; add_text_layer()'s answer in `added`.
std::function<int(const doodlebold_read_host*)> oneTextLayer(const std::string& text, double size, std::int32_t& added,
                                                             const char* font = nullptr) {
    return [text, size, &added, font](const doodlebold_read_host* host) {
        const std::uint8_t white[4] = {255, 255, 255, 255};
        host->set_canvas(host->context, 300, 120, 0.0, white);
        doodlebold_text_run run{};
        run.struct_size = sizeof run;
        run.text = text.c_str();
        run.size_px = size;
        run.font = font;
        run.colour[0] = 200;
        doodlebold_text t{};
        t.struct_size = sizeof t;
        t.origin_x = t.origin_y = kPluginTextOrigin;
        t.run_count = 1;
        t.runs = &run;
        doodlebold_layer layer{};
        layer.struct_size = sizeof layer;
        layer.kind = DOODLEBOLD_LAYER_TEXT;
        layer.parent = -1;
        layer.opacity = 100;
        layer.visible = 1;
        added = host->add_text_layer(host->context, &layer, &t);
        doodlebold_layer folder = layer;
        folder.kind = DOODLEBOLD_LAYER_FOLDER;
        host->add_layer(host->context, &folder);  // the read goes on whether the text was taken or not
        return DOODLEBOLD_OK;
    };
}

}

TEST(TextLayout, FirstLineStartsAtOrigin) {
    const TextLayout one(text(QStringLiteral("Hi")));
    const TextLayout more(text(QStringLiteral("Hi there")));
    EXPECT_NEAR(one.frame().left(), 40, 0.5);
    EXPECT_NEAR(one.frame().top(), 30, 0.5);
    EXPECT_GT(more.frame().width(), one.frame().width());
    const TextLayout two(text(QStringLiteral("Hi\nthere")));
    EXPECT_GT(two.frame().height(), one.frame().height() * 1.8) << "a second line";
}

TEST(TextLayout, CaretAndHitTestingAgree) {
    const TextLayout l(text(QStringLiteral("Hello\nworld")));
    for (int pos : {0, 3, 5, 6, 9, 11}) {
        const QLineF c = l.caret(pos);
        EXPECT_EQ(l.positionAt(c.center() + QPointF(0.2, 0)), pos) << pos;
    }
    EXPECT_LT(l.caret(1).x1(), l.caret(4).x1());
    EXPECT_GT(l.caret(7).y1(), l.caret(1).y1()) << "the second line is lower";
    EXPECT_EQ(l.lineStart(8), 6);
    EXPECT_EQ(l.lineEnd(2), 5);
    EXPECT_EQ(l.lineBelow(2), 8);
    EXPECT_EQ(l.lineAbove(8), 2);
}

TEST(TextLayout, VerticalUsesRightColumns) {
    TextContent t = text(QStringLiteral("Hello\nworld"));
    t.vertical = true;
    const TextLayout l(t);
    EXPECT_NEAR(l.frame().right(), 40, 0.5) << "the first column's right edge is at the origin";
    EXPECT_NEAR(l.frame().top(), 30, 0.5);
    const QRectF across = TextLayout(text(QStringLiteral("Hello\nworld"))).frame();
    EXPECT_NEAR(l.frame().width(), across.height(), 0.5) << "the horizontal frame, turned";
    EXPECT_NEAR(l.frame().height(), across.width(), 0.5);
    EXPECT_LT(l.caret(7).x1(), l.caret(1).x1()) << "the second line is the column to the left";
    EXPECT_GT(l.caret(4).y1(), l.caret(1).y1());
}

TEST(TextLayout, DrawsAntialiasedTextInItsColours) {
    // An outline font: a headless platform's system font can be a bitmap font, which has no partial pixels.
    for (const char* weight : {"Regular", "Bold"})
        QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/Inter-%1.ttf").arg(QLatin1String(weight)));
    ASSERT_TRUE(QFontDatabase::hasFamily(QStringLiteral("Inter")));
    TextStyle redStyle = style(40, false, Qt::red), blueStyle = style(40, true, Qt::blue);
    redStyle.font = blueStyle.font = QStringLiteral("Inter");
    TiledImage img(QSize(300, 200));
    TextContent t = text(QStringLiteral("Ab"), {20, 20}, redStyle);
    t.insert(2, QStringLiteral("cd"), blueStyle);
    const QRect area = TextLayout(t).render(img);
    EXPECT_FALSE(area.isEmpty());
    const QRect ink = inkBounds(img);
    EXPECT_GE(ink.left(), 18);
    EXPECT_GE(ink.top(), 18);
    int red = 0, blue = 0, partial = 0;
    for (int y = ink.top(); y <= ink.bottom(); ++y)
        for (int x = ink.left(); x <= ink.right(); ++x) {
            const auto p = img.pixel(x, y);
            if (p[3] == 0)
                continue;
            red += p[0] > p[2];
            blue += p[2] > p[0];
            partial += p[3] > 0 && p[3] < kChannelOne;
        }
    EXPECT_GT(red, 50);
    EXPECT_GT(blue, 50);
    EXPECT_GT(partial, 20) << "antialiased edges";
}

TEST(TextLayers, AddEditUndoAndName) {
    Document doc(QSize(300, 200), Qt::white);
    const auto id = doc.addTextLayer(text(QString()));
    ASSERT_TRUE(id);
    const LayerNode* n = doc.layer(id.value());
    ASSERT_TRUE(n && n->isText());
    EXPECT_EQ(n->props.name, "Text1");
    EXPECT_EQ(doc.currentLayerId(), id.value());
    EXPECT_TRUE(inkBounds(n->pixels).isEmpty());
    ASSERT_TRUE(doc.setText(id.value(), text(QStringLiteral("H")), 7));
    ASSERT_TRUE(doc.setText(id.value(), text(QStringLiteral("Hi")), 7));
    EXPECT_FALSE(inkBounds(doc.layer(id.value())->pixels).isEmpty()) << "drawn";
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(doc.layer(id.value())->text->isEmpty()) << "both keystrokes are one step";
    ASSERT_TRUE(doc.redo());
    EXPECT_EQ(doc.layer(id.value())->text->plainText(), "Hi");
    EXPECT_EQ(doc.undoStack()->count(), steps);
}

TEST(TextLayers, PixelEditsRefused) {
    Document doc(QSize(300, 200), Qt::white);
    const LayerId id = doc.addTextLayer(text(QStringLiteral("Hi"))).value();
    EXPECT_EQ(doc.paintTarget(id).error(), EditError::NotForThisLayer);
    EXPECT_EQ(doc.fillLayer(id, Qt::red).error(), EditError::NotForThisLayer);
    EXPECT_EQ(doc.clearLayer(id).error(), EditError::NotForThisLayer);
    EXPECT_EQ(doc.cut(id).error(), EditError::NotForThisLayer);
    EXPECT_EQ(doc.moveLayerExactly(id, transform::Turn::Clockwise).error(), EditError::NotForThisLayer);
    const QRect before = inkBounds(doc.layer(id)->pixels);
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::None, QPoint(10, 5)));
    EXPECT_EQ(doc.layer(id)->text->origin, QPointF(50, 35));
    EXPECT_EQ(inkBounds(doc.layer(id)->pixels), before.translated(10, 5));
    const QRect box = doc.transformBounds(id);
    EXPECT_TRUE(doc.transformLayer(id, transform::Quad::of(QRectF(box).translated(3, 0)), transform::Interpolation::Bilinear));
    EXPECT_EQ(doc.layer(id)->text->origin, QPointF(53, 35));
    EXPECT_EQ(doc.transformLayer(id, transform::Quad::of(QRectF(box).adjusted(0, 0, 20, 0)), transform::Interpolation::Bilinear).error(),
              EditError::NotForThisLayer);
}

TEST(TextLayers, OffCanvasTextShows) {
    Document doc(QSize(300, 200), Qt::white);
    const LayerId id = doc.addTextLayer(text(QStringLiteral("Hi"), QPointF(-200, 30))).value();
    const QRect ink = inkBounds(doc.layer(id)->pixels);
    ASSERT_FALSE(ink.isEmpty()) << "its pixels exist off the canvas";
    EXPECT_LT(ink.right(), 0);
    EXPECT_EQ(doc.projection().pixelColor(5, 40), QColor(Qt::white));

    auto session = TransformSession::beginMove(doc, id, MarqueeOptions{});
    ASSERT_TRUE(session.ok());
    auto& move = *session.value();
    EXPECT_EQ(move.sourceBounds(), ink);
    move.setGpuPreview(true);
    const QImage& source = move.floatingPreview().source;
    int strongest = 0;
    for (int y = 0; y < source.height(); ++y)
        for (int x = 0; x < source.width(); ++x)
            strongest = std::max(strongest, source.pixelColor(x, y).alpha());
    EXPECT_GT(strongest, 0) << "the picture the drag draws has the text in it";

    move.setGpuPreview(false);
    const QPointF start = ink.center();
    move.beginDrag(TransformSession::Handle::Inside, start);
    move.dragTo(start + QPointF(250, 0), Qt::NoModifier);
    const QImage shown = move.image();
    bool changed = false;
    for (int y = ink.top(); y <= ink.bottom(); ++y)
        for (int x = ink.left() + 250; x <= ink.right() + 250; ++x)
            changed = changed || (QRect(QPoint(0, 0), shown.size()).contains(x, y) && shown.pixelColor(x, y) != QColor(Qt::white));
    EXPECT_TRUE(changed) << "the text shows during the drag";
    move.endDrag();
    ASSERT_TRUE(move.commit().ok());
    EXPECT_EQ(doc.layer(id)->text->origin, QPointF(50, 30));
}

// Saving keeps only the canvas, but a text layer reaching past it is kept whole, its pixels and its text: moved after opening, it is
// as in the canvas it was saved from.
TEST(TextLayers, SavedTextIsWholeWhenMoved) {
    QTemporaryDir dir;
    const QSize canvas(300, 200);
    Document doc(canvas, Qt::white);
    const LayerId id = doc.addTextLayer(text(QStringLiteral("Hello there"), QPointF(250, 30))).value();
    ASSERT_GE(inkBounds(doc.layer(id)->pixels).right(), canvas.width()) << "reaching past the canvas";
    const QString path = dir.filePath(QStringLiteral("text.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    Document reopened(std::move(loaded.value().content));
    EXPECT_EQ(inkBounds(reopened.layer(id)->pixels), inkBounds(doc.layer(id)->pixels)) << "its pixels past the canvas saved too";
    EXPECT_TRUE(reopened.layer(id)->text == doc.layer(id)->text);
    const QPoint left(-200, 0);
    ASSERT_TRUE(doc.moveLayersExactly({id}, left));
    ASSERT_TRUE(reopened.moveLayersExactly({id}, left));
    EXPECT_EQ(inkBounds(reopened.layer(id)->pixels), inkBounds(doc.layer(id)->pixels));
    EXPECT_EQ(reopened.layer(id)->pixels.toImage(), doc.layer(id)->pixels.toImage());
}

// Text wholly past the canvas, saved and opened again, can still be moved back onto it, and then shows as in the canvas saved from.
TEST(TextLayers, SavedOffCanvasTextMovesBack) {
    QTemporaryDir dir;
    Document doc(QSize(300, 200), Qt::white);
    const LayerId id = doc.addTextLayer(text(QStringLiteral("Hi"), QPointF(-200, 30))).value();
    ASSERT_LT(inkBounds(doc.layer(id)->pixels).right(), 0) << "wholly past the canvas";
    const QString path = dir.filePath(QStringLiteral("text.doodle"));
    ASSERT_TRUE(DoodleFormat::saveKeepingFrames(doc.content(), path));
    auto loaded = io::loadFile(path);
    ASSERT_TRUE(loaded) << qPrintable(loaded.error().describe());
    Document reopened(std::move(loaded.value().content));
    const QPoint right(250, 0);
    ASSERT_TRUE(doc.moveLayersExactly({id}, right));
    ASSERT_TRUE(reopened.moveLayersExactly({id}, right));
    EXPECT_EQ(reopened.layer(id)->pixels.toImage(), doc.layer(id)->pixels.toImage());
}

TEST(TextLayers, RasterizeKeepsThePixels) {
    Document doc(QSize(300, 200), Qt::white);
    const LayerId id = doc.addTextLayer(text(QStringLiteral("Hi"))).value();
    const QRect ink = inkBounds(doc.layer(id)->pixels);
    ASSERT_TRUE(doc.rasterizeLayer(id));
    EXPECT_FALSE(doc.layer(id)->isText());
    EXPECT_FALSE(doc.layer(id)->text);
    EXPECT_EQ(inkBounds(doc.layer(id)->pixels), ink);
    EXPECT_TRUE(doc.fillLayer(id, Qt::red)) << "an ordinary layer now";
}

TEST(TextTool, ClickTypeAndEdit) {
    Document doc(QSize(400, 300), Qt::white);
    Host host(&doc);
    TextTool tool(host);
    tool.press(at({50, 60}));
    tool.release(at({50, 60}));
    const LayerId id = tool.editing();
    ASSERT_TRUE(id.isValid());
    EXPECT_TRUE(doc.layer(id)->isText());
    type(tool, QStringLiteral("Hello"));
    EXPECT_EQ(doc.layer(id)->text->plainText(), "Hello");
    key(tool, Qt::Key_Backspace);
    type(tool, QStringLiteral("p\nInk"));
    EXPECT_EQ(doc.layer(id)->text->plainText(), "Hellp\nInk");
    key(tool, Qt::Key_Home);
    key(tool, Qt::Key_End, Qt::ShiftModifier);
    EXPECT_EQ(tool.anchor(), 6);
    EXPECT_EQ(tool.caret(), 9);
    FixedToolOptions o = host.tools.fixedOptions();
    o.text.bold = true;
    host.tools.setFixedOptions(o);
    const TextContent& t = *doc.layer(id)->text;
    EXPECT_FALSE(t.styleAt(3).bold);
    EXPECT_TRUE(t.styleAt(8).bold);
    host.tools.setColor(Qt::red);
    EXPECT_EQ(doc.layer(id)->text->styleAt(8).colour, QColor(Qt::red));
    EXPECT_EQ(doc.layer(id)->text->styleAt(3).colour, QColor(Qt::black));
    key(tool, Qt::Key_A, Qt::ControlModifier);
    EXPECT_EQ(tool.anchor(), 0);
    EXPECT_EQ(tool.caret(), 9);
}

// Every open canvas's Text tool hears the one ToolBox. Picking a colour or a style for another canvas, or clicking one of its text
// layers (which shows that layer's style in the panel), restyled the text still selected here, as an undo step out of sight.
TEST(TextTool, OnlyCurrentCanvasChanges) {
    Document doc(QSize(400, 300), Qt::white);
    Host host(&doc);
    TextTool tool(host);
    tool.press(at({50, 60}));
    tool.release(at({50, 60}));
    const LayerId id = tool.editing();
    type(tool, QStringLiteral("Hello"));
    key(tool, Qt::Key_A, Qt::ControlModifier);
    const int steps = doc.undoStack()->count();
    host.current = false;
    host.tools.setColor(Qt::red);
    FixedToolOptions o = host.tools.fixedOptions();
    o.text.bold = true;
    o.text.vertical = true;
    host.tools.setFixedOptions(o);
    const TextContent& t = *doc.layer(id)->text;
    EXPECT_EQ(t.styleAt(2).colour, QColor(Qt::black));
    EXPECT_FALSE(t.styleAt(2).bold);
    EXPECT_FALSE(t.vertical);
    EXPECT_EQ(doc.undoStack()->count(), steps);
}

TEST(TextTool, ClickEditsOrStartsLayer) {
    Document doc(QSize(400, 300), Qt::white);
    Host host(&doc);
    TextTool tool(host);
    const LayerId first = doc.addTextLayer(text(QStringLiteral("Hello"), {50, 50})).value();
    doc.setCurrentLayer(doc.layers().root().children.front().props.id);
    const QLineF afterE = TextLayout(*doc.layer(first)->text).caret(2);
    tool.press(at(afterE.center()));
    tool.release(at(afterE.center()));
    EXPECT_EQ(tool.editing(), first);
    EXPECT_EQ(doc.currentLayerId(), first);
    EXPECT_EQ(tool.caret(), 2);
    type(tool, QStringLiteral("!"));
    EXPECT_EQ(doc.layer(first)->text->plainText(), "He!llo");
    tool.press(at({300, 250}));
    EXPECT_NE(tool.editing(), first);
    EXPECT_EQ(doc.layer(tool.editing())->props.name, "Text2");
}

TEST(TextTool, TypingKeysAreTheToolsNotShortcuts) {
    Document doc(QSize(400, 300), Qt::white);
    Host host(&doc);
    TextTool tool(host);
    QKeyEvent e(QEvent::KeyPress, Qt::Key_E, Qt::NoModifier, QStringLiteral("e"));
    EXPECT_FALSE(tool.wantsKey(&e)) << "not editing: E is the Eraser";
    tool.press(at({10, 10}));
    EXPECT_TRUE(tool.wantsKey(&e));
    QKeyEvent space(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
    EXPECT_TRUE(tool.wantsKey(&space)) << "a space, not the pan key";
    QKeyEvent undo(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
    EXPECT_FALSE(tool.wantsKey(&undo)) << "Undo stays the window's";
    key(tool, Qt::Key_Escape);
    EXPECT_FALSE(tool.editing().isValid());
}

TEST(TextTool, Screenshot) {
    Document doc(QSize(320, 160), Qt::white);
    Host host(&doc);
    TextTool tool(host);
    TextContent t = text(QStringLiteral("Hello Ink\n"), {20, 20}, style(24));
    t.insert(t.length(), QStringLiteral("second line"), style(36, true, QColor(200, 40, 40)));
    ASSERT_TRUE(doc.addTextLayer(t));
    QImage shot = doc.projection().copy();
    {
        QPainter p(&shot);
        tool.paintOverlay(p, QTransform());
    }
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(shot), QStringLiteral("text_layer")));
}

// A plugin's text layer is drawn as the text tool draws one.
// A plugin's text layer, drawn with ink exactly as the text tool draws the same text.
void expectDrawnAsTextTool(const LayerNode& n) {
    ASSERT_TRUE(n.text);
    EXPECT_FALSE(inkBounds(n.pixels).isEmpty());
    TiledImage drawn(n.pixels.size());
    TextLayout(*n.text).render(drawn);
    EXPECT_EQ(inkBounds(n.pixels), inkBounds(drawn));
    for (int y = 0; y < drawn.size().height(); ++y)
        for (int x = 0; x < drawn.size().width(); ++x)
            ASSERT_EQ(n.pixels.pixel(x, y), drawn.pixel(x, y)) << x << "," << y;
}

// The layer oneTextLayer adds, read through a plugin; nothing if the read fails.
std::optional<LayerNode> pluginTextLayer(const std::string& text, double size, const char* font = nullptr) {
    std::int32_t added = -1;
    const auto r = readWithPlugin(oneTextLayer(text, size, added, font));
    EXPECT_TRUE(r.ok()) << qPrintable(r.error().describe());
    EXPECT_EQ(added, 0);
    if (!r.ok())
        return std::nullopt;
    return r.value().content.state.layers.root().children.at(0);
}

// At a fractional size, as SAI2 keeps sizes.
TEST(TextLayers, PluginTextIsDrawn) {
    const auto n = pluginTextLayer("Plugin", 37.5);
    ASSERT_TRUE(n);
    EXPECT_EQ(n->text->runs.at(0).style.sizePx, 37.5);
    expectDrawnAsTextTool(*n);
}

// A font that isn't installed falls back as the text tool's own text does, and still draws.
TEST(TextLayers, MissingPluginFontFallsBack) {
    const auto n = pluginTextLayer("Fallback", 30.0, "No Such Font Family");
    ASSERT_TRUE(n);
    EXPECT_EQ(n->text->runs.at(0).style.font, QStringLiteral("No Such Font Family"));
    expectDrawnAsTextTool(*n);
}

// "\n" starts a new line; an emoji among the text draws without trouble.
TEST(TextLayers, PluginLineBreaksDraw) {
    const auto one = pluginTextLayer("one", 30.0);
    const auto three = pluginTextLayer("one\ntwo \xF0\x9F\x98\x80\nthree", 30.0);
    ASSERT_TRUE(one && three);
    expectDrawnAsTextTool(*three);
    EXPECT_GT(inkBounds(three->pixels).height(), 2 * inkBounds(one->pixels).height()) << "three lines";
}

// Opaque colour: inside a glyph the layer's own pixels are fully opaque, in the colour sent.
TEST(TextLayers, PluginTextColourIsOpaque) {
    const auto n = pluginTextLayer("I", 60.0);
    ASSERT_TRUE(n);
    bool opaqueRed = false;
    const QRect ink = inkBounds(n->pixels);
    for (int y = ink.top(); y <= ink.bottom() && !opaqueRed; ++y)
        for (int x = ink.left(); x <= ink.right() && !opaqueRed; ++x) {
            const auto p = n->pixels.pixel(x, y);
            opaqueRed = p[3] == kChannelOne && p[0] > 0 && p[1] == 0 && p[2] == 0;
        }
    EXPECT_TRUE(opaqueRed);
}

// No transform: the text lies level from its origin, its ink starting at the origin's corner.
TEST(TextLayers, PluginTextStartsAtOrigin) {
    constexpr double kSize = 30.0;
    const auto n = pluginTextLayer("Level text", kSize);
    ASSERT_TRUE(n);
    const QRect ink = inkBounds(n->pixels);
    const QRectF line = TextLayout(*n->text).frame();
    EXPECT_NEAR(line.left(), kPluginTextOrigin, 1.0);
    EXPECT_NEAR(line.top(), kPluginTextOrigin, 1.0);
    EXPECT_TRUE(line.adjusted(-kSize, -kSize, kSize, kSize).contains(QRectF(ink))) << "ink within the line, near the origin";
    EXPECT_GT(ink.width(), 2 * ink.height()) << "level, not turned";
}

// Text that would draw over more than the largest layer is refused, before anything is drawn, and the read goes on.
TEST(TextLayers, HugePluginTextIsRefused) {
    constexpr std::size_t kCharacters = 60000;  // at the largest size, a line far wider than the largest layer's area allows
    std::int32_t added = 0;
    const auto r = readWithPlugin(oneTextLayer(std::string(kCharacters, 'W'), DOODLEBOLD_MOST_TEXT_SIZE, added));
    EXPECT_EQ(added, -1);
    ASSERT_TRUE(r.ok()) << qPrintable(r.error().describe());
    EXPECT_EQ(r.value().content.state.layers.root().children.size(), 1u);
}

// A text layer's drawn pixels are held to the file's memory budget before they are drawn: past it, the read fails, as for pixels.
TEST(TextLayers, PluginTextPixelsAreBudgeted) {
    constexpr std::int64_t kLessThanATile = 1024;  // room for the text's few bytes, not for one tile of its pixels
    struct BudgetOf {
        explicit BudgetOf(std::int64_t bytes) { file_limits::decodeBudgetOverride() = bytes; }
        ~BudgetOf() { file_limits::decodeBudgetOverride() = 0; }
    } budget(kLessThanATile);
    std::int32_t added = 0;
    const auto r = readWithPlugin(oneTextLayer("Plugin", 30.0, added));
    EXPECT_EQ(added, -1);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.error().kind, FileError::Kind::TooLarge);
}

// ---- Sizes that are the font's whole height (format_plugin.h's size_is_height) ----

namespace {

// A plugin's two-line text layer ("one", "two") in the system's font, at `size` px, `sizeIsHeight` saying whether that is the
// font's whole height; the run's struct_size `runSize`.
std::optional<TextContent> twoLines(double size, bool sizeIsHeight, bool fitToPixelGrid,
                                    std::uint32_t runSize = sizeof(doodlebold_text_run)) {
    const auto r = readWithPlugin([&](const doodlebold_read_host* host) {
        const std::uint8_t white[4] = {255, 255, 255, 255};
        host->set_canvas(host->context, 300, 300, 0.0, white);
        doodlebold_text_run run{};
        run.struct_size = runSize;
        run.text = "one\ntwo";
        run.size_px = size;
        run.size_is_height = sizeIsHeight ? 1 : 0;
        doodlebold_text t{};
        t.struct_size = sizeof t;
        t.fit_to_pixel_grid = fitToPixelGrid ? 1 : 0;
        t.run_count = 1;
        t.runs = &run;
        doodlebold_layer layer{};
        layer.struct_size = sizeof layer;
        layer.kind = DOODLEBOLD_LAYER_TEXT;
        layer.parent = -1;
        layer.opacity = 100;
        layer.visible = 1;
        return host->add_text_layer(host->context, &layer, &t) < 0 ? DOODLEBOLD_ERROR_CORRUPT : DOODLEBOLD_OK;
    });
    EXPECT_TRUE(r.ok()) << qPrintable(r.error().describe());
    if (!r.ok())
        return std::nullopt;
    return *r.value().content.state.layers.root().children.at(0).text;
}

// How far apart the lines of a text whose second line starts at `secondLine` are drawn, in px.
double linePitch(const TextContent& t, int secondLine) {
    const TextLayout layout(t);
    return layout.caret(secondLine).p1().y() - layout.caret(0).p1().y();
}

constexpr int kSecondLine = 4;  // where "two" starts in "one\ntwo"

// The widest line pitch up to `height` px that the system's font has at any whole-pixel size, the sizes fonts are drawn at.
double nearestPitch(int height, bool fitToPixelGrid) {
    double nearest = 0.0;
    for (int em = 1; em <= height; ++em)
        if (const auto t = twoLines(em, false, fitToPixelGrid))
            if (const double pitch = linePitch(*t, kSecondLine); pitch <= height)
                nearest = std::max(nearest, pitch);
    return nearest;
}

}

// At SAI2's first size, 20 px of whole height, the lines lie 20 px apart, as SAI2 draws them, and the size kept is the em, smaller.
// Not every height can be met exactly (HeightPitchNeverWider): Linux's system font, fitted to the grid, has no whole-pixel size whose
// lines lie 50 px apart, only 49 or 51, and Windows' Arial, not fitted, none at 20, only 19 or 21. There they lie as near as it allows.
TEST(TextLayers, HeightSizeSetsLinePitch) {
    constexpr int kSize = 20;
    for (const bool fit : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "fitted " << fit);
        const auto t = twoLines(kSize, true, fit);
        ASSERT_TRUE(t);
        EXPECT_EQ(linePitch(*t, kSecondLine), nearestPitch(kSize, fit));
        EXPECT_LT(t->runs.at(0).style.sizePx, kSize);
    }
}

// Over many sizes the lines are never further apart than asked, and at most a couple of pixels closer: fonts are drawn at whole
// pixel sizes, and a pixel of em is more than a pixel of height.
TEST(TextLayers, HeightPitchNeverWider) {
    constexpr int kSmallest = 5, kLargest = 120;
    constexpr double kMostCloser = 2.0;
    for (const bool fit : {false, true})
        for (int size = kSmallest; size <= kLargest; ++size) {
            SCOPED_TRACE(::testing::Message() << size << " px, fitted " << fit);
            const auto t = twoLines(size, true, fit);
            ASSERT_TRUE(t);
            const double pitch = linePitch(*t, kSecondLine);
            EXPECT_LE(pitch, size);
            EXPECT_GE(pitch, size - kMostCloser);
        }
}

// 0 is today's meaning: the size is the em, kept as it came.
TEST(TextLayers, HeightZeroKeepsTheEm) {
    for (const bool fit : {false, true}) {
        const auto t = twoLines(20.0, false, fit);
        ASSERT_TRUE(t);
        EXPECT_EQ(t->runs.at(0).style.sizePx, 20.0);
    }
}

// A run as a plugin built before the field made one: the flag past its end is never read, and its size is the em.
TEST(TextLayers, ShortRunIgnoresHeight) {
    const auto t = twoLines(20.0, true, false, static_cast<std::uint32_t>(offsetof(doodlebold_text_run, size_is_height)));
    ASSERT_TRUE(t);
    EXPECT_EQ(t->runs.at(0).style.sizePx, 20.0);
}

namespace {

// text_plugin.c's layers, read through the helper from its build in `folder` (tests/CMakeLists.txt).
std::vector<LayerNode> throughHelper(const char* folder) {
    io::PluginHost::setHelperPath(QStringLiteral(DOODLEBOLD_PLUGIN_HOST));
    FormatRegistry registry;
    const auto allowAll = [](const QString&) { return io::PluginChoice::Allowed; };
    io::loadFormatPlugins(registry, {QDir(QStringLiteral(DOODLEBOLD_TEST_PLUGIN_DIR)).filePath(QString::fromLatin1(folder))}, allowAll);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("a.textlayers"));
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("anything");
    f.close();
    const auto loaded = io::loadFile(path, registry);
    EXPECT_TRUE(loaded.ok()) << (loaded.ok() ? "" : qPrintable(loaded.error().describe()));
    return loaded.ok() ? loaded.value().content.state.layers.root().children : std::vector<LayerNode>{};
}

}

// Through the helper: text_plugin.c's "Height", 20 px of whole height, is drawn with its lines 20 px apart, or as near as the font allows.
TEST(TextLayers, HelperCarriesHeightSize) {
    constexpr int kHeightPx = 20;  // text_plugin.c's HEIGHT_PX
    const std::vector<LayerNode> top = throughHelper("text_layers");
    ASSERT_EQ(top.size(), 4u);
    ASSERT_TRUE(top[3].text);
    EXPECT_EQ(linePitch(*top[3].text, kSecondLine), nearestPitch(kHeightPx, top[3].text->fitToPixelGrid));
    EXPECT_LT(top[3].text->runs.at(0).style.sizePx, kHeightPx);
}

// A plugin built against the header before the field: with fonts there to measure, its sizes still stay the em.
TEST(TextLayers, OldPluginSizesStayEm) {
    const std::vector<LayerNode> top = throughHelper("old_text_layers");
    ASSERT_EQ(top.size(), 3u);
    ASSERT_TRUE(top[0].children.at(0).text);
    std::vector<double> sizes;
    for (const TextRun& r : top[0].children[0].text->runs)
        sizes.push_back(r.style.sizePx);
    EXPECT_EQ(sizes, (std::vector<double>{24.0, 37.5, 12.0}));
}

#include "core/layers/Compositor.h"
#include "core/layers/LayerStack.h"
#include "core/selection/SelectionOps.h"
#include "core/util/WorkerPool.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace doodlebold;

// Small pictures of the Layer Styles, compared to the bit with tests/fixtures/style-pixels/checksums.txt, one "<case> <sha-256>" a line,
// as the brush pixels are: every system, compiler and number of cores has to draw a style the same. A case that differs leaves its
// picture in build/tests/style-pixels-differences.
//
// The file holds the looks approved on 2026-12-23. It is written again, by running this with DOODLEBOLD_WRITE_STYLE_PIXELS=1, only for a
// change to a style's looks that was agreed to after seeing a picture; the run leaves a picture of every case in the folder above.

namespace {

constexpr QSize kCanvas(192, 128);  // three tiles by two
const QColor kPaper(200, 196, 180);
const QString kChecksums = QStringLiteral(DOODLEBOLD_FIXTURE_DIR "/style-pixels/checksums.txt");
const QString kPictures = QStringLiteral(DOODLEBOLD_STYLE_PIXELS_OUT);

// Paint with what the styles tell apart: a disc with an antialiased edge and a thin gap in it, half-transparent paint beside it, and a
// soft end. It lies over the corners of the tiles. Made into the layer's own pixels here, not by Qt, whose versions may round otherwise.
TiledImage paint() {
    constexpr QPoint kMiddle(66, 62);
    constexpr float kRadius = 27.3f;
    constexpr QRect kGap(52, 40, 3, 30), kHalfSolid(92, 46, 34, 36);
    constexpr int kSoftEnd = 14;  // px over which the half-solid paint fades to nothing at its right
    TiledImage out(kCanvas);
    for (int y = 0; y < kCanvas.height(); ++y)
        for (int x = 0; x < kCanvas.width(); ++x) {
            const int dx = x - kMiddle.x(), dy = y - kMiddle.y();
            const float inside = std::clamp(kRadius + 0.5f - std::sqrt(static_cast<float>(dx * dx + dy * dy)), 0.0f, 1.0f);
            int alpha = kGap.contains(x, y) ? 0 : static_cast<int>(inside * 255.0f);
            if (kHalfSolid.contains(x, y))
                alpha = std::max(alpha, 128);
            else if (const int past = x - kHalfSolid.right();
                     past > 0 && past < kSoftEnd && y >= kHalfSolid.top() && y <= kHalfSolid.bottom())
                alpha = 128 * (kSoftEnd - past) / kSoftEnd;
            out.fill(QRect(x, y, 1, 1), QColor(200, 90, 40, alpha));
        }
    return out;
}

QImage dots() {
    QImage out(5, 7, QImage::Format_ARGB32);
    for (int y = 0; y < out.height(); ++y)
        for (int x = 0; x < out.width(); ++x)
            out.setPixel(x, y, (x + y) % 3 ? 0xff30a060 : 0x80ffff20);
    return out;
}

// All seven switched off, at their start values, but for the pattern, which has none.
LayerStyles startValues() {
    LayerStyles s;
    s.pattern.picture = PatternPicture::make(QStringLiteral("dots"), dots());
    return s;
}

LayerStyles everyStyle() {
    LayerStyles s = startValues();
    s.dropShadow.on = s.outerGlow.on = s.pattern.on = s.innerGlow.on = s.innerShadow.on = s.stroke.on = s.bevel.on = true;
    return s;
}

struct Case {
    std::string name;
    LayerStack stack;
    int level = 0;  // drawn 2^level times smaller
};

LayerNode painted(LayerStack& stack, const LayerStyles& styles) {
    LayerNode n = stack.makeRaster(QStringLiteral("painted"));
    static const TiledImage shared = paint();
    n.pixels = shared;
    n.props.styles = styles;
    return n;
}

Case onePainted(const std::string& name, const LayerStyles& styles, int level = 0) {
    Case c{name, LayerStack(kCanvas), level};
    c.stack.insert(painted(c.stack, styles), kNoLayer, -1);
    return c;
}

LayerProps& onlyLayer(Case& c) {
    return c.stack.root().children.front().props;
}

using Change = std::function<void(LayerStyles&)>;

// The start values, changed.
std::vector<std::pair<std::string, Change>> singleStyles() {
    using S = LayerStyles;
    std::vector<std::pair<std::string, Change>> out = {
        {"drop-shadow", [](S& s) { s.dropShadow.on = true; }},
        {"outer-glow", [](S& s) { s.outerGlow.on = true; }},
        {"pattern", [](S& s) { s.pattern.on = true; }},
        {"inner-glow", [](S& s) { s.innerGlow.on = true; }},
        {"inner-shadow", [](S& s) { s.innerShadow.on = true; }},
        {"stroke-outside", [](S& s) { s.stroke.on = true; }},
        {"stroke-inside", [](S& s) { s.stroke.on = true, s.stroke.position = S::StrokePosition::Inside; }},
        {"stroke-center", [](S& s) { s.stroke.on = true, s.stroke.position = S::StrokePosition::Center; }},
        // The settings that take a path of their own.
        {"drop-shadow-spread", [](S& s) { s.dropShadow.on = true, s.dropShadow.spread = 45; }},
        {"inner-shadow-choke", [](S& s) { s.innerShadow.on = true, s.innerShadow.spread = 45; }},
        {"inner-glow-center", [](S& s) { s.innerGlow.on = true, s.innerGlow.source = S::GlowSource::Center; }},
        {"pattern-smaller-moved", [](S& s) { s.pattern.on = true, s.pattern.scale = 60, s.pattern.offset = {-7, 3}; }},
        {"pattern-larger", [](S& s) { s.pattern.on = true, s.pattern.scale = 230; }},
        {"bevel-down-softened", [](S& s) { s.bevel.on = s.bevel.down = true, s.bevel.soften = 5, s.bevel.depth = 260; }},
        // Modes outside the three that are laid by loops of their own (StyleRender.cpp, Quick).
        {"drop-shadow-overlay", [](S& s) { s.dropShadow.on = true, s.dropShadow.paint.mode = BlendMode::Overlay; }},
        {"outer-glow-color-dodge", [](S& s) { s.outerGlow.on = true, s.outerGlow.paint.mode = BlendMode::ColorDodge; }},
        {"inner-glow-soft-light", [](S& s) { s.innerGlow.on = true, s.innerGlow.paint.mode = BlendMode::SoftLight; }},
        {"stroke-inside-difference",
         [](S& s) { s.stroke.on = true, s.stroke.position = S::StrokePosition::Inside, s.stroke.paint.mode = BlendMode::Difference; }},
        {"pattern-luminosity", [](S& s) { s.pattern.on = true, s.pattern.mode = BlendMode::Luminosity; }},
    };
    const std::pair<const char*, S::BevelStyle> kinds[] = {{"outer", S::BevelStyle::Outer},
                                                           {"inner", S::BevelStyle::Inner},
                                                           {"emboss", S::BevelStyle::Emboss},
                                                           {"pillow-emboss", S::BevelStyle::PillowEmboss},
                                                           {"stroke-emboss", S::BevelStyle::StrokeEmboss}};
    const std::pair<const char*, S::BevelTechnique> techniques[] = {{"smooth", S::BevelTechnique::Smooth},
                                                                    {"chisel-hard", S::BevelTechnique::ChiselHard},
                                                                    {"chisel-soft", S::BevelTechnique::ChiselSoft}};
    for (const auto& [kindName, kind] : kinds)
        for (const auto& [techniqueName, technique] : techniques)
            out.emplace_back(std::string("bevel-") + kindName + '-' + techniqueName, [kind = kind, technique = technique](S& s) {
                s.bevel.on = true, s.bevel.style = kind, s.bevel.technique = technique;
                if (kind == S::BevelStyle::StrokeEmboss)  // it shades a stroke, here one wide enough to hold the slopes
                    s.stroke.on = true, s.stroke.position = S::StrokePosition::Center, s.stroke.size = 10;
            });
    return out;
}

// All seven on layers of each sort.
std::vector<Case> layerCases() {
    std::vector<Case> out = {onePainted("all-seven", everyStyle())};
    Case multiplied = onePainted("all-seven-in-a-multiply-layer", everyStyle());
    onlyLayer(multiplied).mode = BlendMode::Multiply;
    onlyLayer(multiplied).opacity = 70;
    out.push_back(std::move(multiplied));

    Case masked = onePainted("all-seven-masked", everyStyle());
    masked.stack.root().children.front().mask = selection::marquee(kCanvas, QPoint(0, 0), QPoint(kCanvas.width() - 1, 70));
    out.push_back(std::move(masked));

    // A layer clipped to one with styles, and one with styles of its own.
    for (const bool ownStyles : {false, true}) {
        Case clipped = onePainted(ownStyles ? "clipped-with-styles" : "clipped-to-styles", ownStyles ? LayerStyles() : everyStyle());
        LayerNode n = clipped.stack.makeRaster(QStringLiteral("clipped"));
        n.pixels.fill(QRect(60, 50, 50, 24), QColor(40, 60, 200));
        n.props.clipping = true;
        if (ownStyles)
            n.props.styles = everyStyle();
        clipped.stack.insert(std::move(n), kNoLayer, -1);
        out.push_back(std::move(clipped));
    }

    Case folder{"all-seven-on-a-folder", LayerStack(kCanvas)};
    LayerNode f = folder.stack.makeFolder(QStringLiteral("folder"));
    f.props.styles = everyStyle();
    const LayerId id = folder.stack.insert(std::move(f), kNoLayer, -1);
    folder.stack.insert(painted(folder.stack, {}), id, -1);
    LayerNode beside = folder.stack.makeRaster(QStringLiteral("beside"));
    beside.pixels.fill(QRect(40, 76, 80, 18), QColor(40, 60, 200));
    folder.stack.insert(std::move(beside), id, -1);
    out.push_back(std::move(folder));
    return out;
}

std::vector<Case> cases() {
    std::vector<Case> out;
    for (const auto& [name, change] : singleStyles()) {
        LayerStyles s = startValues();
        change(s);
        out.push_back(onePainted(name, s));
        out.push_back(onePainted("half-size/" + name, s, 1));
    }
    for (Case& c : layerCases()) {
        Case half = c;
        half.name = "half-size/" + c.name;
        half.level = 1;
        out.push_back(std::move(c));
        out.push_back(std::move(half));
    }
    return out;
}

struct Drawn {
    QByteArray checksum;
    QImage picture;
};

// Full size as merged over the paper, at the full 16 bits; smaller, as the canvas shows it, for that is all such a picture is for.
Drawn draw(const Case& c) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (c.level == 0) {
        const TiledImage flat = Compositor::flattenOverPaper(c.stack, kPaper);
        for (int y = 0; y < kCanvas.height(); ++y)
            for (int x = 0; x < kCanvas.width(); ++x) {
                const std::array<Channel, 4> p = flat.pixel(x, y);
                hash.addData(QByteArrayView(reinterpret_cast<const char*>(p.data()), sizeof p));
            }
        return {hash.result().toHex(), flat.toImage()};
    }
    std::vector<QPoint> tiles;
    for (int y = 0; y * Tile::kSize < kCanvas.height(); ++y)
        for (int x = 0; x * Tile::kSize < kCanvas.width(); ++x)
            tiles.emplace_back(x, y);
    QImage out(kCanvas.width() >> c.level, kCanvas.height() >> c.level, QImage::Format_RGBA8888_Premultiplied);
    Compositor::renderDisplayTilesReduced(c.stack, tiles, CanvasBackground::fromPaper(kPaper), c.level, &out);
    for (int y = 0; y < out.height(); ++y)
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(out.constScanLine(y)), qsizetype{4} * out.width()));
    return {hash.result().toHex(), out};
}

void keepPicture(const std::string& name, const QImage& picture) {
    const QString path = QStringLiteral("%1/%2.png").arg(kPictures, QString::fromStdString(name));
    ASSERT_TRUE(QFileInfo(path).dir().mkpath(QStringLiteral(".")) && picture.save(path)) << qPrintable(path);
}

std::map<std::string, QByteArray> kept() {
    std::map<std::string, QByteArray> out;
    QFile file(kChecksums);
    if (file.open(QIODevice::ReadOnly))
        for (const QByteArray& line : file.readAll().split('\n'))
            if (const qsizetype space = line.indexOf(' '); space > 0)
                out[line.left(space).toStdString()] = line.mid(space + 1).trimmed();
    return out;
}

void writeChecksums() {
    QByteArray lines;
    for (const Case& c : cases()) {
        const Drawn drawn = draw(c);
        lines += QByteArray::fromStdString(c.name) + ' ' + drawn.checksum + '\n';
        keepPicture(c.name, drawn.picture);
    }
    QFile file(kChecksums);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly) && file.write(lines) == lines.size()) << qPrintable(kChecksums);
}

}

TEST(StylePixels, SameAsTheSavedOnes) {
    if (qEnvironmentVariableIsSet("DOODLEBOLD_WRITE_STYLE_PIXELS")) {
        writeChecksums();
        GTEST_SKIP() << "wrote " << qPrintable(kChecksums);
    }
    std::map<std::string, QByteArray> saved = kept();
    for (const Case& c : cases()) {
        const Drawn drawn = draw(c);
        const auto found = saved.extract(c.name);
        if (found && found.mapped() == drawn.checksum)
            continue;
        ADD_FAILURE() << c.name << (found ? " is drawn differently: " : " has no saved checksum: ") << drawn.checksum.constData();
        keepPicture(c.name, drawn.picture);
    }
    for (const auto& [name, checksum] : saved)
        ADD_FAILURE() << name << " is saved, but there is no such case";
}

// The shared workers, busy with a job, leave what it draws to its own thread: one core's way of drawing.
TEST(StylePixels, OneThreadDrawsTheSame) {
    std::map<std::string, QByteArray> alone;
    const auto drawAll = [&] {
        for (const Case& c : cases())
            alone[c.name] = draw(c).checksum;
    };
    WorkerPool::shared().run(2, [&](int i) {
        if (i == 0)
            drawAll();
    });
    for (const Case& c : cases())
        EXPECT_EQ(alone[c.name], draw(c).checksum) << c.name;
}

// Were two the same, one of them would be drawing without what it is named for.
TEST(StylePixels, NoTwoCasesAreAlike) {
    std::map<QByteArray, std::string> seen = {{draw(onePainted("no styles", {})).checksum, "no styles"},
                                              {draw(onePainted("no styles, half size", {}, 1)).checksum, "no styles, half size"}};
    for (const Case& c : cases()) {
        const auto [at, isNew] = seen.emplace(draw(c).checksum, c.name);
        EXPECT_TRUE(isNew) << c.name << " looks like " << at->second;
    }
}

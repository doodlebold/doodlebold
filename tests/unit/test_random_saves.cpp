#include "CompositeTestSupport.h"

#include <QBuffer>
#include <QStringList>

#include <algorithm>
#include <functional>
#include <random>

// Commands in any order, on canvases with several tracks: whatever they leave, the canvas saves, backs up and opens again. A state the
// reader gives back unlike the one written fails every save from then on, and a painter can't save the drawing any more. The composites'
// own commands are tested the same way in test_composites.cpp (AnyOrderLeavesTheCanvasWhole).
using namespace doodlebold;
using namespace doodlebold::testing;

namespace {

const QSize kCanvas(40, 40);
constexpr int kMostTracks = 5;

// One canvas, and what its next command may use. Only the engine's own numbers are used, no distribution's, and each is drawn in a
// statement of its own: a seed is then the same canvas with every compiler and standard library.
struct Play {
    // Two tracks of different lengths, the longer with a layer over the one in use: what most of the faults found needed first.
    explicit Play(unsigned seed) : rng(seed) {
        const LayerId lower = doc.currentLayerId();
        (void)doc.addLayer();
        doc.setCurrentLayer(lower);
        (void)doc.setFrameHold(0, 4);
        (void)doc.addTrack();
    }

    void draw() {
        track = below(doc.animation().trackCount());
        toTrack = below(doc.animation().trackCount());
        frame = below(4);  // often one the track doesn't have, or the last
        toFrame = below(4);
        beat = below(9);  // often past a track's end, or every one's
        hold = 1 + below(4);
        on = below(2) == 1;
        layer = anyLayer();
        otherLayer = anyLayer();
        parent = below(2) ? kNoLayer : anyLayer();
        index = below(3);
        size.setWidth(20 + below(40));
        size.setHeight(20 + below(40));
        area.moveLeft(below(28));
        area.moveTop(below(28));
        noise = static_cast<unsigned>(rng());
    }

    int below(int n) { return static_cast<int>(rng() % static_cast<unsigned>(std::max(1, n))); }
    // The current layer, or any in the stack.
    LayerId anyLayer() {
        std::vector<LayerId> ids;
        doc.layers().forEach([&](const LayerNode& n) { ids.push_back(n.props.id); });
        return ids.empty() || below(3) == 0 ? doc.currentLayerId() : ids[std::size_t(below(int(ids.size())))];
    }

    std::mt19937 rng;
    Document doc{kCanvas, Qt::white};
    animation_ops::CopiedFrames frames;
    ClipboardImage picture;

    int track = 0, toTrack = 0, frame = 0, toFrame = 0, beat = 0, hold = 1, index = 0;
    bool on = false;
    LayerId layer, otherLayer, parent;
    QSize size;
    QRect area{0, 0, 12, 12};
    unsigned noise = 0;
};

void paint(Play& p) {
    if (p.doc.paintTarget(p.doc.currentLayerId()).ok())
        stroke(p.doc, p.noise, p.area);
}

// A folder in a folder, with a painted layer, copied from a canvas of another size.
ClipboardImage foldersFromElsewhere() {
    Document from(QSize(64, 64), Qt::white);
    const LayerId painted = from.currentLayerId();
    stroke(from, 1);
    const LayerId outer = from.addFolder().value();
    const LayerId inner = from.addFolder().value();
    (void)from.moveLayer(inner, outer, 0);
    (void)from.moveLayer(painted, inner, 0);
    return from.copyLayers({outer}).value();
}

struct Command {
    const char* name;
    int weight;  // how often it comes, against the others'
    std::function<void(Play&)> run;
};

// Refusals are left as they come: a refused command must leave a canvas that saves too.
const std::vector<Command>& commands() {
    static const std::vector<Command> all{
        {"New Frame", 3, [](Play& p) { (void)p.doc.newFrame(); }},
        {"New Track", 2,
         [](Play& p) {
             if (p.doc.animation().trackCount() < kMostTracks)
                 (void)p.doc.addTrack();
         }},
        {"Duplicate Track", 1,
         [](Play& p) {
             if (p.doc.animation().trackCount() < kMostTracks)
                 (void)p.doc.duplicateTrack(p.track);
         }},
        {"Delete Track", 1, [](Play& p) { (void)p.doc.deleteTrack(p.track); }},
        {"Move Track", 1, [](Play& p) { (void)p.doc.moveTrack(p.track, p.toTrack); }},
        {"Colour a track", 1,
         [](Play& p) { (void)(p.on ? p.doc.setTrackColour(p.track, QRgb(p.beat * 0x10305)) : p.doc.setTrackLabel(p.track, p.track)); }},
        {"Clear Track", 1, [](Play& p) { (void)p.doc.clearTrack(p.track); }},
        {"Lock or unlock a track", 1, [](Play& p) { (void)p.doc.setTrackLocked(p.track, p.on); }},
        {"Hide or show a track", 3, [](Play& p) { (void)p.doc.setTrackHidden(p.track, p.on); }},
        {"Go to a cell", 5, [](Play& p) { (void)p.doc.goToCell(p.track, p.frame); }},
        {"Go to a beat", 6, [](Play& p) { (void)p.doc.goToBeat(p.beat); }},
        {"Hold", 1, [](Play& p) { (void)p.doc.setFrameHold(p.frame, p.hold); }},
        {"Hold Always", 1, [](Play& p) { (void)p.doc.setHoldAlways(p.frame, p.on); }},
        {"Duplicate Frames", 1, [](Play& p) { (void)p.doc.duplicateFrames({p.frame, p.toFrame}); }},
        {"Delete Frames", 1, [](Play& p) { (void)p.doc.deleteFrames({p.frame}); }},
        {"Move Frames", 1, [](Play& p) { (void)p.doc.moveFrames({p.frame}, p.toFrame); }},
        {"Clear Frames", 4, [](Play& p) { (void)p.doc.clearFrames({p.frame}); }},
        {"Copy Frames", 1, [](Play& p) { p.frames = animation_ops::copiedFrames(p.doc.state(), {p.frame, p.toFrame}); }},
        {"Paste Frames", 1, [](Play& p) { (void)p.doc.pasteFrames(p.frames, p.frame); }},
        {"Keep Only This Frame", 1, [](Play& p) { (void)p.doc.keepOnlyCurrentFrame(); }},
        {"Choose a layer", 5, [](Play& p) { p.doc.setCurrentLayer(p.layer); }},
        {"New Layer", 3, [](Play& p) { (void)p.doc.addLayer(); }},
        {"New Layer Folder", 1, [](Play& p) { (void)p.doc.addFolder(); }},
        {"New Text Layer", 4, [](Play& p) { (void)p.doc.addTextLayer({}); }},
        {"Import Layer", 1, [](Play& p) { (void)p.doc.addImageLayer(TiledImage(p.doc.size()), QStringLiteral("in")); }},
        {"Duplicate Layer", 1, [](Play& p) { (void)p.doc.duplicateLayer(p.layer); }},
        {"Delete Layer", 1, [](Play& p) { (void)p.doc.deleteLayer(p.layer); }},
        {"Merge Down", 1, [](Play& p) { (void)p.doc.mergeDown(p.layer); }},
        {"Merge Layers", 1, [](Play& p) { (void)p.doc.mergeLayers({p.layer, p.otherLayer}); }},
        {"Merge Visible Layers", 1, [](Play& p) { (void)p.doc.mergeVisible(); }},
        {"Flatten Image", 1, [](Play& p) { (void)p.doc.flattenImage(); }},
        {"Move a layer", 1, [](Play& p) { (void)p.doc.moveLayer(p.layer, p.parent, p.index); }},
        {"Move layers", 1, [](Play& p) { (void)p.doc.moveLayers({p.layer, p.otherLayer}, p.parent, p.index); }},
        {"Raise", 1, [](Play& p) { (void)p.doc.raiseLayer(p.layer); }},
        {"Lower", 1, [](Play& p) { (void)p.doc.lowerLayer(p.layer); }},
        {"To Front", 1, [](Play& p) { (void)p.doc.layerToFront(p.layer); }},
        {"To Back", 1, [](Play& p) { (void)p.doc.layerToBack(p.layer); }},
        {"New Layer Mask", 1, [](Play& p) { (void)p.doc.addLayerMask(p.layer); }},
        {"Delete Layer Mask", 1, [](Play& p) { (void)p.doc.deleteLayerMask(p.layer); }},
        {"Rasterize", 1, [](Play& p) { (void)p.doc.rasterizeLayer(p.layer); }},
        {"Fill", 1, [](Play& p) { (void)p.doc.fillLayer(p.layer, QColor(200, 9, 200)); }},
        {"Clear Layer", 1, [](Play& p) { (void)p.doc.clearLayer(p.layer); }},
        {"Select All", 1, [](Play& p) { (void)p.doc.selectAll(); }},
        {"Deselect", 1, [](Play& p) { (void)p.doc.deselect(); }},
        {"Copy", 1,
         [](Play& p) {
             if (const auto c = p.doc.copy(p.layer))
                 p.picture = c.value();
         }},
        {"Paste", 1, [](Play& p) { (void)p.doc.paste(p.picture); }},
        {"Copy layers", 1,
         [](Play& p) {
             if (const auto c = p.doc.copyLayers({p.layer, p.otherLayer}))
                 p.picture = c.value();
         }},
        {"Paste folders from elsewhere", 1,
         [](Play& p) {
             static const ClipboardImage folders = foldersFromElsewhere();
             (void)p.doc.pasteLayers(folders);
         }},
        {"Rotate Canvas", 1, [](Play& p) { (void)p.doc.rotateCanvas(true); }},
        {"Flip Canvas", 1, [](Play& p) { (void)p.doc.reverseCanvas(true); }},
        {"Canvas Size", 1, [](Play& p) { (void)p.doc.resizeCanvas(p.size, Qt::AlignCenter); }},
        {"Undo", 2, [](Play& p) { (void)p.doc.undo(); }},
        {"Redo", 1, [](Play& p) { (void)p.doc.redo(); }},
        {"Paint", 4, paint},
    };
    return all;
}

const Command& anyCommand(Play& p) {
    static const int total = [] {
        int sum = 0;
        for (const Command& c : commands())
            sum += c.weight;
        return sum;
    }();
    int at = p.below(total);
    for (const Command& c : commands())
        if ((at -= c.weight) < 0)
            return c;
    return commands().back();
}

void expectOpensAgain(const DocumentContent& content) {
    QBuffer file;
    file.open(QIODevice::ReadWrite);
    ASSERT_TRUE(DoodleFormat().write(content, file, {}));
    file.seek(0);
    const auto opened = DoodleFormat().read(file);
    ASSERT_TRUE(opened) << qPrintable(opened.error().describe());
    expectSavesSafely(opened.value().content);
}

}

TEST(RandomSaves, AnyCommandsLeaveASavable) {
    // Canvases enough that each of the four faults found this way (a lower layer in use, a cleared text layer, Keep Only This Frame past
    // the end, folders pasted from another size), put back alone, fails 3 to 11 of them; few enough to take about 2 seconds.
    constexpr unsigned kCanvases = 60;
    constexpr int kCommands = 40, kSavedEvery = 4;
    for (unsigned seed = 1; seed <= kCanvases; ++seed) {
        const Store frames(seed % 2 == 1);  // with a frame store, as the program has, and without
        Play play(seed);
        QStringList done;
        for (int i = 1; i <= kCommands; ++i) {
            const Command& command = anyCommand(play);
            done << QLatin1String(command.name);
            play.draw();
            command.run(play);
            if (i % kSavedEvery == 0)
                expectSavesSafely(play.doc.content());
            if (i == kCommands)
                expectOpensAgain(play.doc.content());
            if (::testing::Test::HasFailure())
                FAIL() << "canvas " << seed << ", after " << qPrintable(done.join(QStringLiteral(", ")));
        }
    }
}

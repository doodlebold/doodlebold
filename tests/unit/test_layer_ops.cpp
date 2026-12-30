#include "core/document/Document.h"
#include "core/document/LayerOps.h"
#include "core/layers/Compositor.h"
#include "core/selection/SelectionOps.h"

#include <gtest/gtest.h>

#include <functional>

using namespace doodlebold;

namespace {

DocumentState makeState(int layers = 1) {
    DocumentState s;
    s.layers = LayerStack(QSize(64, 64));
    for (int i = 0; i < layers; ++i)
        s.current = s.layers.insert(s.layers.makeRaster(s.layers.nextLayerName()), kNoLayer, -1);
    return s;
}

}

TEST(LayerOps, AddGoesAboveCurrent) {
    DocumentState s = makeState();
    const LayerId f = layer_ops::addFolder(s).value();
    const LayerId inner = s.layers.insert(s.layers.makeRaster(QStringLiteral("inner")), f, -1);
    s.current = inner;
    const LayerId added = layer_ops::addLayer(s).value();
    EXPECT_EQ(s.layers.parentOf(added)->props.id, f);
    EXPECT_EQ(s.layers.indexOf(added), s.layers.indexOf(inner) + 1);
    EXPECT_EQ(s.current, added);
}

TEST(LayerOps, FoldersNestTenLevelsDeep) {
    DocumentState s = makeState();
    LayerId parent = kNoLayer;
    for (int i = 0; i < 9; ++i)
        parent = s.layers.insert(s.layers.makeFolder(QStringLiteral("f")), parent, -1);
    s.current = s.layers.insert(s.layers.makeRaster(QStringLiteral("inner")), parent, -1);
    const auto tenth = layer_ops::addFolder(s);
    ASSERT_TRUE(tenth.ok()) << "the tenth level";
    s.current = s.layers.insert(s.layers.makeRaster(QStringLiteral("in the tenth")), tenth.value(), -1);
    const int before = s.layers.layerCount();
    const auto eleventh = layer_ops::addFolder(s);
    ASSERT_FALSE(eleventh.ok());
    EXPECT_EQ(eleventh.error(), EditError::FoldersTooDeep);
    EXPECT_EQ(s.layers.layerCount(), before);
    EXPECT_TRUE(layer_ops::addLayer(s).ok()) << "layers still go into the tenth folder";
}

TEST(LayerOps, MoveCountsInnerFolders) {
    DocumentState s = makeState();
    LayerId deep = kNoLayer;
    for (int i = 0; i < 8; ++i)
        deep = s.layers.insert(s.layers.makeFolder(QStringLiteral("f")), deep, -1);
    const LayerId outer = s.layers.insert(s.layers.makeFolder(QStringLiteral("outer")), kNoLayer, -1);
    const LayerId inner = s.layers.insert(s.layers.makeFolder(QStringLiteral("inner")), outer, -1);
    EXPECT_TRUE(layer_ops::move(s, inner, deep, 0).ok()) << "inner becomes the ninth level";
    EXPECT_TRUE(layer_ops::move(s, inner, outer, 0).ok()) << "and back";
    EXPECT_TRUE(layer_ops::move(s, outer, deep, 0).ok()) << "outer and inner become the ninth and tenth levels";
    EXPECT_TRUE(layer_ops::move(s, outer, kNoLayer, -1).ok()) << "and back";
    const LayerId innermost = s.layers.insert(s.layers.makeFolder(QStringLiteral("innermost")), inner, -1);
    const auto tooDeep = layer_ops::move(s, outer, deep, 0);
    ASSERT_FALSE(tooDeep.ok());
    EXPECT_EQ(tooDeep.error(), EditError::FoldersTooDeep);
    EXPECT_EQ(s.layers.parentOf(outer), &s.layers.root()) << "it stays where it was";
    EXPECT_EQ(s.layers.parentOf(innermost)->props.id, inner);
    EXPECT_EQ(layer_ops::move(s, outer, innermost, 0).error(), EditError::InvalidMove) << "into itself is still another refusal";
}

// The layer panel's drag and drop moves through moveLayers: folders nested past ten levels make a file that won't open.
TEST(LayerOps, MoveSeveralCountsFolders) {
    DocumentState s = makeState();
    LayerId deep = kNoLayer;
    for (int i = 0; i < 9; ++i)
        deep = s.layers.insert(s.layers.makeFolder(QStringLiteral("f")), deep, -1);
    const LayerId outer = s.layers.insert(s.layers.makeFolder(QStringLiteral("outer")), kNoLayer, -1);
    const LayerId inner = s.layers.insert(s.layers.makeFolder(QStringLiteral("inner")), outer, -1);
    const LayerId loose = s.layers.insert(s.layers.makeRaster(QStringLiteral("loose")), kNoLayer, -1);
    const auto tooDeep = layer_ops::moveLayers(s, {outer, loose}, deep, 0);
    ASSERT_FALSE(tooDeep.ok());
    EXPECT_EQ(tooDeep.error(), EditError::FoldersTooDeep);
    EXPECT_EQ(s.layers.parentOf(outer), &s.layers.root()) << "nothing moved";
    EXPECT_EQ(s.layers.parentOf(loose), &s.layers.root());
    EXPECT_EQ(s.layers.parentOf(inner)->props.id, outer);
    EXPECT_TRUE(layer_ops::moveLayers(s, {inner, loose}, deep, 0).ok()) << "one folder still fits as the tenth level";
}

TEST(LayerOps, DuplicateSharesPixels) {
    DocumentState s = makeState();
    const LayerId f = layer_ops::addFolder(s).value();
    const LayerId child = s.layers.insert(s.layers.makeRaster(QStringLiteral("c")), f, -1);
    s.layers.find(child)->pixels.fill(Qt::red);
    const LayerId copy = layer_ops::duplicate(s, f).value();
    ASSERT_NE(copy, f);
    const LayerNode* c = s.layers.find(copy);
    ASSERT_EQ(c->children.size(), 1u);
    EXPECT_NE(c->children[0].props.id, child);
    EXPECT_EQ(c->children[0].pixels.tileShared(0, 0), s.layers.find(child)->pixels.tileShared(0, 0));
}

TEST(LayerOps, RemoveSelectsLayerBelowAndKeepsOne) {
    DocumentState s = makeState(3);
    const auto order = s.layers.displayOrder();
    const LayerId top = order[0]->props.id, middle = order[1]->props.id;
    ASSERT_TRUE(layer_ops::remove(s, top));
    EXPECT_EQ(s.current, middle);
    DocumentState single = makeState(1);
    EXPECT_EQ(layer_ops::remove(single, single.current).error(), EditError::LastLayer);
}

TEST(LayerOps, MergeDownErrors) {
    DocumentState s = makeState(1);
    EXPECT_EQ(layer_ops::mergeDown(s, s.current).error(), EditError::NothingBelow);
    EXPECT_EQ(layer_ops::mergeDown(s, LayerId(999)).error(), EditError::NoSuchLayer);
    const LayerId bottom = s.current;
    const LayerId top = layer_ops::addLayer(s).value();
    s.layers.find(bottom)->props.locked = true;
    EXPECT_EQ(layer_ops::mergeDown(s, top).error(), EditError::LayerLocked);
}

TEST(LayerOps, MergeDownKeepsLower) {
    DocumentState s = makeState(1);
    const LayerId bottom = s.current;
    s.layers.find(bottom)->pixels.fill(QRect(0, 0, 32, 64), QColor(0, 0, 255));
    s.layers.find(bottom)->props.opacity = 70;
    const LayerId top = layer_ops::addLayer(s).value();
    s.layers.find(top)->pixels.fill(QColor(255, 0, 0));
    s.layers.find(top)->props.clipping = true;
    ASSERT_TRUE(layer_ops::mergeDown(s, top));
    const LayerNode* merged = s.layers.find(bottom);
    EXPECT_EQ(merged->props.opacity, 70);
    EXPECT_EQ(toUnorm8(merged->pixels.pixel(10, 10))[0], 255);
    EXPECT_EQ(toUnorm8(merged->pixels.pixel(50, 10))[3], 0);
}

TEST(LayerOps, MovesAndOrderHelpers) {
    DocumentState s = makeState(3);
    const LayerId bottom = s.layers.root().children[0].props.id;
    EXPECT_EQ(layer_ops::lower(s, bottom).error(), EditError::NoChange);
    ASSERT_TRUE(layer_ops::toFront(s, bottom));
    EXPECT_EQ(s.layers.indexOf(bottom), 2);
    ASSERT_TRUE(layer_ops::lower(s, bottom));
    EXPECT_EQ(s.layers.indexOf(bottom), 1);
    const LayerId f = layer_ops::addFolder(s).value();
    EXPECT_EQ(layer_ops::move(s, f, f, 0).error(), EditError::InvalidMove);
}

TEST(LayerOps, SetPropsNormalises) {
    DocumentState s = makeState();
    LayerProps p = s.layers.find(s.current)->props;
    EXPECT_EQ(layer_ops::setProps(s, s.current, p).error(), EditError::NoChange);
    p.opacity = 140;
    p.mode = BlendMode::PassThrough;
    EXPECT_EQ(layer_ops::setProps(s, s.current, p).error(), EditError::NoChange);
    p.opacity = -5;
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p));
    EXPECT_EQ(s.layers.find(s.current)->props.opacity, 0);
    EXPECT_EQ(s.layers.find(s.current)->props.mode, BlendMode::Normal);
}

// Layer names are at most 25 characters (kMaxLayerNameLength): a rename cuts a longer one, and Duplicate cuts the source's name so
// "<name> copy" stays within 25. A name saved longer, as from a file, stays while other properties change.
TEST(LayerOps, LayerNamesKeepToTwentyFive) {
    DocumentState s = makeState();
    LayerProps p = s.layers.find(s.current)->props;
    p.name = QStringLiteral("Background sketch for page twelve");
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p));
    EXPECT_EQ(s.layers.find(s.current)->props.name, QStringLiteral("Background sketch for pag"));
    const LayerId copy = layer_ops::duplicate(s, s.current).value();
    EXPECT_EQ(s.layers.find(copy)->props.name, QStringLiteral("Background sketch fo copy"));

    p = s.layers.find(s.current)->props;
    p.name = QStringLiteral("Inks");
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p));
    EXPECT_EQ(s.layers.find(layer_ops::duplicate(s, s.current).value())->props.name, QStringLiteral("Inks copy"));

    const QString saved = QStringLiteral("A layer name read from a PSD file");
    s.layers.find(s.current)->props.name = saved;
    p = s.layers.find(s.current)->props;
    p.opacity = 50;
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p));
    EXPECT_EQ(s.layers.find(s.current)->props.name, saved);
    EXPECT_EQ(s.layers.find(layer_ops::duplicate(s, s.current).value())->props.name, QStringLiteral("A layer name read fr copy"));
}

// The limit counts characters as the eye sees them: an emoji is one, and a cut never leaves half of one.
TEST(LayerOps, EmojiNamesCountByCharacter) {
    const QString smile = QStringLiteral("\U0001F600");
    const QString suffix = QStringLiteral(" copy");
    DocumentState s = makeState();
    LayerProps p = s.layers.find(s.current)->props;
    p.name = smile.repeated(2 * kMaxLayerNameLength);
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p));
    EXPECT_EQ(s.layers.find(s.current)->props.name, smile.repeated(kMaxLayerNameLength));
    const LayerId copy = layer_ops::duplicate(s, s.current).value();
    EXPECT_EQ(s.layers.find(copy)->props.name, smile.repeated(kMaxLayerNameLength - int(suffix.size())) + suffix);

    p = s.layers.find(s.current)->props;
    p.name = QStringLiteral("x").repeated(kMaxLayerNameLength - 1) + smile + smile;
    ASSERT_TRUE(layer_ops::setProps(s, s.current, p));
    EXPECT_EQ(s.layers.find(s.current)->props.name, QStringLiteral("x").repeated(kMaxLayerNameLength - 1) + smile);
}

TEST(LayerOps, FillRespectsPreserveOpacityAndLocks) {
    DocumentState s = makeState();
    LayerNode* n = s.layers.find(s.current);
    n->pixels.fill(QRect(0, 0, 10, 10), QColor(255, 255, 255, 64));
    n->props.preserveOpacity = true;
    ASSERT_TRUE(layer_ops::fill(s, s.current, QColor(255, 0, 0)));
    EXPECT_EQ(toUnorm8(n->pixels.pixel(5, 5))[3], 64);
    EXPECT_EQ(toUnorm8(n->pixels.pixel(5, 5))[0], 64);
    EXPECT_EQ(toUnorm8(n->pixels.pixel(30, 30))[3], 0);
    n->props.locked = true;
    EXPECT_EQ(layer_ops::fill(s, s.current, Qt::blue).error(), EditError::LayerLocked);
    EXPECT_EQ(layer_ops::clear(s, s.current).error(), EditError::LayerLocked);
}

TEST(LayerOpsSeveralLayers, MergeMatchesMergeDown) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId low = doc.currentLayerId();
    const LayerId mid = doc.addLayer().value();
    const LayerId high = doc.addLayer().value();
    ASSERT_TRUE(doc.fillLayer(low, QColor(200, 0, 0)).ok());
    ASSERT_TRUE(doc.fillLayer(mid, QColor(0, 200, 0)).ok());
    ASSERT_TRUE(doc.fillLayer(high, QColor(0, 0, 200)).ok());
    LayerProps props = doc.layer(high)->props;
    props.opacity = 50;
    ASSERT_TRUE(doc.setLayerProps(high, props).ok());
    props = doc.layer(low)->props;
    props.opacity = 80;
    props.name = QStringLiteral("Base");
    ASSERT_TRUE(doc.setLayerProps(low, props).ok());

    Document stepwise(QSize(32, 32), Qt::white);
    const LayerId sLow = stepwise.currentLayerId();
    const LayerId sMid = stepwise.addLayer().value();
    const LayerId sHigh = stepwise.addLayer().value();
    ASSERT_TRUE(stepwise.fillLayer(sLow, QColor(200, 0, 0)).ok());
    ASSERT_TRUE(stepwise.fillLayer(sMid, QColor(0, 200, 0)).ok());
    ASSERT_TRUE(stepwise.fillLayer(sHigh, QColor(0, 0, 200)).ok());
    props = stepwise.layer(sHigh)->props;
    props.opacity = 50;
    ASSERT_TRUE(stepwise.setLayerProps(sHigh, props).ok());
    ASSERT_TRUE(stepwise.mergeDown(sHigh).ok());
    ASSERT_TRUE(stepwise.mergeDown(sMid).ok());

    const int steps = doc.undoStack()->count();
    const auto merged = doc.mergeLayers({high, low, mid});
    ASSERT_TRUE(merged.ok());
    EXPECT_EQ(merged.value(), low);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.layers().layerCount(), 1);
    const LayerNode* result = doc.layer(low);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->props.name, QStringLiteral("Base"));
    EXPECT_EQ(result->props.opacity, 80);
    EXPECT_EQ(doc.currentLayerId(), low);
    const Tile* ours = result->pixels.tile(0, 0);
    const Tile* theirs = stepwise.layer(sLow)->pixels.tile(0, 0);
    ASSERT_TRUE(ours && theirs);
    EXPECT_EQ(ours->px[0], theirs->px[0]);
    EXPECT_EQ(ours->px[1], theirs->px[1]);
    EXPECT_EQ(ours->px[2], theirs->px[2]);
    EXPECT_EQ(ours->px[3], theirs->px[3]);

    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.layers().layerCount(), 3);
}

TEST(LayerOpsSeveralLayers, MergeTakesFolders) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId low = doc.currentLayerId();
    const LayerId folder = doc.addFolder().value();
    const LayerId inside = doc.addLayer().value();
    ASSERT_TRUE(doc.moveLayer(inside, folder, 0).ok());
    ASSERT_TRUE(doc.fillLayer(inside, QColor(0, 200, 0)).ok());
    const LayerId hidden = doc.addLayer().value();
    ASSERT_TRUE(doc.moveLayer(hidden, kNoLayer, 2).ok());
    ASSERT_TRUE(doc.fillLayer(hidden, QColor(0, 0, 200)).ok());
    LayerProps props = doc.layer(hidden)->props;
    props.visible = false;
    ASSERT_TRUE(doc.setLayerProps(hidden, props).ok());

    ASSERT_TRUE(doc.mergeLayers({folder, inside, hidden}).ok());
    EXPECT_FALSE(doc.layer(inside));
    EXPECT_FALSE(doc.layer(hidden));
    const LayerNode* result = doc.layer(folder);
    ASSERT_TRUE(result);
    EXPECT_FALSE(result->isFolder());
    EXPECT_NE(result->props.mode, BlendMode::PassThrough);
    EXPECT_TRUE(result->children.empty());
    EXPECT_FALSE(result->pixels.isEmpty());
    EXPECT_TRUE(doc.layer(low));
}

TEST(LayerOpsSeveralLayers, MergeRefusesLockedLayersAndNeedsTwo) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId low = doc.currentLayerId();
    const LayerId high = doc.addLayer().value();
    EXPECT_EQ(doc.mergeLayers({high}).error(), EditError::NoChange);
    LayerProps props = doc.layer(low)->props;
    props.locked = true;
    ASSERT_TRUE(doc.setLayerProps(low, props).ok());
    EXPECT_EQ(doc.mergeLayers({low, high}).error(), EditError::LayerLocked);
    EXPECT_EQ(doc.layers().layerCount(), 2);
}

TEST(LayerOpsSeveralLayers, DeleteIsOneStepAndKeepsALayer) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId low = doc.currentLayerId();
    const LayerId mid = doc.addLayer().value();
    const LayerId high = doc.addLayer().value();
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.deleteLayers({high, mid}).ok());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    EXPECT_EQ(doc.layers().layerCount(), 1);
    EXPECT_EQ(doc.currentLayerId(), low);
    ASSERT_TRUE(doc.undo().ok());
    EXPECT_EQ(doc.layers().layerCount(), 3);
    EXPECT_EQ(doc.deleteLayers({low, mid, high}).error(), EditError::LastLayer);
    EXPECT_EQ(doc.layers().layerCount(), 3);
}

TEST(LayerOpsSeveralLayers, ClearDoesWhatItCan) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId open = doc.currentLayerId();
    const LayerId locked = doc.addLayer().value();
    const LayerId folder = doc.addFolder().value();
    ASSERT_TRUE(doc.fillLayer(open, QColor(200, 0, 0)).ok());
    ASSERT_TRUE(doc.fillLayer(locked, QColor(0, 200, 0)).ok());
    LayerProps props = doc.layer(locked)->props;
    props.locked = true;
    ASSERT_TRUE(doc.setLayerProps(locked, props).ok());

    ASSERT_TRUE(doc.clearLayers({open, locked, folder}).ok());
    EXPECT_TRUE(doc.layer(open)->pixels.isEmpty());
    EXPECT_FALSE(doc.layer(locked)->pixels.isEmpty());
    EXPECT_EQ(doc.clearLayers({locked, folder}).error(), EditError::LayerLocked);
    EXPECT_EQ(doc.clearLayers({open}).error(), EditError::NoChange);
}

TEST(LayerOps, NewFolderIsNormal) {
    DocumentState s = makeState();
    const LayerId folder = layer_ops::addFolder(s).value();
    EXPECT_EQ(s.layers.find(folder)->props.mode, BlendMode::Normal);
    LayerProps props = s.layers.find(folder)->props;
    props.mode = BlendMode::PassThrough;
    ASSERT_TRUE(layer_ops::setProps(s, folder, props));
    EXPECT_EQ(s.layers.find(folder)->props.mode, BlendMode::PassThrough);
}

TEST(LayerOps, LastLayerIsKept) {
    DocumentState s = makeState();
    const LayerId layer = s.current;
    layer_ops::addFolder(s).value();
    EXPECT_EQ(layer_ops::remove(s, layer).error(), EditError::LastLayer);
    DocumentState deleteFolder = makeState();
    const LayerId empty = layer_ops::addFolder(deleteFolder).value();
    EXPECT_TRUE(layer_ops::remove(deleteFolder, empty)) << "the folder can go: the layer stays";

    DocumentState inFolder = makeState();
    const LayerId holder = layer_ops::addFolder(inFolder).value();
    const LayerId inner = inFolder.layers.insert(inFolder.layers.makeRaster(QStringLiteral("inner")), holder, -1);
    const LayerId outer = inFolder.layers.root().children.front().props.id;
    ASSERT_TRUE(layer_ops::remove(inFolder, outer)) << "the layer inside the folder still counts";
    DocumentState copy = inFolder;
    EXPECT_TRUE(layer_ops::remove(copy, holder)) << "the canvas's one folder goes, keeping its one layer (LoneFolderDeleteKeepsLayer)";
    EXPECT_EQ(layer_ops::remove(inFolder, inner).error(), EditError::LastLayer);
}

// "if i delete a folder and there is only one layer inside, it should just move the layer up by one if it is the only folder and
// layer in the canvas": the folder goes and its layer stays, at the top level and chosen, in one undo step that undoes whole.
TEST(LayerOps, LoneFolderDeleteKeepsLayer) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId layer = doc.currentLayerId();
    const LayerId folder = doc.addFolder().value();
    ASSERT_TRUE(doc.moveLayer(layer, folder, 0));
    ASSERT_EQ(doc.layers().root().children.size(), 1u);
    const int steps = doc.undoStack()->count();

    ASSERT_TRUE(doc.deleteLayer(folder)) << "not refused for leaving the canvas without a layer";
    EXPECT_EQ(doc.layer(folder), nullptr);
    ASSERT_EQ(doc.layers().root().children.size(), 1u);
    EXPECT_EQ(doc.layers().root().children.front().props.id, layer) << "the layer, up at the top level";
    EXPECT_EQ(doc.currentLayerId(), layer);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1) << "one undo step";

    doc.undoStack()->undo();
    ASSERT_NE(doc.layer(folder), nullptr);
    EXPECT_EQ(doc.layers().parentOf(layer)->props.id, folder) << "undone: the layer back in its folder";
    doc.undoStack()->redo();
    EXPECT_EQ(doc.layer(folder), nullptr);
    EXPECT_EQ(doc.layers().root().children.front().props.id, layer);
}

// "I cannot drag layers into folders": a layer, or a folder, moved into the empty folder just above it keeps its place in the rows from
// top to bottom, and changes only its folder. That is a move, one undo step, not "Nothing to change".
TEST(LayerOps, MoveIntoFolderAboveIt) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId layer = doc.currentLayerId();
    const LayerId folder = doc.addFolder().value();  // above the layer
    const int steps = doc.undoStack()->count();
    ASSERT_TRUE(doc.moveLayers({layer}, folder, 0)) << "a layer into the folder above it";
    EXPECT_EQ(doc.layers().parentOf(layer)->props.id, folder);
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);
    doc.undoStack()->undo();
    EXPECT_EQ(doc.layers().parentOf(layer), &doc.layers().root()) << "undone";

    doc.setCurrentLayer(folder);
    const LayerId upper = doc.addFolder().value();  // above the first folder
    ASSERT_TRUE(doc.moveLayers({folder}, upper, 0)) << "a folder into the folder above it";
    EXPECT_EQ(doc.layers().parentOf(folder)->props.id, upper);
    EXPECT_EQ(doc.moveLayers({folder}, upper, 0).error(), EditError::NoChange) << "already there";
}

// New Layer Folder with several layers chosen: the folder is where the topmost of them was, they keep their order in it whichever was
// chosen first, a chosen folder goes in whole with a chosen layer inside it, and it is all one undo step.
TEST(LayerOps, FolderHoldsTheChosen) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId bottom = doc.currentLayerId();
    const LayerId group = doc.addFolder().value();
    const LayerId inside = doc.addLayer().value();
    ASSERT_TRUE(doc.moveLayers({inside}, group, 0));
    doc.setCurrentLayer(group);
    const LayerId between = doc.addLayer().value();
    const LayerId clipped = doc.addLayer().value();
    LayerProps props = doc.layer(clipped)->props;
    props.clipping = props.locked = true;
    ASSERT_TRUE(doc.setLayerProps(clipped, props));
    const LayerId top = doc.addLayer().value();
    ASSERT_TRUE(doc.addLayerMask(bottom));
    doc.setCurrentLayer(bottom);
    doc.setMaskTarget(true);
    const DocumentState before = doc.state();
    const int steps = doc.undoStack()->count();
    const auto idsIn = [&doc](LayerId folder) {
        std::vector<LayerId> out;
        for (const LayerNode& n : folder ? doc.layer(folder)->children : doc.layers().root().children)
            out.push_back(n.props.id);
        return out;
    };

    const auto made = doc.addFolderHolding({clipped, inside, bottom, group});
    ASSERT_TRUE(made);
    EXPECT_EQ(idsIn(kNoLayer), (std::vector<LayerId>{between, made.value(), top})) << "where the topmost chosen layer was";
    EXPECT_EQ(idsIn(made.value()), (std::vector<LayerId>{bottom, group, clipped})) << "in their order";
    EXPECT_EQ(idsIn(group), std::vector<LayerId>{inside}) << "a layer in a chosen folder stays in it";
    EXPECT_EQ(doc.layer(clipped)->props, props) << "clipped and locked, as a drag leaves it";
    EXPECT_EQ(doc.currentLayerId(), made.value());
    EXPECT_FALSE(doc.maskTarget());
    EXPECT_EQ(doc.undoStack()->count(), steps + 1);

    doc.undoStack()->undo();
    EXPECT_EQ(doc.layer(made.value()), nullptr);
    EXPECT_EQ(idsIn(kNoLayer), (std::vector<LayerId>{bottom, group, between, clipped, top}));
    EXPECT_EQ(doc.currentLayerId(), before.current);
    EXPECT_EQ(doc.addFolderHolding({}).error(), EditError::NoSuchLayer);
}

// The new folder goes in the folder the topmost chosen layer is in, and is refused where its layers' own folders would go too deep.
TEST(LayerOps, FolderHoldingCountsDepth) {
    DocumentState s = makeState();
    const LayerId loose = s.current;
    LayerId deep = kNoLayer;
    for (int i = 0; i < LayerStack::kMaxFolderLevels - 1; ++i)
        deep = s.layers.insert(s.layers.makeFolder(QStringLiteral("f")), deep, -1);
    const LayerId inner = s.layers.insert(s.layers.makeRaster(QStringLiteral("inner")), deep, -1);
    DocumentState refused = s;
    const LayerId folder = refused.layers.insert(refused.layers.makeFolder(QStringLiteral("group")), kNoLayer, 0);
    EXPECT_EQ(layer_ops::addFolderHolding(refused, {inner, folder}).error(), EditError::FoldersTooDeep);
    const auto made = layer_ops::addFolderHolding(s, {loose, inner});
    ASSERT_TRUE(made) << "the tenth level";
    EXPECT_EQ(s.layers.parentOf(made.value())->props.id, deep);
    EXPECT_EQ(s.layers.parentOf(loose)->props.id, made.value());
}

// Every other folder delete stays as it was: a folder with something beside it goes with what it holds, and a lone folder holding
// two layers, or a folder, is still refused for leaving no layer.
TEST(LayerOps, OtherFolderDeletesUnchanged) {
    DocumentState beside = makeState();
    const LayerId other = beside.current;
    const LayerId folder = layer_ops::addFolder(beside).value();
    const LayerId inside = beside.layers.insert(beside.layers.makeRaster(QStringLiteral("inside")), folder, -1);
    ASSERT_TRUE(layer_ops::remove(beside, folder));
    EXPECT_EQ(beside.layers.find(inside), nullptr) << "its layer went with it";
    EXPECT_NE(beside.layers.find(other), nullptr);

    DocumentState two = makeState();
    const LayerId holder = layer_ops::addFolder(two).value();
    ASSERT_TRUE(two.layers.move(two.layers.root().children.front().props.id, holder, 0));
    two.layers.insert(two.layers.makeRaster(QStringLiteral("second")), holder, -1);
    EXPECT_EQ(layer_ops::remove(two, holder).error(), EditError::LastLayer) << "two layers in the lone folder";

    DocumentState nested = makeState();
    const LayerId outer = layer_ops::addFolder(nested).value();
    const LayerId inner = nested.layers.insert(nested.layers.makeFolder(QStringLiteral("inner")), outer, -1);
    ASSERT_TRUE(nested.layers.move(nested.layers.root().children.front().props.id, inner, 0));
    EXPECT_EQ(layer_ops::remove(nested, outer).error(), EditError::LastLayer) << "a folder in the lone folder";
}

TEST(LayerOpsSeveralLayers, DeleteRefusesToLeaveOnlyFolders) {
    Document doc(QSize(32, 32), Qt::white);
    const LayerId first = doc.currentLayerId();
    const LayerId second = doc.addLayer().value();
    ASSERT_TRUE(doc.addFolder().ok());
    EXPECT_EQ(doc.deleteLayers({first, second}).error(), EditError::LastLayer);
    EXPECT_EQ(doc.layers().layerCount(), 3);
}

namespace {

constexpr QSize kBehindCanvas(300, 200);

// Black from clear at the left to solid at the right, over the canvas's upper rows; nothing below them.
DocumentState softPaint() {
    DocumentState s;
    s.layers = LayerStack(kBehindCanvas);
    s.current = s.layers.insert(s.layers.makeRaster(s.layers.nextLayerName()), kNoLayer, -1);
    for (int x = 0; x < kBehindCanvas.width(); ++x)
        s.layers.find(s.current)->pixels.fill(QRect(x, 0, 1, 100), QColor(0, 0, 0, std::min(255, x)));
    return s;
}

// Soft all over its edges, whole tiles inside.
SelectionMask softArea() {
    return selection::rectangle(kBehindCanvas, QRectF(10.25, 5.5, 280.5, 188.25), true);
}

}

// What shows is what would show with the colour on a layer of its own below: the paint keeps its look.
TEST(LayerOps, FillBehindKeepsThePaint) {
    DocumentState s = softPaint();
    TiledImage& pixels = s.layers.find(s.current)->pixels;
    const TiledImage before = pixels;
    const SelectionMask area = softArea();
    ASSERT_TRUE(layer_ops::fillBehind(s, s.current, Qt::red, area));
    for (int y = 0; y < kBehindCanvas.height(); y += 7)
        for (int x = 0; x < kBehindCanvas.width(); ++x) {
            const auto was = before.pixel(x, y), is = pixels.pixel(x, y);
            const int shown = mulChannel(area.at(x, y), kChannelOne - was[3]);
            ASSERT_EQ(is[0], was[0] + shown) << x << "," << y;
            ASSERT_EQ(is[1], was[1]) << x << "," << y;
            ASSERT_EQ(is[2], was[2]) << x << "," << y;
            ASSERT_EQ(is[3], was[3] + shown) << x << "," << y;
        }
}

TEST(LayerOps, FillBehindOverNothingIsFill) {
    const QColor colour(40, 90, 200, 160);
    DocumentState behind = softPaint(), plain = softPaint();
    for (DocumentState* s : {&behind, &plain})
        s->layers.find(s->current)->pixels.clear();
    ASSERT_TRUE(layer_ops::fillBehind(behind, behind.current, colour, softArea()));
    plain.selection = softArea();
    ASSERT_TRUE(layer_ops::fill(plain, plain.current, colour));
    const TiledImage &got = behind.layers.find(behind.current)->pixels, &expected = plain.layers.find(plain.current)->pixels;
    ASSERT_EQ(got.tileCount(), expected.tileCount());
    for (const auto& [coord, tile] : expected.tiles()) {
        ASSERT_TRUE(got.tile(coord.x, coord.y));
        EXPECT_EQ(got.tile(coord.x, coord.y)->px, tile->px) << coord.x << "," << coord.y;
    }
    EXPECT_TRUE(got.tile(1, 1) == got.tile(2, 1)) << "whole tiles share one";
}

TEST(LayerOps, FillBehindNothingToShow) {
    DocumentState s = softPaint();
    LayerNode* n = s.layers.find(s.current);
    const SelectionMask solidPart = selection::rectangle(kBehindCanvas, QRectF(256, 0, 40, 90), false);
    EXPECT_EQ(layer_ops::fillBehind(s, s.current, Qt::red, solidPart).error(), EditError::NoChange) << "behind solid paint";
    EXPECT_EQ(layer_ops::fillBehind(s, s.current, Qt::transparent, softArea()).error(), EditError::NoChange);
    n->props.preserveOpacity = true;
    EXPECT_EQ(layer_ops::fillBehind(s, s.current, Qt::red, softArea()).error(), EditError::NoChange);
    n->props.locked = true;
    EXPECT_EQ(layer_ops::fillBehind(s, s.current, Qt::red, softArea()).error(), EditError::LayerLocked);
}

// A fill through a selection lays the same pixels as the plain fill of the selected rectangle, over paint and over nothing: where a
// tile is wholly selected the colour itself goes in, as one tile shared by every such place.
TEST(LayerOps, SelectionFillIsPlain) {
    const QSize canvas(300, 200);
    const QColor colour(40, 90, 200, 160);
    for (const QRect area : {QRect(QPoint(0, 0), canvas), QRect(10, 10, 250, 150)}) {
        for (const bool overPaint : {false, true}) {
            DocumentState s;
            s.layers = LayerStack(canvas);
            s.current = s.layers.insert(s.layers.makeRaster(s.layers.nextLayerName()), kNoLayer, -1);
            TiledImage& pixels = s.layers.find(s.current)->pixels;
            if (overPaint)
                pixels.fill(QRect(50, 0, 120, 90), QColor(250, 10, 10, 90));
            TiledImage expected = pixels;
            expected.fill(area, colour);
            s.selection = selection::rectangle(canvas, QRectF(area), false);
            ASSERT_TRUE(layer_ops::fill(s, s.current, colour));
            ASSERT_EQ(pixels.tileCount(), expected.tileCount());
            for (const auto& [coord, tile] : expected.tiles()) {
                const Tile* got = pixels.tile(coord.x, coord.y);
                ASSERT_TRUE(got);
                EXPECT_EQ(got->px, tile->px) << coord.x << "," << coord.y << (overPaint ? " over paint" : "");
            }
            EXPECT_EQ(pixels.tileShared(1, 1), pixels.tileShared(2, 1));
        }
    }
}

namespace {

void setProps(Document& doc, LayerId id, const std::function<void(LayerProps&)>& change) {
    LayerProps p = doc.layer(id)->props;
    change(p);
    ASSERT_TRUE(doc.setLayerProps(id, p).ok());
}

// The canvas, bottom to top: a coloured layer; a folder holding a layer, one clipped to it in another mode and a hidden one;
// above the folder, a layer clipped to it.
struct FolderOverPaint {
    Document doc{QSize(64, 64), Qt::white};
    LayerId below, folder, inner, clipped, hidden, above;

    FolderOverPaint() {
        below = doc.currentLayerId();
        EXPECT_TRUE(doc.fillLayer(below, QColor(40, 120, 200)).ok());
        folder = doc.addFolder().value();
        inner = doc.addLayer().value();
        EXPECT_TRUE(doc.moveLayer(inner, folder, 0).ok());
        doc.paintTarget(inner).value()->fill(QRect(8, 8, 40, 40), QColor(220, 40, 30, 200));
        clipped = doc.addLayer().value();
        doc.paintTarget(clipped).value()->fill(QRect(20, 0, 44, 30), QColor(30, 200, 60));
        setProps(doc, clipped, [](LayerProps& p) {
            p.clipping = true;
            p.mode = BlendMode::Screen;
        });
        hidden = doc.addLayer().value();
        doc.paintTarget(hidden).value()->fill(QRect(0, 0, 64, 64), Qt::black);
        setProps(doc, hidden, [](LayerProps& p) { p.visible = false; });
        doc.setCurrentLayer(folder);
        above = doc.addLayer().value();
        doc.paintTarget(above).value()->fill(QRect(0, 30, 64, 34), QColor(250, 230, 20, 160));
        setProps(doc, above, [](LayerProps& p) { p.clipping = true; });
        doc.setCurrentLayer(folder);
    }
};

}

// Merge Layers on a folder turns it into one layer, in its place and with its name, mode and opacity, whose pixels are the
// folder's contents composited through its mask: the canvas looks as it did.
TEST(MergeFolder, LooksAsTheFolderDid) {
    FolderOverPaint f;
    setProps(f.doc, f.folder, [](LayerProps& p) {
        p.mode = BlendMode::Multiply;
        p.opacity = 60;
    });
    ASSERT_TRUE(f.doc.setSelection(selection::marquee(f.doc.size(), QPoint(0, 0), QPoint(39, 63))).ok());
    ASSERT_TRUE(f.doc.addLayerMask(f.folder).ok());
    f.doc.setCurrentLayer(f.folder);
    LayerNode contents = *f.doc.layer(f.folder);
    contents.props.mode = BlendMode::Normal;
    contents.props.opacity = 100;
    const TiledImage composite = Compositor::flatten({&contents}, f.doc.size());
    const QImage before = f.doc.projection().copy();
    const QString name = f.doc.layer(f.folder)->props.name;
    const int steps = f.doc.undoStack()->count();

    ASSERT_TRUE(f.doc.mergeLayers({f.folder}).ok());
    EXPECT_EQ(f.doc.undoStack()->count(), steps + 1);
    const LayerNode* merged = f.doc.layer(f.folder);
    ASSERT_TRUE(merged);
    EXPECT_FALSE(merged->isFolder());
    EXPECT_TRUE(merged->children.empty());
    EXPECT_FALSE(merged->mask) << "the mask is in the pixels";
    EXPECT_EQ(merged->props.name, name);
    EXPECT_EQ(merged->props.mode, BlendMode::Multiply);
    EXPECT_EQ(merged->props.opacity, 60);
    EXPECT_EQ(f.doc.layers().indexOf(f.folder), 1);
    EXPECT_EQ(f.doc.currentLayerId(), f.folder);
    EXPECT_FALSE(f.doc.layer(f.hidden));
    for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x)
            ASSERT_EQ(merged->pixels.pixel(x, y), composite.pixel(x, y)) << x << ", " << y;
    EXPECT_EQ(f.doc.projection(), before);

    ASSERT_TRUE(f.doc.undo().ok());
    EXPECT_TRUE(f.doc.layer(f.folder)->isFolder());
    EXPECT_EQ(f.doc.layer(f.folder)->children.size(), 3u);
}

// A Pass Through folder becomes a Normal layer: the same picture while its layers are Normal ones.
TEST(MergeFolder, PassThroughBecomesNormal) {
    FolderOverPaint f;
    setProps(f.doc, f.clipped, [](LayerProps& p) { p.mode = BlendMode::Normal; });
    setProps(f.doc, f.folder, [](LayerProps& p) {
        p.mode = BlendMode::PassThrough;
        p.opacity = 50;
    });
    const QImage before = f.doc.projection().copy();
    ASSERT_TRUE(f.doc.mergeLayers({f.folder}).ok());
    EXPECT_EQ(f.doc.layer(f.folder)->props.mode, BlendMode::Normal);
    EXPECT_EQ(f.doc.layer(f.folder)->props.opacity, 50);
    EXPECT_EQ(f.doc.projection(), before);
}

TEST(MergeFolder, OneLayerIsNotMerged) {
    FolderOverPaint f;
    EXPECT_EQ(f.doc.mergeLayers({f.inner}).error(), EditError::NoChange);
    setProps(f.doc, f.folder, [](LayerProps& p) { p.locked = true; });
    EXPECT_EQ(f.doc.mergeLayers({f.folder}).error(), EditError::LayerLocked);
}

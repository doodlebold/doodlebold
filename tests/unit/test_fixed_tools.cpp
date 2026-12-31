#include "core/tools/ToolBox.h"
#include "core/tools/ToolBoxJson.h"

#include <QJsonDocument>

#include <gtest/gtest.h>

using namespace doodlebold;

TEST(FixedTools, KeysAndNamesRoundTrip) {
    for (FixedTool t : kFixedTools) {
        EXPECT_FALSE(fixedToolName(t).isEmpty());
        EXPECT_EQ(fixedToolFromKey(fixedToolKey(t)), t);
    }
    EXPECT_FALSE(fixedToolFromKey("nonsense"));
    for (TransformMode m :
         {TransformMode::Freeform, TransformMode::Resize, TransformMode::Deform, TransformMode::Rotate, TransformMode::Warp})
        EXPECT_EQ(transformModeFromKey(transformModeKey(m)), m);
    EXPECT_TRUE(isSelectionTool(FixedTool::Marquee));
    EXPECT_FALSE(isSelectionTool(FixedTool::Move));
}

TEST(FixedTools, SelectionPenAndEraserAreToolTypes) {
    EXPECT_EQ(toolTypeFromKey("select"), ToolType::SelectionPen);
    EXPECT_EQ(toolTypeFromKey("deselect"), ToolType::SelectionEraser);
    EXPECT_EQ(toolTypeName(ToolType::SelectionPen), QStringLiteral("Selection Pen"));
    EXPECT_EQ(defaultSettings(ToolType::SelectionEraser).tool, ToolType::SelectionEraser);
}

TEST(FixedTools, FixedUntilTrayPicked) {
    ToolBox tools;
    int changes = 0;
    QObject::connect(&tools, &ToolBox::activeToolChanged, [&changes] { ++changes; });
    EXPECT_FALSE(tools.fixedTool());
    tools.setFixedTool(FixedTool::Marquee);
    EXPECT_EQ(tools.fixedTool(), FixedTool::Marquee);
    EXPECT_EQ(changes, 1);
    tools.setFixedTool(FixedTool::Marquee);
    EXPECT_EQ(changes, 1);
    ASSERT_TRUE(tools.selectSlot(tools.currentSlot()));
    EXPECT_FALSE(tools.fixedTool());
    EXPECT_EQ(changes, 2);
    tools.setFixedTool(FixedTool::Lasso);
    tools.selectToolOfType(ToolType::Brush);
    EXPECT_FALSE(tools.fixedTool());
}

TEST(FixedTools, KeyReturnsBeforeCycling) {
    ToolBox tools;
    ASSERT_TRUE(tools.createSlot({0, int(tools.group(0).cells.size()) - 1}, ToolType::Pencil));  // the tray's spare cell
    ASSERT_TRUE(tools.selectToolOfType(ToolType::Pencil));
    const SlotRef current = tools.currentSlot();
    tools.setFixedTool(FixedTool::Hand);
    ASSERT_TRUE(tools.selectToolOfType(ToolType::Pencil));
    EXPECT_EQ(tools.currentSlot(), current);
    EXPECT_FALSE(tools.fixedTool());
    ASSERT_TRUE(tools.selectToolOfType(ToolType::Pencil));
    EXPECT_NE(tools.currentSlot(), current);
}

TEST(FixedTools, SelectOrCreateAdds) {
    ToolBox tools;
    ASSERT_TRUE(tools.selectToolOfType(ToolType::SelectionPen));  // one of the default tools: taken out for this
    ASSERT_TRUE(tools.deleteSlot(tools.currentSlot()).ok());
    const int count = tools.toolCount();
    EXPECT_FALSE(tools.selectToolOfType(ToolType::SelectionPen));
    tools.selectOrCreateToolOfType(ToolType::SelectionPen);
    EXPECT_EQ(tools.currentTool().type(), ToolType::SelectionPen);
    EXPECT_EQ(tools.toolCount(), count + 1);
    tools.selectToolOfType(ToolType::Pencil);
    tools.selectOrCreateToolOfType(ToolType::SelectionPen);
    EXPECT_EQ(tools.toolCount(), count + 1);
    EXPECT_EQ(tools.currentTool().type(), ToolType::SelectionPen);
}

TEST(FixedTools, OptionsAreClampedAndSignalled) {
    ToolBox tools;
    int changes = 0;
    QObject::connect(&tools, &ToolBox::fixedOptionsChanged, [&changes] { ++changes; });
    FixedToolOptions o = tools.fixedOptions();
    o.wand.colourThreshold = 999;
    o.wand.gapTolerance = -4;
    o.marquee.perspective = 400;
    tools.setFixedOptions(o);
    EXPECT_EQ(tools.fixedOptions().wand.colourThreshold, 255);
    EXPECT_EQ(tools.fixedOptions().wand.gapTolerance, 0);
    EXPECT_EQ(tools.fixedOptions().marquee.perspective, 100);
    EXPECT_EQ(changes, 1);
    tools.setFixedOptions(tools.fixedOptions());
    EXPECT_EQ(changes, 1);
}

TEST(FixedTools, HaveTheirDefaults) {
    const FixedToolOptions o;
    EXPECT_TRUE(o.marquee.cutAndMove);
    EXPECT_FALSE(o.marquee.moveOutlineOnly);
    EXPECT_EQ(o.marquee.dragging, transform::Interpolation::Bilinear);
    EXPECT_EQ(o.marquee.preview, transform::Interpolation::Bicubic);
    EXPECT_EQ(o.marquee.final, transform::Interpolation::Bicubic);
    EXPECT_TRUE(o.lasso.antialias);
    EXPECT_EQ(o.lasso.mode, LassoMode::Freeform);
    EXPECT_EQ(o.wand.mode, selection::WandMode::EnclosedTransparent);
    EXPECT_EQ(o.wand.source, WandSource::CurrentLayer);
    EXPECT_TRUE(o.wand.antialias);
}

TEST(FixedToolsJson, OptionsRoundTrip) {
    ToolBoxState state = defaultToolBoxState();
    state.fixed.marquee = {false,
                           true,
                           TransformMode::Rotate,
                           35,
                           transform::Interpolation::Nearest,
                           transform::Interpolation::Lanczos2,
                           transform::Interpolation::Lanczos3};
    state.fixed.lasso = {LassoMode::PolygonalFreeform, false};
    state.fixed.wand = {selection::WandMode::AllSimilar, 77, 12, 9, WandSource::MergedImage, false};
    const QJsonObject json = toJson(state);
    EXPECT_EQ(json.value("version").toInt(), 10);

    const QJsonObject parsed = QJsonDocument::fromJson(QJsonDocument(json).toJson()).object();
    const auto back = toolBoxStateFromJson(parsed);
    ASSERT_TRUE(back.ok());
    EXPECT_EQ(back.value().fixed, state.fixed);

    ToolBox tools;
    tools.setState(back.value());
    EXPECT_EQ(tools.fixedOptions(), state.fixed);
}

// The smooth defaults reach only settings with nothing saved: a saved Nearest Neighbor stays, though it was the old default.
TEST(FixedToolsJson, SavedQualitiesStay) {
    QJsonObject json = toJson(defaultToolBoxState());
    json["fixedTools"] = QJsonObject{{"marquee", QJsonObject{{"dragging", "nearest"}, {"preview", "nearest"}, {"final", "nearest"}}}};
    const auto saved = toolBoxStateFromJson(json);
    ASSERT_TRUE(saved.ok());
    EXPECT_EQ(saved.value().fixed.marquee.dragging, transform::Interpolation::Nearest);
    EXPECT_EQ(saved.value().fixed.marquee.preview, transform::Interpolation::Nearest);
    EXPECT_EQ(saved.value().fixed.marquee.final, transform::Interpolation::Nearest);

    json["fixedTools"] = QJsonObject{{"marquee", QJsonObject{{"cutAndMove", false}}}};
    const auto unsaved = toolBoxStateFromJson(json);
    ASSERT_TRUE(unsaved.ok());
    EXPECT_EQ(unsaved.value().fixed.marquee.dragging, transform::Interpolation::Bilinear);
    EXPECT_EQ(unsaved.value().fixed.marquee.final, transform::Interpolation::Bicubic);
}

// Warp's Grid is saved with the other options; a tools.json from before it has none and loads with 3, and one out of range is
// brought into 1 … 10.
TEST(FixedToolsJson, WarpGridSavesAndLoads) {
    ToolBoxState state = defaultToolBoxState();
    state.fixed.marquee.warpCells = 7;
    state.fixed.marquee.transformMode = TransformMode::Warp;
    const auto back = toolBoxStateFromJson(QJsonDocument::fromJson(QJsonDocument(toJson(state)).toJson()).object());
    ASSERT_TRUE(back.ok());
    EXPECT_EQ(back.value().fixed.marquee.warpCells, 7);
    EXPECT_EQ(back.value().fixed.marquee.transformMode, TransformMode::Warp);

    QJsonObject json = toJson(defaultToolBoxState());
    json["fixedTools"] = QJsonObject{{"marquee", QJsonObject{{"transformMode", "deform"}, {"perspective", 20}}}};
    const auto old = toolBoxStateFromJson(json);
    ASSERT_TRUE(old.ok());
    EXPECT_EQ(old.value().fixed.marquee.warpCells, 3);

    json["fixedTools"] = QJsonObject{{"marquee", QJsonObject{{"warpGrid", 40}}}};
    EXPECT_EQ(toolBoxStateFromJson(json).value().fixed.marquee.warpCells, 10);
    json["fixedTools"] = QJsonObject{{"marquee", QJsonObject{{"warpGrid", 0}}}};
    EXPECT_EQ(toolBoxStateFromJson(json).value().fixed.marquee.warpCells, 1);
}

TEST(FixedToolsJson, MissingOptionsDefault) {
    QJsonObject json = toJson(defaultToolBoxState());
    json.remove("fixedTools");
    const auto back = toolBoxStateFromJson(json);
    ASSERT_TRUE(back.ok());
    EXPECT_EQ(back.value().fixed, FixedToolOptions{});
}

// Color Tolerance started at 0 once: whoever saved that keeps it.
TEST(FixedToolsJson, SavedToleranceIsKept) {
    EXPECT_EQ(FixedToolOptions{}.wand.colourThreshold, 16);
    ToolBoxState state = defaultToolBoxState();
    state.fixed.wand.colourThreshold = 0;
    const auto back = toolBoxStateFromJson(toJson(state));
    ASSERT_TRUE(back.ok());
    EXPECT_EQ(back.value().fixed.wand.colourThreshold, 0);
}

TEST(FixedToolsJson, BadValuesKeepDefaults) {
    QJsonObject json = toJson(defaultToolBoxState());
    json["fixedTools"] = QJsonObject{
        {"marquee",
         QJsonObject{{"transformMode", "spin"}, {"final", "cubist"}, {"cutAndMove", "yes"}, {"perspective", 900}, {"moveOutlineOnly", 1}}},
        {"lasso", 4},
        {"wand", QJsonObject{{"mode", "bogus"}, {"colourThreshold", -5}, {"future", true}}}};
    const auto back = toolBoxStateFromJson(json);
    ASSERT_TRUE(back.ok());
    const FixedToolOptions& f = back.value().fixed;
    EXPECT_EQ(f.marquee.transformMode, TransformMode::Resize);
    EXPECT_EQ(f.marquee.final, transform::Interpolation::Bicubic);
    EXPECT_TRUE(f.marquee.cutAndMove);
    EXPECT_FALSE(f.marquee.moveOutlineOnly);
    EXPECT_EQ(f.marquee.perspective, 100);
    EXPECT_EQ(f.lasso, LassoOptions{});
    EXPECT_EQ(f.wand.mode, selection::WandMode::EnclosedTransparent);
    EXPECT_EQ(f.wand.colourThreshold, 0);
}

TEST(FixedToolsJson, SelectionToolSlotsRoundTrip) {
    ToolBoxState state = defaultToolBoxState();
    auto& cells = state.groups[0].cells;
    const std::size_t pen = cells.size() - 2, eraser = cells.size() - 1;  // the tray's last two cells
    cells[pen] = ToolSlot{"Sel", defaultSettings(ToolType::SelectionPen), std::nullopt, {}};
    cells[eraser] = ToolSlot{"Ers", defaultSettings(ToolType::SelectionEraser), std::nullopt, {}};
    const auto back = toolBoxStateFromJson(toJson(state));
    ASSERT_TRUE(back.ok());
    EXPECT_EQ(back.value().groups[0].cells[pen]->type(), ToolType::SelectionPen);
    EXPECT_EQ(back.value().groups[0].cells[eraser]->type(), ToolType::SelectionEraser);
}

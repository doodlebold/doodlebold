#include "core/brush/BrushResources.h"
#include "core/document/Document.h"
#include "core/selection/SelectionOps.h"
#include "ui/Components.h"
#include "ui/PanelCard.h"
#include "ui/Theme.h"
#include "ui/panels/LayerPanel.h"
#include "ui/panels/LayerTreeModel.h"
#include "ui/ValueBar.h"
#include "ui/panels/BrushResourceList.h"
#include "ScreenshotSupport.h"

#include <algorithm>
#include <cmath>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QTreeView>
#include <QUndoStack>
#include <QWindow>

#include <functional>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

using Role = LayerTreeModel::Role;

// root (bottom → top): bottom, folder [inner1, inner2], top. As listed: top, folder, inner2, inner1, bottom.
struct Sample {
    Document doc{QSize(64, 48), Qt::white};
    LayerId bottom, folder, inner1, inner2, top;

    Sample() {
        bottom = doc.currentLayerId();
        folder = doc.addFolder().value();
        inner1 = doc.addLayer().value();
        must(doc.moveLayer(inner1, folder, 0));
        inner2 = doc.addLayer().value();
        doc.setCurrentLayer(folder);
        top = doc.addLayer().value();
        doc.undoStack()->clear();
    }

    static void must(const EditResult<>& r) { ASSERT_TRUE(r.ok()) << describe(r.error()).toStdString(); }

    std::vector<LayerId> children(LayerId parent) const {
        const LayerNode* n = parent ? doc.layer(parent) : &doc.layers().root();
        std::vector<LayerId> out;
        out.reserve(n->children.size());
        for (const LayerNode& c : n->children)
            out.push_back(c.props.id);
        return out;
    }
    int steps() { return doc.undoStack()->count(); }
};

using Ids = std::vector<LayerId>;

void wait(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void collect(const LayerTreeModel& model, const QModelIndex& parent, Ids& out) {
    for (int r = 0; r < model.rowCount(parent); ++r) {
        const QModelIndex i = model.index(r, 0, parent);
        out.push_back(model.layerAt(i));
        collect(model, i, out);
    }
}

bool dragTo(LayerTreeModel& model, LayerId layer, int row, const QModelIndex& parent) {
    std::unique_ptr<QMimeData> mime(model.mimeData({model.indexOf(layer)}));
    return model.dropMimeData(mime.get(), Qt::MoveAction, row, 0, parent);
}

LayerProps propsOf(const Document& doc, LayerId id) {
    return doc.layer(id)->props;
}

void setProps(Document& doc, LayerId id, const std::function<void(LayerProps&)>& change) {
    LayerProps p = propsOf(doc, id);
    change(p);
    ASSERT_TRUE(doc.setLayerProps(id, p).ok());
}

void paintRect(Document& doc, LayerId id, const QRect& r, const QColor& c) {
    auto target = doc.paintTarget(id);
    ASSERT_TRUE(target.ok());
    target.value()->fill(r, c);
    doc.notifyPixelsChanged(id, r);
}

template <typename W> W* child(QObject& panel, const char* name) {
    W* w = panel.findChild<W*>(QString::fromLatin1(name));
    EXPECT_NE(w, nullptr) << name;
    return w;
}

// A thumbnail never scales its document up, so a document narrower than the square shows at its own width, centred in the square:
// the tests' 64 px documents are inset 3 px in the 70 px square at 175 %.
int pictureWidth(const Document& doc) {
    return std::min(static_cast<int>(LayerTreeModel::kThumbSize), doc.size().width());
}
int pictureInset(const Document& doc) {
    return (LayerTreeModel::kThumbSize - pictureWidth(doc)) / 2;
}

// The middle of a row's visibility check box (on top) or lock check box (under it), from the row's 100 % design: the boxes are 16 px
// with 2 px between them, 4 + 5 px in from the row's left, and the whole row 16 px further in for each folder it is inside.
int depthOf(const LayerTreeModel& model, LayerId id) {
    int depth = 0;
    for (QModelIndex p = model.indexOf(id).parent(); p.isValid(); p = p.parent())
        ++depth;
    return depth;
}

QPoint checkBoxOf(const QTreeView& view, const LayerTreeModel& model, LayerId id, bool lock) {
    const QRect r = view.visualRect(model.indexOf(id));
    return {r.left() + depthOf(model, id) * test::px(16) + test::px(17), r.center().y() + (lock ? test::px(9) : -test::px(9))};
}

// A check box's square around its middle (checkBoxOf), 16 px at 100 %.
QRect checkBoxAround(const QPoint& middle) {
    return {middle - QPoint(test::px(8), test::px(8)), QSize(test::px(16), test::px(16))};
}

}

TEST(LayerTreeModel, MirrorsDocumentTopFirst) {
    Sample s;
    LayerTreeModel model;
    model.setDocument(&s.doc);

    ASSERT_EQ(model.rowCount(), 3);
    EXPECT_EQ(model.columnCount(), 1);
    EXPECT_EQ(model.layerAt(model.index(0, 0)), s.top);
    EXPECT_EQ(model.layerAt(model.index(1, 0)), s.folder);
    EXPECT_EQ(model.layerAt(model.index(2, 0)), s.bottom);
    const QModelIndex folder = model.index(1, 0);
    ASSERT_EQ(model.rowCount(folder), 2);
    EXPECT_EQ(model.layerAt(model.index(0, 0, folder)), s.inner2);
    EXPECT_EQ(model.layerAt(model.index(1, 0, folder)), s.inner1);
    EXPECT_EQ(model.rowCount(model.index(0, 0)), 0);

    Ids rows;
    collect(model, {}, rows);
    Ids expected;
    for (const LayerNode* n : s.doc.layers().displayOrder())
        expected.push_back(n->props.id);
    EXPECT_EQ(rows, expected);

    for (const LayerId id : rows) {
        const QModelIndex i = model.indexOf(id);
        ASSERT_TRUE(i.isValid());
        EXPECT_EQ(model.data(i, Role::LayerIdRole).toUInt(), id.value());
        EXPECT_EQ(model.layerAt(i), id);
        const LayerNode* parent = s.doc.layers().parentOf(id);
        EXPECT_EQ(model.layerAt(i.parent()), parent->props.id);
        EXPECT_EQ(model.index(i.row(), 0, i.parent()), i);
    }
    EXPECT_FALSE(model.indexOf(LayerId(9999)).isValid());
    EXPECT_TRUE(model.data(model.indexOf(s.folder), Role::IsFolderRole).toBool());
    EXPECT_FALSE(model.data(model.indexOf(s.top), Role::IsFolderRole).toBool());
    EXPECT_TRUE(model.data(model.indexOf(s.top), Role::IsCurrentRole).toBool());
    EXPECT_FALSE(model.data(model.indexOf(s.bottom), Role::IsCurrentRole).toBool());
}

TEST(LayerTreeModel, FollowsChangesAndNull) {
    Sample s;
    LayerTreeModel model;
    int resets = 0;
    QObject::connect(&model, &QAbstractItemModel::modelReset, &model, [&resets] { ++resets; });
    model.setDocument(&s.doc);
    EXPECT_EQ(resets, 1);

    const LayerId added = s.doc.addLayer().value();
    EXPECT_EQ(resets, 2);
    EXPECT_EQ(model.layerAt(model.index(0, 0)), added);
    EXPECT_EQ(model.rowCount(), 4);
    s.doc.undoStack()->undo();
    EXPECT_EQ(model.rowCount(), 3);

    model.setDocument(nullptr);
    EXPECT_EQ(model.rowCount(), 0);
    EXPECT_FALSE(model.index(0, 0).isValid());
}

TEST(LayerTreeModel, PropertyEditsKeepTheRows) {
    Sample s;
    LayerTreeModel model;
    model.setDocument(&s.doc);
    int resets = 0;
    QObject::connect(&model, &QAbstractItemModel::modelReset, &model, [&resets] { ++resets; });
    int changed = 0;
    QObject::connect(&model, &QAbstractItemModel::dataChanged, &model, [&changed] { ++changed; });

    setProps(s.doc, s.inner1, [](LayerProps& p) { p.opacity = 70; });
    EXPECT_EQ(resets, 0);
    EXPECT_GT(changed, 0);
    EXPECT_EQ(model.data(model.indexOf(s.inner1), Role::ModeTextRole).toString(), QStringLiteral("Normal 70%"));
}

TEST(LayerTreeModel, RolesDescribeTheLayer) {
    Sample s;
    setProps(s.doc, s.inner1, [](LayerProps& p) {
        p.name = QStringLiteral("Deepen");
        p.mode = BlendMode::Multiply;
        p.opacity = 75;
        p.clipping = true;
        p.locked = true;
        p.preserveOpacity = true;
    });
    LayerTreeModel model;
    model.setDocument(&s.doc);
    const QModelIndex i = model.indexOf(s.inner1);
    EXPECT_EQ(model.data(i, Qt::DisplayRole).toString(), QStringLiteral("Deepen"));
    EXPECT_EQ(model.data(i, Qt::EditRole).toString(), QStringLiteral("Deepen"));
    EXPECT_EQ(model.data(i, Role::ModeTextRole).toString(), QStringLiteral("Multiply 75%"));
    EXPECT_TRUE(model.data(i, Role::ClippingRole).toBool());
    EXPECT_TRUE(model.data(i, Role::LockedRole).toBool());
    EXPECT_TRUE(model.data(i, Role::PreserveOpacityRole).toBool());
    EXPECT_TRUE(model.data(i, Role::VisibleRole).toBool());
    EXPECT_EQ(model.data(model.indexOf(s.folder), Role::ModeTextRole).toString(), QStringLiteral("Normal 100%"));

    const QImage thumb = qvariant_cast<QImage>(model.data(i, Qt::DecorationRole));
    ASSERT_FALSE(thumb.isNull());
    EXPECT_LE(std::max(thumb.width(), thumb.height()), LayerTreeModel::kThumbSize);
    EXPECT_FALSE(model.data(model.indexOf(s.folder), Qt::DecorationRole).isValid());
}

TEST(LayerTreeModel, SetDataRenamesAndTogglesVisibility) {
    Sample s;
    LayerTreeModel model;
    model.setDocument(&s.doc);
    QStringList refused;
    QObject::connect(&model, &LayerTreeModel::editRefused, &model, [&refused](const QString& m) { refused << m; });

    const QModelIndex i = model.indexOf(s.inner1);
    EXPECT_TRUE(model.setData(i, false, Role::VisibleRole));
    EXPECT_FALSE(s.doc.layer(s.inner1)->props.visible);
    EXPECT_FALSE(model.data(model.indexOf(s.inner1), Role::VisibleRole).toBool());
    EXPECT_TRUE(model.setData(model.indexOf(s.inner1), QStringLiteral("x"), Qt::EditRole));
    EXPECT_EQ(s.doc.layer(s.inner1)->props.name, QStringLiteral("x"));
    EXPECT_TRUE(refused.isEmpty());

    const int steps = s.steps();
    EXPECT_FALSE(model.setData(model.indexOf(s.inner1), QStringLiteral("   "), Qt::EditRole));
    EXPECT_EQ(refused.size(), 1);
    EXPECT_FALSE(model.setData(model.indexOf(s.inner1), QStringLiteral("x"), Qt::EditRole));
    EXPECT_EQ(refused.size(), 1);
    EXPECT_EQ(s.steps(), steps);
    EXPECT_EQ(s.doc.layer(s.inner1)->props.name, QStringLiteral("x"));

    s.doc.setPainting(true);
    EXPECT_FALSE(model.setData(model.indexOf(s.inner1), QStringLiteral("y"), Qt::EditRole));
    ASSERT_EQ(refused.size(), 2);
    EXPECT_EQ(refused.last(), describe(EditError::StrokeInProgress));
}

TEST(LayerTreeModel, ExpandingAFolderIsNotADocumentEdit) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    const QModelIndex folder = model->indexOf(s.folder);
    EXPECT_TRUE(view->isExpanded(folder));

    view->collapse(folder);
    EXPECT_FALSE(view->isExpanded(folder));
    EXPECT_TRUE(s.doc.layer(s.folder)->props.expanded);
    EXPECT_EQ(s.steps(), 0);

    ASSERT_TRUE(s.doc.addLayer().ok());
    EXPECT_FALSE(view->isExpanded(model->indexOf(s.folder)));
    view->expand(model->indexOf(s.folder));
    ASSERT_TRUE(s.doc.addLayer().ok());
    EXPECT_TRUE(view->isExpanded(model->indexOf(s.folder)));
}

TEST(LayerTreeModel, ThumbnailsAreCoalescedAndRefreshed) {
    Sample s;
    LayerTreeModel model;
    model.setDocument(&s.doc);
    const QModelIndex i = model.indexOf(s.inner1);
    QImage before = qvariant_cast<QImage>(model.data(i, Qt::DecorationRole));
    ASSERT_FALSE(before.isNull());
    EXPECT_EQ(before.pixelColor(before.width() / 2, before.height() / 2).alpha(), 0);

    int decorationUpdates = 0;
    QObject::connect(&model, &QAbstractItemModel::dataChanged, &model,
                     [&](const QModelIndex& tl, const QModelIndex&, const QList<int>& roles) {
                         if (tl == model.indexOf(s.inner1) && roles.contains(Qt::DecorationRole))
                             ++decorationUpdates;
                     });
    for (int i2 = 0; i2 < 5; ++i2)
        paintRect(s.doc, s.inner1, QRect(0, 0, 64, 48), Qt::red);
    EXPECT_EQ(decorationUpdates, 0);
    wait(LayerTreeModel::kThumbDelayMs * 3);
    EXPECT_EQ(decorationUpdates, 1);
    const QImage after = qvariant_cast<QImage>(model.data(model.indexOf(s.inner1), Qt::DecorationRole));
    EXPECT_EQ(after.pixelColor(after.width() / 2, after.height() / 2), QColor(Qt::red));
}

TEST(LayerTreeModel, DropReordersWithinTheTopLevel) {
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.bottom, 0, {}));
        EXPECT_EQ(s.children({}), (Ids{s.folder, s.top, s.bottom}));
        EXPECT_EQ(s.steps(), 1);
    }
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.top, 3, {}));
        EXPECT_EQ(s.children({}), (Ids{s.top, s.bottom, s.folder}));
    }
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.top, 2, {}));
        EXPECT_EQ(s.children({}), (Ids{s.bottom, s.top, s.folder}));
    }
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.top, -1, {}));
        EXPECT_EQ(s.children({}), (Ids{s.top, s.bottom, s.folder}));
    }
}

TEST(LayerTreeModel, DropOntoItsOwnPlaceChangesNothing) {
    Sample s;
    LayerTreeModel model;
    model.setDocument(&s.doc);
    QStringList refused;
    QObject::connect(&model, &LayerTreeModel::editRefused, &model, [&refused](const QString& m) { refused << m; });
    EXPECT_FALSE(dragTo(model, s.top, 0, {}));
    EXPECT_FALSE(dragTo(model, s.top, 1, {}));
    EXPECT_FALSE(dragTo(model, s.inner2, 0, model.indexOf(s.folder)));
    EXPECT_FALSE(dragTo(model, s.inner2, -1, model.indexOf(s.folder)));
    EXPECT_EQ(s.steps(), 0);
    EXPECT_TRUE(refused.isEmpty());
    EXPECT_EQ(s.children({}), (Ids{s.bottom, s.folder, s.top}));
}

TEST(LayerTreeModel, DropMovesIntoAndOutOfFolders) {
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.top, -1, model.indexOf(s.folder)));
        EXPECT_EQ(s.children({}), (Ids{s.bottom, s.folder}));
        EXPECT_EQ(s.children(s.folder), (Ids{s.inner1, s.inner2, s.top}));
        EXPECT_EQ(s.steps(), 1);
        s.doc.undoStack()->undo();
        EXPECT_EQ(s.children({}), (Ids{s.bottom, s.folder, s.top}));
    }
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.bottom, 1, model.indexOf(s.folder)));
        EXPECT_EQ(s.children(s.folder), (Ids{s.inner1, s.bottom, s.inner2}));
    }
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.top, 2, model.indexOf(s.folder)));
        EXPECT_EQ(s.children(s.folder), (Ids{s.top, s.inner1, s.inner2}));
    }
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.inner1, 0, {}));
        EXPECT_EQ(s.children({}), (Ids{s.bottom, s.folder, s.top, s.inner1}));
        EXPECT_EQ(s.children(s.folder), (Ids{s.inner2}));
    }
    {
        Sample s;
        LayerTreeModel model;
        model.setDocument(&s.doc);
        ASSERT_TRUE(dragTo(model, s.inner2, 2, model.indexOf(s.folder)));
        EXPECT_EQ(s.children(s.folder), (Ids{s.inner2, s.inner1}));
        ASSERT_TRUE(dragTo(model, s.inner2, 0, model.indexOf(s.folder)));
        EXPECT_EQ(s.children(s.folder), (Ids{s.inner1, s.inner2}));
    }
}

TEST(LayerTreeModel, NoDropIntoItsOwnFolder) {
    Sample s;
    const LayerId nested = s.doc.addFolder().value();
    Sample::must(s.doc.moveLayer(nested, s.folder, 5));
    s.doc.undoStack()->clear();
    LayerTreeModel model;
    model.setDocument(&s.doc);
    QStringList refused;
    QObject::connect(&model, &LayerTreeModel::editRefused, &model, [&refused](const QString& m) { refused << m; });

    EXPECT_FALSE(dragTo(model, s.folder, -1, model.indexOf(s.folder)));
    ASSERT_EQ(refused.size(), 1);
    EXPECT_EQ(refused.last(), describe(EditError::InvalidMove));
    EXPECT_FALSE(dragTo(model, s.folder, -1, model.indexOf(nested)));
    EXPECT_EQ(refused.size(), 2);
    EXPECT_FALSE(dragTo(model, s.folder, 0, model.indexOf(nested)));
    EXPECT_EQ(refused.size(), 3);
    EXPECT_EQ(s.steps(), 0);
    EXPECT_EQ(s.children({}), (Ids{s.bottom, s.folder, s.top}));
    EXPECT_EQ(s.children(s.folder).back(), nested);
}

TEST(LayerTreeModel, OnlyFoldersAndGapsAcceptDrops) {
    Sample s;
    LayerTreeModel model;
    model.setDocument(&s.doc);
    std::unique_ptr<QMimeData> mime(model.mimeData({model.indexOf(s.top)}));
    ASSERT_TRUE(mime);
    EXPECT_TRUE(model.canDropMimeData(mime.get(), Qt::MoveAction, -1, 0, model.indexOf(s.folder)));
    EXPECT_TRUE(model.canDropMimeData(mime.get(), Qt::MoveAction, 1, 0, {}));
    EXPECT_FALSE(model.canDropMimeData(mime.get(), Qt::MoveAction, -1, 0, model.indexOf(s.bottom)));
    EXPECT_FALSE(model.canDropMimeData(mime.get(), Qt::CopyAction, -1, 0, model.indexOf(s.folder)));
    QMimeData foreign;
    foreign.setText(QStringLiteral("hello"));
    EXPECT_FALSE(model.canDropMimeData(&foreign, Qt::MoveAction, -1, 0, model.indexOf(s.folder)));
    EXPECT_EQ(model.mimeTypes().size(), 1);
    EXPECT_EQ(model.flags(model.indexOf(s.folder)) & Qt::ItemIsDropEnabled, Qt::ItemIsDropEnabled);
    EXPECT_FALSE(model.flags(model.indexOf(s.top)) & Qt::ItemIsDropEnabled);
    EXPECT_TRUE(model.flags(model.indexOf(s.top)) & Qt::ItemIsDragEnabled);
}

TEST(LayerPanel, RowSelectionSetsCurrent) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    EXPECT_EQ(view->currentIndex(), model->indexOf(s.doc.currentLayerId()));

    view->selectionModel()->setCurrentIndex(model->indexOf(s.inner1), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    EXPECT_EQ(s.doc.currentLayerId(), s.inner1);
    EXPECT_EQ(s.steps(), 0);

    s.doc.setCurrentLayer(s.bottom);
    EXPECT_EQ(view->currentIndex(), model->indexOf(s.bottom));
    EXPECT_TRUE(view->selectionModel()->isSelected(model->indexOf(s.bottom)));
    EXPECT_FALSE(view->selectionModel()->isSelected(model->indexOf(s.inner1)));

    ASSERT_TRUE(s.doc.addLayer().ok());
    EXPECT_EQ(view->currentIndex(), model->indexOf(s.doc.currentLayerId()));
}

TEST(LayerPanel, RowClickSelectsEyeToggles) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);

    const auto click = [view](const QPoint& pos, QEvent::Type type = QEvent::MouseButtonPress) {
        QMouseEvent press(type, QPointF(pos), QPointF(view->viewport()->mapToGlobal(pos)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(view->viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(pos), QPointF(view->viewport()->mapToGlobal(pos)), Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(view->viewport(), &release);
    };

    const QRect bottomRow = view->visualRect(model->indexOf(s.bottom));
    ASSERT_TRUE(bottomRow.isValid());
    click(QPoint(bottomRow.left() + test::px(120), bottomRow.center().y()));
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom);

    click(checkBoxOf(*view, *model, s.top, false));
    EXPECT_FALSE(s.doc.layer(s.top)->props.visible);
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom);
    click(checkBoxOf(*view, *model, s.top, false));
    EXPECT_TRUE(s.doc.layer(s.top)->props.visible);

    const QRect innerRow = view->visualRect(model->indexOf(s.inner1));
    const QPoint onName(innerRow.left() + test::px(130), innerRow.center().y());
    QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(onName), QPointF(view->viewport()->mapToGlobal(onName)), Qt::LeftButton,
                    Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view->viewport(), &dbl);
    auto* editor = view->viewport()->findChild<QLineEdit*>();
    ASSERT_NE(editor, nullptr);
    editor->setText(QStringLiteral("Sketch"));
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QCoreApplication::sendEvent(editor, &enter);
    QCoreApplication::processEvents();
    EXPECT_EQ(s.doc.layer(s.inner1)->props.name, QStringLiteral("Sketch"));
}

// The inline name editor stops taking letters at 25 (kMaxLayerNameLength, 2026-12-16), counted as the eye sees them: an emoji is
// one, a paste is cut without leaving half of one, and a key past the limit does nothing, the cursor staying where it was.
TEST(LayerPanel, NameEditorTakesTwentyFive) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    const QRect row = view->visualRect(model->indexOf(s.inner1));
    const QPoint onName(row.left() + test::px(130), row.center().y());
    QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(onName), QPointF(view->viewport()->mapToGlobal(onName)), Qt::LeftButton,
                    Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view->viewport(), &dbl);
    auto* editor = view->viewport()->findChild<QLineEdit*>();
    ASSERT_NE(editor, nullptr);
    const QString smile = QStringLiteral("\U0001F600");
    editor->selectAll();
    editor->insert(smile.repeated(2 * kMaxLayerNameLength));
    EXPECT_EQ(editor->text(), smile.repeated(kMaxLayerNameLength));
    const int afterFirst = int(smile.size());
    editor->setCursorPosition(afterFirst);
    editor->insert(QStringLiteral("x"));
    EXPECT_EQ(editor->text(), smile.repeated(kMaxLayerNameLength));
    EXPECT_EQ(editor->cursorPosition(), afterFirst);
    editor->selectAll();
    editor->insert(QStringLiteral("Background sketch for page twelve"));  // as typed or pasted
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QCoreApplication::sendEvent(editor, &enter);
    QCoreApplication::processEvents();
    EXPECT_EQ(s.doc.layer(s.inner1)->props.name, QStringLiteral("Background sketch for pag"));
}

TEST(LayerPanel, ControlsFollowWithoutUndo) {
    Sample s;
    setProps(s.doc, s.inner1, [](LayerProps& p) {
        p.mode = BlendMode::Multiply;
        p.opacity = 35;
        p.preserveOpacity = true;
        p.clipping = true;
        p.locked = true;
    });
    s.doc.undoStack()->clear();
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* combo = child<QComboBox>(panel, "blendModeCombo");
    auto* bar = child<ValueBar>(panel, "opacityBar");

    s.doc.setCurrentLayer(s.inner1);
    EXPECT_EQ(combo->currentData().toInt(), static_cast<int>(BlendMode::Multiply));
    EXPECT_EQ(bar->value(), 35);
    EXPECT_EQ(bar->text(), QStringLiteral("35%"));
    EXPECT_TRUE(child<QCheckBox>(panel, "preserveOpacityCheck")->isChecked());
    EXPECT_TRUE(child<QCheckBox>(panel, "clippingCheck")->isChecked());
    EXPECT_TRUE(child<QCheckBox>(panel, "lockCheck")->isChecked());

    s.doc.setCurrentLayer(s.bottom);
    EXPECT_EQ(combo->currentData().toInt(), static_cast<int>(BlendMode::Normal));
    EXPECT_EQ(bar->value(), 100);
    EXPECT_FALSE(child<QCheckBox>(panel, "lockCheck")->isChecked());
    EXPECT_EQ(s.steps(), 0);

    setProps(s.doc, s.bottom, [](LayerProps& p) { p.opacity = 20; });
    EXPECT_EQ(bar->value(), 20);
    s.doc.undoStack()->undo();
    EXPECT_EQ(bar->value(), 100);
}

TEST(LayerPanel, OpacityBarEditsTheLayer) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* bar = child<ValueBar>(panel, "opacityBar");
    const LayerId id = s.doc.currentLayerId();

    bar->setValue(40);
    EXPECT_EQ(s.doc.layer(id)->props.opacity, 40);
    EXPECT_EQ(s.steps(), 1);
    bar->setValue(30);
    EXPECT_EQ(s.steps(), 2);
    s.doc.undoStack()->undo();
    EXPECT_EQ(s.doc.layer(id)->props.opacity, 40);
}

TEST(LayerPanel, SliderDragIsOneUndoStep) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* bar = child<ValueBar>(panel, "opacityBar");
    const LayerId id = s.doc.currentLayerId();

    const auto drag = [&](std::initializer_list<int> values) {
        emit bar->dragStarted();
        for (int v : values)
            bar->setValue(v);
        emit bar->dragFinished();
    };
    drag({90, 75, 60, 42});
    EXPECT_EQ(s.doc.layer(id)->props.opacity, 42);
    EXPECT_EQ(bar->value(), 42);
    EXPECT_EQ(s.steps(), 1);

    drag({30, 20});
    EXPECT_EQ(s.steps(), 2);
    EXPECT_EQ(s.doc.layer(id)->props.opacity, 20);

    s.doc.undoStack()->undo();
    EXPECT_EQ(s.doc.layer(id)->props.opacity, 42);
    EXPECT_EQ(bar->value(), 42);
    s.doc.undoStack()->undo();
    EXPECT_EQ(s.doc.layer(id)->props.opacity, 100);
}

TEST(LayerPanel, ModeComboEditsTheLayer) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* combo = child<QComboBox>(panel, "blendModeCombo");
    const LayerId id = s.doc.currentLayerId();

    EXPECT_EQ(combo->itemData(0).toInt(), static_cast<int>(BlendMode::Normal));
    EXPECT_EQ(combo->itemText(0), blendModeName(BlendMode::Normal));
    EXPECT_EQ(combo->findData(static_cast<int>(BlendMode::PassThrough)), -1);
    int separators = 0;
    for (int i = 0; i < combo->count(); ++i)
        separators += combo->itemData(i, Qt::AccessibleDescriptionRole).toString() == QStringLiteral("separator");
    EXPECT_EQ(separators, 6);

    const int multiply = combo->findData(static_cast<int>(BlendMode::Multiply));
    ASSERT_GE(multiply, 0);
    combo->setCurrentIndex(multiply);
    EXPECT_EQ(s.doc.layer(id)->props.mode, BlendMode::Multiply);
    EXPECT_EQ(s.steps(), 1);

    ASSERT_GE(combo->findData(static_cast<int>(BlendMode::LinearBurn)), 0);
    setProps(s.doc, id, [](LayerProps& p) { p.mode = BlendMode::LinearBurn; });
    EXPECT_EQ(combo->currentData().toInt(), static_cast<int>(BlendMode::LinearBurn));
    s.doc.setCurrentLayer(s.bottom);
    EXPECT_GE(combo->findData(static_cast<int>(BlendMode::LinearBurn)), 0);
    EXPECT_NE(combo->currentData().toInt(), static_cast<int>(BlendMode::LinearBurn));
}

TEST(LayerPanel, FolderModeListStartsWithPassThrough) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* combo = child<QComboBox>(panel, "blendModeCombo");
    s.doc.setCurrentLayer(s.folder);
    ASSERT_GT(combo->count(), 2);
    EXPECT_EQ(combo->itemData(0).toInt(), static_cast<int>(BlendMode::PassThrough));
    EXPECT_EQ(combo->itemText(0), blendModeName(BlendMode::PassThrough));
    EXPECT_EQ(combo->itemText(0), QStringLiteral("Pass Through"));
    EXPECT_EQ(combo->currentData().toInt(), static_cast<int>(BlendMode::Normal)) << "a new folder is Normal";
    EXPECT_FALSE(child<QCheckBox>(panel, "preserveOpacityCheck")->isEnabled());

    combo->setCurrentIndex(combo->findData(static_cast<int>(BlendMode::Multiply)));
    EXPECT_EQ(s.doc.layer(s.folder)->props.mode, BlendMode::Multiply);
    s.doc.setCurrentLayer(s.bottom);
    EXPECT_EQ(combo->findData(static_cast<int>(BlendMode::PassThrough)), -1);
    EXPECT_TRUE(child<QCheckBox>(panel, "preserveOpacityCheck")->isEnabled());
}

TEST(LayerPanel, CheckBoxesEditTheLayer) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    const LayerId id = s.doc.currentLayerId();
    child<QCheckBox>(panel, "preserveOpacityCheck")->setChecked(true);
    EXPECT_TRUE(s.doc.layer(id)->props.preserveOpacity);
    child<QCheckBox>(panel, "clippingCheck")->setChecked(true);
    EXPECT_TRUE(s.doc.layer(id)->props.clipping);
    child<QCheckBox>(panel, "lockCheck")->setChecked(true);
    EXPECT_TRUE(s.doc.layer(id)->props.locked);
    EXPECT_EQ(s.steps(), 3);
}

TEST(LayerPanel, ButtonsAddDuplicateMergeAndDelete) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    QStringList refused;
    QObject::connect(&panel, &LayerPanel::editRefused, &panel, [&refused](const QString& m) { refused << m; });

    const int count = s.doc.layers().layerCount();
    child<QToolButton>(panel, "newLayerButton")->click();
    EXPECT_EQ(s.doc.layers().layerCount(), count + 1);
    EXPECT_EQ(s.steps(), 1);
    child<QToolButton>(panel, "newFolderButton")->click();
    EXPECT_EQ(s.doc.layers().layerCount(), count + 2);
    EXPECT_TRUE(s.doc.currentLayer()->isFolder());
    child<QToolButton>(panel, "deleteButton")->click();
    EXPECT_EQ(s.doc.layers().layerCount(), count + 1);

    const LayerId before = s.doc.currentLayerId();
    child<QToolButton>(panel, "duplicateButton")->click();
    EXPECT_EQ(s.doc.layers().layerCount(), count + 2);
    EXPECT_NE(s.doc.currentLayerId(), before);
    const int layers = s.doc.layers().layerCount();
    child<QToolButton>(panel, "mergeDownButton")->click();
    EXPECT_EQ(s.doc.layers().layerCount(), layers - 1);
    EXPECT_TRUE(refused.isEmpty());

    s.doc.setCurrentLayer(s.bottom);
    child<QToolButton>(panel, "mergeDownButton")->click();
    ASSERT_EQ(refused.size(), 1);
    EXPECT_EQ(refused.last(), describe(EditError::NothingBelow));
}

namespace {

// Selects rows the way Ctrl+click does.
void selectRows(LayerPanel& panel, const LayerTreeModel& model, std::initializer_list<LayerId> ids) {
    auto* view = child<QTreeView>(panel, "layerTree");
    QItemSelectionModel::SelectionFlags flags = QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows;
    for (const LayerId id : ids) {
        view->selectionModel()->setCurrentIndex(model.indexOf(id), flags);
        flags = QItemSelectionModel::Select | QItemSelectionModel::Rows;
    }
}

}

TEST(LayerPanel, MultiSelectKeepsCurrent) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(model);

    EXPECT_EQ(panel.selectedLayers(), std::vector<LayerId>{s.top});
    selectRows(panel, *model, {s.top, s.bottom});
    EXPECT_EQ(panel.selectedLayers().size(), 2u);
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom);

    auto* view = child<QTreeView>(panel, "layerTree");
    view->selectionModel()->select(model->indexOf(s.bottom), QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
    EXPECT_EQ(panel.selectedLayers(), std::vector<LayerId>{s.top});
    EXPECT_EQ(s.doc.currentLayerId(), s.top);

    view->selectionModel()->select(model->indexOf(s.top), QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
    EXPECT_EQ(panel.selectedLayers(), std::vector<LayerId>{s.top}) << "one layer always stays selected";
    EXPECT_TRUE(view->selectionModel()->isRowSelected(model->indexOf(s.top).row(), {}));
}

TEST(LayerPanel, CtrlShiftClickSelects) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(236), test::px(500));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    const auto clickName = [&](LayerId id, Qt::KeyboardModifiers mods) {
        const QPointF pos = view->visualRect(model->indexOf(id)).center() + QPoint(test::px(40), 0);
        const QPointF global = view->viewport()->mapToGlobal(pos);
        QMouseEvent press(QEvent::MouseButtonPress, pos, global, Qt::LeftButton, Qt::LeftButton, mods);
        QMouseEvent release(QEvent::MouseButtonRelease, pos, global, Qt::LeftButton, Qt::NoButton, mods);
        QCoreApplication::sendEvent(view->viewport(), &press);
        QCoreApplication::sendEvent(view->viewport(), &release);
        QCoreApplication::processEvents();
    };
    const auto selected = [&panel] {
        std::vector<LayerId> ids = panel.selectedLayers();
        std::ranges::sort(ids);
        return ids;
    };
    const auto sorted = [](std::vector<LayerId> ids) {
        std::ranges::sort(ids);
        return ids;
    };

    clickName(s.top, Qt::NoModifier);
    EXPECT_EQ(selected(), sorted({s.top}));
    clickName(s.bottom, Qt::ControlModifier);
    EXPECT_EQ(selected(), sorted({s.top, s.bottom}));
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom);

    clickName(s.bottom, Qt::ControlModifier);
    EXPECT_EQ(selected(), sorted({s.top})) << "a second Ctrl+click takes the row out";
    EXPECT_EQ(s.doc.currentLayerId(), s.top) << "the current layer stays among the selected ones";
    clickName(s.top, Qt::ControlModifier);
    EXPECT_EQ(selected(), sorted({s.top})) << "the last selected row stays";

    clickName(s.inner2, Qt::ShiftModifier);
    EXPECT_EQ(selected(), sorted({s.top, s.folder, s.inner2}));

    clickName(s.inner1, Qt::NoModifier);
    EXPECT_EQ(selected(), sorted({s.inner1})) << "a plain click ends it";
    EXPECT_EQ(s.doc.currentLayerId(), s.inner1);
}

TEST(LayerPanel, DragMovesSeveralInOneStep) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* model = panel.findChild<LayerTreeModel*>();
    selectRows(panel, *model, {s.top, s.bottom});
    s.doc.undoStack()->clear();

    // Into the folder, above its two layers.
    std::unique_ptr<QMimeData> mime(model->mimeData({model->indexOf(s.top), model->indexOf(s.bottom)}));
    ASSERT_TRUE(model->dropMimeData(mime.get(), Qt::MoveAction, 0, 0, model->indexOf(s.folder)));
    EXPECT_EQ(s.children(s.folder), (std::vector<LayerId>{s.inner1, s.inner2, s.bottom, s.top})) << "their order stays";
    EXPECT_EQ(s.children(kNoLayer), std::vector<LayerId>{s.folder});
    EXPECT_EQ(s.steps(), 1);
    EXPECT_EQ(panel.selectedLayers().size(), 2u) << "they stay selected";
    Sample::must(s.doc.undo());
    EXPECT_EQ(s.children(kNoLayer), (std::vector<LayerId>{s.bottom, s.folder, s.top}));

    // A selected folder cannot go inside itself, and what is in it goes with it.
    std::unique_ptr<QMimeData> folderMime(model->mimeData({model->indexOf(s.folder), model->indexOf(s.inner1)}));
    EXPECT_FALSE(model->dropMimeData(folderMime.get(), Qt::MoveAction, 0, 0, model->indexOf(s.folder)));
    ASSERT_TRUE(model->dropMimeData(folderMime.get(), Qt::MoveAction, 0, 0, {}));
    EXPECT_EQ(s.children(kNoLayer), (std::vector<LayerId>{s.bottom, s.top, s.folder}));
    EXPECT_EQ(s.children(s.folder), (std::vector<LayerId>{s.inner1, s.inner2}));
}

TEST(LayerPanel, DroppingLayersWhereTheyAreIsNoStep) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* model = panel.findChild<LayerTreeModel*>();
    s.doc.undoStack()->clear();
    const auto before = s.children(kNoLayer);
    std::unique_ptr<QMimeData> mime(model->mimeData({model->indexOf(s.top), model->indexOf(s.folder)}));
    model->dropMimeData(mime.get(), Qt::MoveAction, 0, 0, {});
    EXPECT_EQ(s.children(kNoLayer), before);
    EXPECT_EQ(s.steps(), 0);
}

namespace {

// The layer list driven by a pen's tablet events or the mouse's, as the window hands them to its viewport.
struct ListDrag {
    QTreeView* view;
    LayerTreeModel* model;
    QPointingDevice stylus{QStringLiteral("test pen"),
                           1,
                           QInputDevice::DeviceType::Stylus,
                           QPointingDevice::PointerType::Pen,
                           QInputDevice::Capability::Position | QInputDevice::Capability::Pressure,
                           1,
                           3};

    QPoint onRow(LayerId id, int dy = 0) const {
        const QRect r = view->visualRect(model->indexOf(id));
        return {r.left() + test::px(120), r.center().y() + dy};  // on the name, clear of the check boxes and the thumbnails
    }
    QPoint topEdgeOf(LayerId id) const { return view->visualRect(model->indexOf(id)).topLeft() + QPoint(test::px(120), 1); }

    // With `asTheAppDoes`, each tablet event the list leaves unaccepted is followed by the mouse event Qt makes from it in the app.
    bool asTheAppDoes = false;
    // The keys held through each event.
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;

    void pen(QEvent::Type type, const QPoint& at) {
        const bool up = type == QEvent::TabletRelease;
        QTabletEvent event(type, &stylus, QPointF(at), QPointF(view->viewport()->mapToGlobal(at)), up ? 0.0 : 0.6, 0, 0, 0, 0, 0, modifiers,
                           Qt::LeftButton, up ? Qt::NoButton : Qt::LeftButton);
        QCoreApplication::sendEvent(view->viewport(), &event);
        if (asTheAppDoes && !event.isAccepted())
            mouse(type == QEvent::TabletPress ? QEvent::MouseButtonPress : up ? QEvent::MouseButtonRelease : QEvent::MouseMove, at);
    }
    void mouse(QEvent::Type type, const QPoint& at) {
        const bool up = type == QEvent::MouseButtonRelease;
        QMouseEvent event(type, QPointF(at), QPointF(view->viewport()->mapToGlobal(at)), Qt::LeftButton, up ? Qt::NoButton : Qt::LeftButton,
                          modifiers);
        QCoreApplication::sendEvent(view->viewport(), &event);
    }
    // Moved with nothing pressed: the pen above the tablet, or the mouse's button up.
    void hover(const QPoint& at, bool withPen) {
        const QPointF global = view->viewport()->mapToGlobal(at);
        QTabletEvent tablet(QEvent::TabletMove, &stylus, QPointF(at), global, 0.0, 0, 0, 0, 0, 0, modifiers, Qt::NoButton, Qt::NoButton);
        QMouseEvent moved(QEvent::MouseMove, QPointF(at), global, Qt::NoButton, Qt::NoButton, modifiers);
        QCoreApplication::sendEvent(view->viewport(), withPen ? static_cast<QEvent*>(&tablet) : &moved);
    }
    // From one point to another in small steps, as a hand moves: the pen's own events, or the mouse's.
    // A tap (from == to) wobbles by a pixel or two on the way, as a pen in the hand does.
    void drag(const QPoint& from, const QPoint& to, bool withPen) {
        const int steps = 12;
        withPen ? pen(QEvent::TabletPress, from) : mouse(QEvent::MouseButtonPress, from);
        for (int i = 1; i <= steps; ++i) {
            const QPoint at = from + (to - from) * i / steps + (from == to ? QPoint(i % 3, i % 2) : QPoint());
            withPen ? pen(QEvent::TabletMove, at) : mouse(QEvent::MouseMove, at);
        }
        withPen ? pen(QEvent::TabletRelease, to) : mouse(QEvent::MouseButtonRelease, to);
        QCoreApplication::processEvents();
    }
};

}

// Feedback: "When using the pen, i cant drag the layers up and down."
TEST(LayerPanel, PenDragsLayers) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);

    // The bottom layer up above the top one: one step.
    s.doc.setCurrentLayer(s.bottom);
    list.drag(list.onRow(s.bottom), list.topEdgeOf(s.top), true);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.top, s.bottom}));
    EXPECT_EQ(s.steps(), 1);
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom) << "it stays the layer in use";

    // And down again, onto the middle of the folder's row: into the folder, at its top.
    list.drag(list.onRow(s.bottom), list.onRow(s.folder), true);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.top}));
    EXPECT_EQ(s.children(s.folder), (Ids{s.inner1, s.inner2, s.bottom}));
    EXPECT_EQ(s.steps(), 2);

    // A row not yet chosen moves too: the pen's press chooses it.
    list.drag(list.onRow(s.inner1), list.topEdgeOf(s.top), true);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.top, s.inner1}));
    EXPECT_EQ(s.steps(), 3);
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_list_after_pen_drags")));

    // Mid-drag the list shows where the row will land: here, between the top row and the folder.
    const QPoint from = list.onRow(s.inner1), between = list.topEdgeOf(s.folder);
    list.pen(QEvent::TabletPress, from);
    for (int i = 1; i <= 12; ++i)
        list.pen(QEvent::TabletMove, from + (between - from) * i / 12);
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_list_pen_dragging")));
    list.pen(QEvent::TabletRelease, between);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.inner1, s.top}));
    EXPECT_EQ(s.steps(), 4);
    Sample::must(s.doc.undo());
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.top, s.inner1}));

    // A tap of the pen moves nothing, nor does a drag that ends where it began.
    list.drag(list.onRow(s.top), list.onRow(s.top), true);
    list.drag(list.onRow(s.top), list.onRow(s.top, test::px(2)), true);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.top, s.inner1}));
    EXPECT_EQ(s.steps(), 4) << "the undone step, and none from the taps";
}

// The pen as the app hands it over: each of its events the list doesn't take followed by the mouse event Qt makes from it. A drag
// still moves the rows, several together and still chosen after; a tap still chooses a row and ticks its visibility box; and the
// next click
// after a drag is a click.
TEST(LayerPanel, PenWithMouseEventsWorks) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    list.asTheAppDoes = true;

    // A tap on a row's name chooses it; a tap on its visibility box hides it and leaves the choice.
    list.drag(list.onRow(s.bottom), list.onRow(s.bottom), true);
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom);
    const QPoint eye = checkBoxOf(*list.view, *list.model, s.top, false);
    list.drag(eye, eye, true);
    EXPECT_FALSE(s.doc.layer(s.top)->props.visible);
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom);
    list.drag(eye, eye, true);
    EXPECT_TRUE(s.doc.layer(s.top)->props.visible);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.bottom, s.folder, s.top})) << "a tap that wobbles on the box moves nothing";
    const int before = s.steps();

    // Two chosen rows, dragged by one of them onto the folder: both go in, in one step, and stay chosen.
    selectRows(panel, *list.model, {s.top, s.bottom});
    const QPoint from = list.onRow(s.top), onFolder = list.onRow(s.folder);
    list.pen(QEvent::TabletPress, from);
    for (int i = 1; i <= 12; ++i)
        list.pen(QEvent::TabletMove, from + (onFolder - from) * i / 12);
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_list_pen_dragging_onto_folder")));
    list.pen(QEvent::TabletRelease, onFolder);
    QCoreApplication::processEvents();
    EXPECT_EQ(s.children(kNoLayer), Ids{s.folder});
    EXPECT_EQ(s.children(s.folder), (Ids{s.inner1, s.inner2, s.bottom, s.top})) << "in their order";
    EXPECT_EQ(s.steps(), before + 1);
    EXPECT_EQ(panel.selectedLayers().size(), 2u) << "both still chosen";

    // The next click, with the mouse, chooses the row clicked.
    list.mouse(QEvent::MouseButtonPress, list.onRow(s.inner1));
    list.mouse(QEvent::MouseButtonRelease, list.onRow(s.inner1));
    EXPECT_EQ(s.doc.currentLayerId(), s.inner1);
    EXPECT_EQ(panel.selectedLayers().size(), 1u);

    // And a drag of one row up, out of the folder, to the top of the list.
    list.drag(list.onRow(s.inner1), list.topEdgeOf(s.folder), true);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.inner1}));
    EXPECT_EQ(s.steps(), before + 2);
}

// Round 5, item 3: greyed while several frames are selected, the panel ignores the pen and the mouse: no row moves or is chosen,
// no visibility or lock box turns and no setting changes. The pen's moves reached the list's own drag though the list was greyed.
TEST(LayerPanel, GreyedIgnoresPenAndMouse) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    list.asTheAppDoes = true;
    s.doc.setCurrentLayer(s.top);
    panel.setFramesSelected(true);
    const Ids order = s.children(kNoLayer);
    list.drag(list.onRow(s.bottom), list.topEdgeOf(s.top), true);
    list.drag(list.onRow(s.bottom), list.topEdgeOf(s.top), false);
    for (const bool lockBox : {false, true}) {
        const QPoint box = checkBoxOf(*list.view, *list.model, s.top, lockBox);
        list.drag(box, box, true);
        list.drag(box, box, false);
    }
    auto* lock = child<QCheckBox>(panel, "lockCheck");
    ASSERT_TRUE(lock);
    for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        const QPointF at = QRectF(lock->rect()).center();
        QMouseEvent e(type, at, lock->mapToGlobal(at), Qt::LeftButton, type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                      Qt::NoModifier);
        QCoreApplication::sendEvent(lock, &e);
    }
    QCoreApplication::processEvents();
    EXPECT_EQ(s.children(kNoLayer), order) << "no row moved";
    EXPECT_TRUE(s.doc.layer(s.top)->props.visible);
    EXPECT_FALSE(s.doc.layer(s.top)->props.locked);
    EXPECT_EQ(s.doc.currentLayerId(), s.top);
    EXPECT_EQ(s.steps(), 0);
}

// While Shift or Ctrl is held, a press on a row only chooses rows: no drag starts from it, with the mouse or the pen, however far
// it moves.
TEST(LayerPanel, HeldKeysStopLayerDrag) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    list.asTheAppDoes = true;
    const Ids order = s.children(kNoLayer);
    for (const Qt::KeyboardModifiers held : {Qt::KeyboardModifiers(Qt::ShiftModifier), Qt::KeyboardModifiers(Qt::ControlModifier)}) {
        list.modifiers = held;
        for (const bool withPen : {false, true}) {
            s.doc.setCurrentLayer(s.bottom);
            list.drag(list.onRow(s.bottom), list.topEdgeOf(s.top), withPen);
            EXPECT_EQ(s.children(kNoLayer), order) << held.toInt() << (withPen ? " pen" : " mouse");
        }
    }
    EXPECT_EQ(s.steps(), 0);
    list.modifiers = Qt::NoModifier;
    list.drag(list.onRow(s.bottom), list.topEdgeOf(s.top), false);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, s.top, s.bottom})) << "without them, the drag as before";
}

// While Shift or Ctrl is held, the card's boxes and fold arrow don't act and a thumbnail doesn't switch to or from the mask: with
// Shift a mask being edited is let go, back to the layer's pixels. Ctrl+click on a thumbnail still selects what it shows.
TEST(LayerPanel, HeldKeysLeaveTheCardAlone) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    s.doc.setCurrentLayer(s.top);
    Sample::must(s.doc.addLayerMask(s.top));
    s.doc.undoStack()->clear();
    QCoreApplication::processEvents();
    const auto click = [view](const QPoint& pos, Qt::KeyboardModifiers mods) {
        const QPointF at(pos), global = view->viewport()->mapToGlobal(at);
        QMouseEvent press(QEvent::MouseButtonPress, at, global, Qt::LeftButton, Qt::LeftButton, mods);
        QCoreApplication::sendEvent(view->viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, at, global, Qt::LeftButton, Qt::NoButton, mods);
        QCoreApplication::sendEvent(view->viewport(), &release);
        QCoreApplication::processEvents();
    };
    const QRect row = view->visualRect(model->indexOf(s.top));
    const int thumb = row.left() + test::px(4) + test::px(18) + test::px(8) + test::px(14), switches = thumb + test::px(40) + test::px(3),
              mask = switches + test::px(14) + test::px(3);
    const QPoint onThumb(thumb + test::px(20), row.center().y()), onMask(mask + test::px(20), row.center().y());
    const QModelIndex folderRow = model->indexOf(s.folder);
    const QRect folderBox = view->visualRect(folderRow);
    const QPoint onArrow(folderBox.left() + test::px(4) + test::px(18) + test::px(8) + test::px(4), folderBox.center().y());
    ASSERT_TRUE(view->isExpanded(folderRow));

    for (const Qt::KeyboardModifiers held : {Qt::KeyboardModifiers(Qt::ShiftModifier), Qt::KeyboardModifiers(Qt::ControlModifier)}) {
        s.doc.setCurrentLayer(s.top);
        for (const bool lockBox : {false, true})
            click(checkBoxOf(*view, *model, s.top, lockBox), held);
        click(QPoint(switches + test::px(7), row.center().y() - test::px(8)), held);
        click(QPoint(switches + test::px(7), row.center().y() + test::px(8)), held);
        click(onArrow, held);
        const LayerProps& p = s.doc.layer(s.top)->props;
        EXPECT_TRUE(p.visible) << held.toInt();
        EXPECT_FALSE(p.locked) << held.toInt();
        EXPECT_TRUE(p.maskEnabled) << held.toInt();
        EXPECT_TRUE(p.maskLinked) << held.toInt();
        EXPECT_TRUE(view->isExpanded(folderRow)) << held.toInt();
    }
    EXPECT_EQ(s.steps(), 0);

    s.doc.setCurrentLayer(s.top);
    s.doc.setMaskTarget(true);
    click(onMask, Qt::ShiftModifier);
    EXPECT_FALSE(s.doc.maskTarget()) << "Shift lets the mask being edited go";
    click(onMask, Qt::ShiftModifier);
    EXPECT_FALSE(s.doc.maskTarget()) << "and doesn't choose it";
    s.doc.setCurrentLayer(s.top);
    s.doc.setMaskTarget(true);
    click(onThumb, Qt::ShiftModifier);
    EXPECT_FALSE(s.doc.maskTarget());

    s.doc.setCurrentLayer(s.top);
    Sample::must(s.doc.fillLayer(s.top, Qt::red));
    click(onThumb, Qt::ControlModifier);
    EXPECT_TRUE(s.doc.selection().has_value()) << "Ctrl+click on the thumbnail selects the layer's opacity";
    EXPECT_FALSE(s.doc.maskTarget());
}

// While Shift or Ctrl is held, wherever the keyboard is, the cards' boxes are drawn as a disabled check box is (Border on
// AlternateBase, the glyphs faded) and a folder's arrow in TextDisabled, with no hover frame; the thumbnails stay as they were.
// The list is drawn again at once while it has the keyboard, not while another widget has it and the pointer is elsewhere.
TEST(LayerPanel, HeldKeysGreyTheBoxes) {
    test::applyTheme();
    Sample s;
    s.doc.setCurrentLayer(s.top);
    Sample::must(s.doc.addLayerMask(s.top));
    s.doc.setMaskTarget(false);
    s.doc.setCurrentLayer(s.bottom);
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.move(test::px(400), test::px(200));  // away from the pointer, which the offscreen screen keeps at its top-left
    panel.setDocument(&s.doc);
    panel.show();
    QLineEdit elsewhere;  // the canvas, say: another widget with the keyboard
    wait(LayerTreeModel::kThumbDelayMs * 3);  // the thumbnails made
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    const auto key = [](QWidget* to, QEvent::Type type, int which) {
        QKeyEvent e(type, which, type == QEvent::KeyPress ? Qt::NoModifier : Qt::KeyboardModifiers(), QString());
        QCoreApplication::sendEvent(to, &e);
    };
    const auto shot = [view] { return view->viewport()->grab().toImage(); };
    // A row at 100 %: 4 px margin, the 16 px box column, an 8 px gap, the 12 px arrow lane, the 40 px thumbnail 4 px back into it,
    // a 4 px gap and the mask's boxes; the boxes 16 px, 2 px apart, round the row's middle.
    const QRect row = view->visualRect(model->indexOf(s.top));
    const QPoint lock = checkBoxOf(*view, *model, s.top, true);
    const QRect lockBox = checkBoxAround(lock);
    const int arrowLane = test::px(4) + test::px(16) + test::px(8);
    const int thumb = row.left() + arrowLane + test::px(12) - test::px(4);
    const QRect thumbBox(thumb, row.center().y() - test::px(40) / 2, test::px(40), test::px(40));
    const QRect maskOn(thumbBox.right() + 1 + test::px(4), row.center().y() - (2 * test::px(16) + test::px(2)) / 2, test::px(16),
                       test::px(16));
    const QRect folderRow = view->visualRect(model->indexOf(s.folder));
    // Up and left of the arrow's middle pixel, which at 75 % is on its sloping side and drawn partly covered: covered whole at
    // every size, pointing right or down.
    const QPoint arrow(folderRow.left() + arrowLane + (test::px(12) - 1) / 2 - 1, folderRow.center().y() - 1);
    const QPoint lockFrame(lockBox.left(), lock.y());  // the box's 1 px frame, on its left side
    const auto hoverOver = [view](const QPoint& at, Qt::KeyboardModifiers keys) {
        QHoverEvent e(QEvent::HoverMove, QPointF(at), QPointF(view->viewport()->mapToGlobal(at)), QPointF(at), keys);
        QCoreApplication::sendEvent(view->viewport(), &e);
    };

    const QImage plain = shot();
    EXPECT_EQ(plain.pixelColor(lock), Theme::color(Theme::Token::Base));
    EXPECT_EQ(plain.pixelColor(arrow), Theme::color(Theme::Token::TextMuted));

    key(&elsewhere, QEvent::KeyPress, Qt::Key_Shift);
    const QImage held = shot();
    EXPECT_EQ(held.pixelColor(lock), Theme::color(Theme::Token::AlternateBase)) << "the empty lock box, as a disabled check box";
    EXPECT_EQ(held.pixelColor(arrow), Theme::color(Theme::Token::TextDisabled));
    EXPECT_NE(held.copy(maskOn), plain.copy(maskOn)) << "the mask's on glyph faded";
    EXPECT_EQ(held.copy(thumbBox), plain.copy(thumbBox)) << "the thumbnail as it was";

    EXPECT_EQ(held.pixelColor(lockFrame), Theme::color(Theme::Token::Border));
    hoverOver(lock, Qt::ShiftModifier);
    EXPECT_EQ(shot().pixelColor(lockFrame), Theme::color(Theme::Token::Border)) << "no hover frame";
    key(&elsewhere, QEvent::KeyRelease, Qt::Key_Shift);
    EXPECT_EQ(shot().pixelColor(lockFrame), Theme::color(Theme::Token::TextMuted)) << "the hover frame back once the key is up";
    hoverOver(QPoint(-1, -1), Qt::NoModifier);
    EXPECT_EQ(shot(), plain);

    key(&elsewhere, QEvent::KeyPress, Qt::Key_Control);
    EXPECT_EQ(shot().pixelColor(lock), Theme::color(Theme::Token::AlternateBase)) << "Ctrl as Shift";
    hoverOver(row.center(), Qt::NoModifier);
    EXPECT_EQ(shot().pixelColor(lock), Theme::color(Theme::Token::Base))
        << "a key let go unheard: the pointer's move over the list says it's up";
    hoverOver(QPoint(-1, -1), Qt::NoModifier);

    // Repainted at once while the panel has the keyboard; not while another widget has it and the pointer is away.
    int paints = 0;
    struct Counter : QObject {
        int* n;
        explicit Counter(int* count) : n(count) {}
        bool eventFilter(QObject*, QEvent* e) override {
            *n += e->type() == QEvent::Paint;
            return false;
        }
    } count(&paints);
    view->viewport()->installEventFilter(&count);
    elsewhere.show();
    elsewhere.activateWindow();
    elsewhere.setFocus();
    QCoreApplication::processEvents();
    ASSERT_TRUE(elsewhere.hasFocus());
    QCoreApplication::processEvents();
    ASSERT_FALSE(panel.underMouse());
    paints = 0;
    key(&elsewhere, QEvent::KeyPress, Qt::Key_Shift);
    QCoreApplication::processEvents();
    EXPECT_EQ(paints, 0) << "the keyboard elsewhere, the pointer away";
    key(&elsewhere, QEvent::KeyRelease, Qt::Key_Shift);
    panel.activateWindow();
    view->setFocus();
    QCoreApplication::processEvents();
    ASSERT_TRUE(view->hasFocus());
    paints = 0;
    key(view, QEvent::KeyPress, Qt::Key_Shift);
    QCoreApplication::processEvents();
    EXPECT_GT(paints, 0);
    key(view, QEvent::KeyRelease, Qt::Key_Shift);
}

// The mouse drags the rows by the same path, inside the list: no window-system drag, the same drop as before.
TEST(LayerPanel, EscapeCancelsMouseDrag) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    EXPECT_TRUE(list.view->dragEnabled());

    s.doc.setCurrentLayer(s.top);
    list.drag(list.onRow(s.top), list.onRow(s.bottom, 6), false);
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.top, s.bottom, s.folder})) << "below the bottom row's middle: under it";
    EXPECT_EQ(s.steps(), 1);

    // Escape during the drag: nothing moves.
    list.mouse(QEvent::MouseButtonPress, list.onRow(s.top));
    for (int dy = 4; dy <= 80; dy += 4)
        list.mouse(QEvent::MouseMove, list.onRow(s.top) + QPoint(0, dy));
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QCoreApplication::sendEvent(list.view, &escape);
    list.mouse(QEvent::MouseButtonRelease, list.onRow(s.folder));
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.top, s.bottom, s.folder}));
    EXPECT_EQ(s.steps(), 1);
}

namespace {

// How many of a region's pixels differ between two pictures of the list.
int differing(const QImage& a, const QImage& b, const QRect& region) {
    int count = 0;
    for (int y = region.top(); y <= region.bottom(); ++y)
        for (int x = region.left(); x <= region.right(); ++x)
            count += a.pixel(x, y) != b.pixel(x, y) ? 1 : 0;
    return count;
}

}

// Dragged below the rows, a layer goes to the bottom of the list, and no picture of it follows the pointer, with the pen and the mouse
// alike.
TEST(LayerPanel, NoPictureFollowsPointer) {
    for (const bool withPen : {true, false}) {
        Sample s;
        LayerPanel panel;
        panel.resize(test::px(320), test::px(600));
        panel.setDocument(&s.doc);
        panel.show();
        QCoreApplication::processEvents();
        ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
        ASSERT_TRUE(list.view && list.model);
        s.doc.setCurrentLayer(s.top);
        QCoreApplication::processEvents();
        QWidget* viewport = list.view->viewport();
        // Room below the rows for the pointer: at a smaller UI size text doesn't shrink quite in step, so the panel is made
        // taller there until the room is as at 100 %.
        if (const int room = viewport->height() - list.view->visualRect(list.model->indexOf(s.bottom)).bottom(); room <= test::px(120)) {
            panel.resize(panel.width(), panel.height() + test::px(120) + 1 - room);
            QCoreApplication::processEvents();
        }
        const QImage still = viewport->grab().toImage();

        // Below the rows, where the list is empty: it stays so, wherever the pointer is.
        const int rowsEnd = list.view->visualRect(list.model->indexOf(s.bottom)).bottom();
        ASSERT_GT(viewport->height() - rowsEnd, test::px(120)) << "room below the rows";
        const QPoint from = list.onRow(s.top), below(from.x(), rowsEnd + test::px(40)), further = below + QPoint(0, test::px(40));
        const auto press = [&](const QPoint& at) {
            withPen ? list.pen(QEvent::TabletPress, at) : list.mouse(QEvent::MouseButtonPress, at);
        };
        const auto move = [&](const QPoint& at) { withPen ? list.pen(QEvent::TabletMove, at) : list.mouse(QEvent::MouseMove, at); };
        press(from);
        for (int i = 1; i <= 12; ++i)
            move(from + (below - from) * i / 12);
        const QImage first = viewport->grab().toImage();
        const QRect atBelow(QPoint(test::px(20), below.y() - test::px(6)), QPoint(test::px(200), below.y() + test::px(6))),
            atFurther = atBelow.translated(0, test::px(40));
        EXPECT_EQ(differing(still, first, atBelow), 0) << (withPen ? "pen" : "mouse");
        move(further);
        const QImage second = viewport->grab().toImage();
        EXPECT_EQ(differing(still, second, atFurther), 0) << (withPen ? "pen" : "mouse");
        withPen ? list.pen(QEvent::TabletRelease, further) : list.mouse(QEvent::MouseButtonRelease, further);
        QCoreApplication::processEvents();
        EXPECT_EQ(s.children(kNoLayer), (Ids{s.top, s.bottom, s.folder})) << "below the rows: the bottom of the list";
        EXPECT_EQ(s.steps(), 1);
        EXPECT_EQ(differing(still, viewport->grab().toImage(), atFurther), 0) << "nor once dropped";
    }
}

// And the list scrolls while the pointer is held at its top or bottom edge, so a layer goes past the rows it shows. Escape
// stops it with the rest of the drag.
TEST(LayerPanel, DragAtEdgeScrolls) {
    Sample s;
    std::vector<LayerId> added;
    s.doc.setCurrentLayer(s.top);
    added.reserve(12);
    for (int i = 0; i < 12; ++i)
        added.push_back(s.doc.addLayer().value());
    s.doc.undoStack()->clear();
    LayerPanel panel;
    panel.resize(test::px(320), test::px(520));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    QScrollBar* bar = list.view->verticalScrollBar();
    ASSERT_GT(bar->maximum(), 0) << "more rows than the list shows";
    const int height = list.view->viewport()->height();
    const auto holdUntil = [](const std::function<bool()>& done) {
        QElapsedTimer clock;
        clock.start();
        while (!done() && clock.elapsed() < 5000)
            wait(20);
    };

    // The top layer with the pen, held at the bottom edge: the list scrolls to its end, and the layer lands there.
    bar->setValue(0);
    const LayerId moved = added.back();
    s.doc.setCurrentLayer(moved);
    QCoreApplication::processEvents();
    const QPoint from = list.onRow(moved), atBottom(from.x(), height - 4);
    list.pen(QEvent::TabletPress, from);
    for (int i = 1; i <= 12; ++i)
        list.pen(QEvent::TabletMove, from + (atBottom - from) * i / 12);
    holdUntil([&] { return bar->value() == bar->maximum(); });
    EXPECT_EQ(bar->value(), bar->maximum()) << "scrolled to the end while held";
    list.pen(QEvent::TabletRelease, atBottom);
    QCoreApplication::processEvents();
    const auto root = s.children(kNoLayer);
    const auto at = std::ranges::find(root, moved) - root.begin();
    EXPECT_LE(at, 1) << "among the bottom rows, past those the list showed";
    EXPECT_EQ(s.steps(), 1);

    // The bottom layer with the mouse, held at the top edge: back to the top, and the layer lands at the top of the list.
    bar->setValue(bar->maximum());
    s.doc.setCurrentLayer(s.bottom);
    QCoreApplication::processEvents();
    const QPoint low = list.onRow(s.bottom), atTop(low.x(), 3);
    list.mouse(QEvent::MouseButtonPress, low);
    for (int i = 1; i <= 12; ++i)
        list.mouse(QEvent::MouseMove, low + (atTop - low) * i / 12);
    holdUntil([&] { return bar->value() == 0; });
    EXPECT_EQ(bar->value(), 0);
    list.mouse(QEvent::MouseButtonRelease, atTop);
    QCoreApplication::processEvents();
    EXPECT_EQ(s.children(kNoLayer).back(), s.bottom) << "at the top of the list";
    EXPECT_EQ(s.steps(), 2);

    // Escape while it scrolls: it stops, and nothing moves.
    bar->setValue(0);
    const auto before = s.children(kNoLayer);
    const QPoint start = list.onRow(s.bottom);
    list.mouse(QEvent::MouseButtonPress, start);
    for (int i = 1; i <= 12; ++i)
        list.mouse(QEvent::MouseMove, start + (atBottom - start) * i / 12);
    wait(400);
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QCoreApplication::sendEvent(list.view, &escape);
    const int stopped = bar->value();
    wait(400);
    EXPECT_EQ(bar->value(), stopped) << "no more scrolling";
    list.mouse(QEvent::MouseButtonRelease, atBottom);
    EXPECT_EQ(s.children(kNoLayer), before);
    EXPECT_EQ(s.steps(), 2);
}

TEST(LayerPanel, ClippedLayerShowsRedBar) {
    test::applyTheme();
    Sample s;
    LayerProps props = s.doc.layer(s.top)->props;
    props.clipping = true;
    Sample::must(s.doc.setLayerProps(s.top, props));
    s.doc.setCurrentLayer(s.bottom);
    LayerPanel panel;
    panel.resize(test::px(236), test::px(500));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    const QImage shot = view->viewport()->grab().toImage();
    const auto edgeColour = [&](LayerId id) {
        const QRect row = view->visualRect(model->indexOf(id));
        return shot.pixelColor(row.left() + test::px(2), row.center().y());
    };
    const QColor clipped = edgeColour(s.top);
    EXPECT_GT(clipped.red(), 200);
    EXPECT_LT(clipped.green(), 100);
    EXPECT_NE(edgeColour(s.folder), clipped);
    EXPECT_NE(edgeColour(s.bottom), clipped);
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_panel_clipped")));
}

TEST(LayerPanel, MultiSelectLeavesFiveButtons) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* model = panel.findChild<LayerTreeModel*>();
    const auto enabled = [&panel](const char* name) { return child<QToolButton>(panel, name)->isEnabled(); };
    const char* const oneLayerOnly[] = {"newLayerButton", "mergeDownButton", "newMaskButton", "applyMaskButton"};

    EXPECT_TRUE(enabled("clearLayerButton"));
    EXPECT_TRUE(enabled("deleteButton"));
    EXPECT_FALSE(enabled("mergeLayersButton")) << "merging needs two layers";
    EXPECT_TRUE(enabled("newLayerButton"));

    selectRows(panel, *model, {s.top, s.bottom});
    EXPECT_TRUE(enabled("clearLayerButton"));
    EXPECT_TRUE(enabled("deleteButton"));
    EXPECT_TRUE(enabled("mergeLayersButton"));
    EXPECT_TRUE(enabled("duplicateButton"));
    EXPECT_TRUE(enabled("newFolderButton"));
    for (const char* name : oneLayerOnly)
        EXPECT_FALSE(enabled(name)) << name;
    EXPECT_FALSE(child<QComboBox>(panel, "blendModeCombo")->isEnabled());
    EXPECT_TRUE(child<QTreeView>(panel, "layerTree")->dragEnabled()) << "several layers drag together";

    selectRows(panel, *model, {s.top});
    EXPECT_FALSE(enabled("mergeLayersButton"));
    EXPECT_TRUE(enabled("newLayerButton"));
    EXPECT_TRUE(child<QComboBox>(panel, "blendModeCombo")->isEnabled());
    EXPECT_TRUE(child<QTreeView>(panel, "layerTree")->dragEnabled());
}

// The Merge Layers button takes a folder chosen alone, and collapses it into one layer.
TEST(LayerPanel, MergeButtonCollapsesFolder) {
    Sample s;
    s.doc.setCurrentLayer(s.folder);
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* merge = child<QToolButton>(panel, "mergeLayersButton");
    ASSERT_TRUE(merge->isEnabled());
    merge->click();
    EXPECT_FALSE(s.doc.layer(s.folder)->isFolder());
    EXPECT_FALSE(s.doc.layer(s.inner1));
    EXPECT_EQ(s.steps(), 1);
    EXPECT_FALSE(merge->isEnabled()) << "a layer alone isn't merged by it";
}

// Duplicate Layer with several layers chosen duplicates each, a folder with what is in it, each copy just above its own layer,
// as one undo step; the copies are chosen afterwards.
TEST(LayerPanel, DuplicateCopiesEveryChosen) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* model = panel.findChild<LayerTreeModel*>();
    selectRows(panel, *model, {s.top, s.folder, s.inner2});
    child<QToolButton>(panel, "duplicateButton")->click();
    EXPECT_EQ(s.steps(), 1);
    const Ids rootIds = s.children(kNoLayer);
    ASSERT_EQ(rootIds.size(), 5u) << "bottom, folder, its copy, top, its copy";
    EXPECT_EQ(rootIds[0], s.bottom);
    EXPECT_EQ(rootIds[1], s.folder);
    EXPECT_EQ(rootIds[3], s.top);
    const LayerNode* folderCopy = s.doc.layer(rootIds[2]);
    ASSERT_TRUE(folderCopy->isFolder());
    EXPECT_EQ(folderCopy->children.size(), 2u) << "the chosen layer inside goes with its folder, not again";
    EXPECT_EQ(s.children(s.folder).size(), 2u);
    EXPECT_EQ(panel.selectedLayers().size(), 2u);
    for (const LayerId id : panel.selectedLayers())
        EXPECT_TRUE(id == rootIds[2] || id == rootIds[4]) << id.value();
    EXPECT_EQ(s.doc.currentLayerId(), rootIds[4]);
    Sample::must(s.doc.undo());
    EXPECT_EQ(s.children(kNoLayer).size(), 3u);
}

// New Layer Folder with several layers chosen puts them in the new folder, which is then the one row chosen, open to show them. With one
// layer chosen the folder is empty.
TEST(LayerPanel, FolderButtonTakesChosen) {
    test::applyTheme();
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(236), test::px(560));
    panel.setDocument(&s.doc);
    panel.show();
    auto* model = panel.findChild<LayerTreeModel*>();
    selectRows(panel, *model, {s.bottom, s.top, s.inner2});
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_panel_folder_before")));
    child<QToolButton>(panel, "newFolderButton")->click();
    const LayerId made = s.doc.currentLayerId();
    ASSERT_TRUE(s.doc.currentLayer()->isFolder());
    EXPECT_EQ(s.children(made), (Ids{s.bottom, s.inner2, s.top}));
    EXPECT_EQ(s.children(kNoLayer), (Ids{s.folder, made}));
    EXPECT_EQ(s.steps(), 1);
    EXPECT_EQ(panel.selectedLayers(), Ids{made});
    EXPECT_TRUE(child<QTreeView>(panel, "layerTree")->isExpanded(model->indexOf(made)));
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_panel_folder_after")));

    child<QToolButton>(panel, "newFolderButton")->click();
    ASSERT_TRUE(s.doc.currentLayer()->isFolder());
    EXPECT_NE(s.doc.currentLayerId(), made);
    EXPECT_TRUE(s.doc.currentLayer()->children.empty());
}

TEST(LayerPanel, ButtonsActOnAllInOneStep) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* model = panel.findChild<LayerTreeModel*>();
    const auto paint = [&s](LayerId id, QRgb colour) {
        s.doc.setCurrentLayer(id);
        Sample::must(s.doc.fillLayer(id, QColor::fromRgba(colour)));
    };
    paint(s.bottom, qRgb(200, 0, 0));
    paint(s.top, qRgb(0, 200, 0));
    s.doc.undoStack()->clear();

    selectRows(panel, *model, {s.top, s.bottom});
    child<QToolButton>(panel, "clearLayerButton")->click();
    EXPECT_TRUE(s.doc.layer(s.top)->pixels.isEmpty());
    EXPECT_TRUE(s.doc.layer(s.bottom)->pixels.isEmpty());
    EXPECT_EQ(s.steps(), 1);
    EXPECT_EQ(panel.selectedLayers().size(), 2u) << "clearing keeps the selection";
    Sample::must(s.doc.undo());
    EXPECT_FALSE(s.doc.layer(s.top)->pixels.isEmpty());
    EXPECT_FALSE(s.doc.layer(s.bottom)->pixels.isEmpty());

    const int count = s.doc.layers().layerCount();
    child<QToolButton>(panel, "mergeLayersButton")->click();
    EXPECT_EQ(s.doc.layers().layerCount(), count - 1);
    EXPECT_FALSE(s.doc.layer(s.top));
    EXPECT_EQ(s.doc.currentLayerId(), s.bottom);
    EXPECT_EQ(panel.selectedLayers(), std::vector<LayerId>{s.bottom});
    Sample::must(s.doc.undo());
    EXPECT_TRUE(s.doc.layer(s.top));

    selectRows(panel, *model, {s.top, s.inner1});
    child<QToolButton>(panel, "deleteButton")->click();
    EXPECT_EQ(s.doc.layers().layerCount(), count - 2);
    EXPECT_FALSE(s.doc.layer(s.top));
    EXPECT_FALSE(s.doc.layer(s.inner1));
    EXPECT_EQ(panel.selectedLayers(), std::vector<LayerId>{s.doc.currentLayerId()});
}

TEST(LayerPanel, ButtonsFitThePanelInTwoRows) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    panel.resize(test::px(236), test::px(500));
    panel.show();
    QCoreApplication::processEvents();
    const auto topOf = [&panel](const char* name) { return child<QToolButton>(panel, name)->geometry().top(); };
    const auto* lastInRow = child<QToolButton>(panel, "deleteButton");
    EXPECT_EQ(topOf("newLayerButton"), topOf("applyMaskButton"));
    EXPECT_EQ(topOf("mergeDownButton"), topOf("deleteButton"));
    EXPECT_GT(topOf("mergeDownButton"), topOf("newLayerButton"));
    EXPECT_LE(lastInRow->geometry().right(), lastInRow->parentWidget()->width());
    EXPECT_LE(panel.minimumSizeHint().width(), test::px(236));
}

TEST(LayerPanel, ScreenshotWithSeveralLayers) {
    test::applyTheme();
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(236), test::px(460));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    selectRows(panel, *panel.findChild<LayerTreeModel*>(), {s.top, s.inner2, s.bottom});
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_panel_several")));
    selectRows(panel, *panel.findChild<LayerTreeModel*>(), {s.top});
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(panel.grab(), QStringLiteral("layer_panel_one")));
}

TEST(LayerPanel, MaskButtonsThumbnailsAndSwitches) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    auto* newMask = child<QToolButton>(panel, "newMaskButton");
    auto* apply = child<QToolButton>(panel, "applyMaskButton");
    ASSERT_TRUE(view && model && newMask && apply);
    const auto click = [view](const QPoint& pos) {
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(pos), QPointF(view->viewport()->mapToGlobal(pos)), Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(view->viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(pos), QPointF(view->viewport()->mapToGlobal(pos)), Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(view->viewport(), &release);
    };

    s.doc.setCurrentLayer(s.top);
    EXPECT_TRUE(newMask->isEnabled());
    EXPECT_FALSE(apply->isEnabled());
    newMask->click();
    ASSERT_TRUE(s.doc.layer(s.top)->mask);
    EXPECT_TRUE(s.doc.maskTarget());
    EXPECT_FALSE(newMask->isEnabled());
    EXPECT_TRUE(apply->isEnabled());
    const QModelIndex index = model->indexOf(s.top);
    EXPECT_TRUE(index.data(Role::MaskTargetRole).toBool());

    const QRect row = view->visualRect(index);
    const int thumb = row.left() + test::px(4) + test::px(18) + test::px(8) + test::px(14), switches = thumb + test::px(40) + test::px(3),
              mask = switches + test::px(14) + test::px(3);
    click(QPoint(thumb + test::px(20), row.center().y()));
    EXPECT_FALSE(s.doc.maskTarget()) << "the layer's thumbnail chooses the layer";
    click(QPoint(mask + test::px(20), row.center().y()));
    EXPECT_TRUE(s.doc.maskTarget()) << "the mask's thumbnail chooses the mask";
    click(QPoint(switches + test::px(7), row.center().y() - test::px(8)));
    EXPECT_FALSE(s.doc.layer(s.top)->props.maskEnabled);
    click(QPoint(switches + test::px(7), row.center().y() + test::px(8)));
    EXPECT_FALSE(s.doc.layer(s.top)->props.maskLinked);
    EXPECT_EQ(s.doc.currentLayerId(), s.top);

    const int layers = s.doc.layers().layerCount();
    child<QToolButton>(panel, "deleteButton")->click();
    EXPECT_FALSE(s.doc.layer(s.top)->mask) << "Delete removes the target mask";
    EXPECT_EQ(s.doc.layers().layerCount(), layers);
    EXPECT_FALSE(s.doc.maskTarget());
    newMask->click();
    apply->click();
    EXPECT_FALSE(s.doc.layer(s.top)->mask);
}

TEST(LayerPanel, DeleteOffForOneLayer) {
    Document doc(QSize(32, 32), Qt::white);
    LayerPanel panel;
    panel.setDocument(&doc);
    auto* remove = child<QToolButton>(panel, "deleteButton");
    EXPECT_FALSE(remove->isEnabled());
    remove->click();
    EXPECT_EQ(doc.layers().layerCount(), 1);
    EXPECT_EQ(doc.undoStack()->count(), 0);

    ASSERT_TRUE(doc.addLayer());
    EXPECT_TRUE(remove->isEnabled());
    remove->click();
    EXPECT_EQ(doc.layers().layerCount(), 1);
    EXPECT_FALSE(remove->isEnabled());
    ASSERT_TRUE(doc.undo());
    EXPECT_TRUE(remove->isEnabled()) << "undo brings the second layer back";
    ASSERT_TRUE(doc.undo());
    EXPECT_FALSE(remove->isEnabled());

    ASSERT_TRUE(doc.addLayerMask(doc.currentLayerId()));
    EXPECT_TRUE(doc.maskTarget());
    EXPECT_TRUE(remove->isEnabled()) << "with the mask as the target, Delete removes the mask";
    remove->click();
    EXPECT_FALSE(doc.currentLayer()->mask);
    EXPECT_FALSE(remove->isEnabled());
}

TEST(LayerPanel, RefusedEditIsReverted) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    QStringList refused;
    QObject::connect(&panel, &LayerPanel::editRefused, &panel, [&refused](const QString& m) { refused << m; });
    auto* bar = child<ValueBar>(panel, "opacityBar");
    s.doc.setPainting(true);
    bar->setValue(10);
    ASSERT_EQ(refused.size(), 1);
    EXPECT_EQ(refused.first(), describe(EditError::StrokeInProgress));
    EXPECT_EQ(bar->value(), 100);
    s.doc.setPainting(false);
}

TEST(LayerPanel, NoDocumentDisablesControls) {
    auto doc = std::make_unique<Document>(QSize(32, 32), Qt::white);
    LayerPanel panel;
    EXPECT_FALSE(child<QToolButton>(panel, "newLayerButton")->isEnabled());
    EXPECT_FALSE(child<QComboBox>(panel, "blendModeCombo")->isEnabled());
    panel.setDocument(doc.get());
    EXPECT_TRUE(child<QToolButton>(panel, "newLayerButton")->isEnabled());
    EXPECT_TRUE(child<QComboBox>(panel, "blendModeCombo")->isEnabled());
    EXPECT_EQ(panel.document(), doc.get());

    doc.reset();
    EXPECT_EQ(panel.document(), nullptr);
    EXPECT_FALSE(child<QToolButton>(panel, "deleteButton")->isEnabled());
    EXPECT_FALSE(child<ValueBar>(panel, "opacityBar")->isEnabled());
    EXPECT_EQ(panel.findChild<LayerTreeModel*>()->rowCount(), 0);

    panel.setDocument(nullptr);
    EXPECT_FALSE(child<QToolButton>(panel, "newLayerButton")->isEnabled());
}

TEST(LayerPanel, SwitchingDocumentsRebindsEverything) {
    Sample a, b;
    LayerPanel panel;
    panel.setDocument(&a.doc);
    panel.setDocument(&b.doc);
    child<ValueBar>(panel, "opacityBar")->setValue(55);
    EXPECT_EQ(b.doc.currentLayer()->props.opacity, 55);
    EXPECT_EQ(a.doc.currentLayer()->props.opacity, 100);
    a.doc.setCurrentLayer(a.bottom);
    EXPECT_EQ(panel.findChild<QTreeView*>()->currentIndex(), panel.findChild<LayerTreeModel*>()->indexOf(b.top));
}

TEST(LayerPanel, IconsLoad) {
    for (const char* name :
         {"layer-new", "folder-new", "layer-duplicate", "layer-delete", "layer-merge-down", "visible", "hidden", "lock", "folder",
          "folder-open", "layer-merge", "layer-clear", "mask-new", "mask-apply", "mask-on-dot", "mask-link", "tool-pencil"}) {
        const QIcon icon(QStringLiteral(":/icons/%1.svg").arg(QString::fromLatin1(name)));
        EXPECT_FALSE(icon.isNull()) << name;
        EXPECT_FALSE(icon.pixmap(24, 24).isNull()) << name;
    }
}

TEST(LayerPanel, SavesAScreenshotOfASampleDocument) {
    test::applyTheme();

    Document doc(QSize(320, 240), QColor(Qt::white));
    const auto add = [&doc](const QString& name, BlendMode mode, int opacity, const QColor& color, const QRect& area) {
        const LayerId id = doc.addLayer().value();
        paintRect(doc, id, area, color);
        setProps(doc, id, [&](LayerProps& p) {
            p.name = name;
            p.mode = mode;
            p.opacity = opacity;
        });
        return id;
    };
    const LayerId background = doc.currentLayerId();
    paintRect(doc, background, QRect(0, 0, 320, 240), QColor(0x8f, 0xc1, 0xe8));
    setProps(doc, background, [](LayerProps& p) { p.name = QStringLiteral("Background"); });
    add(QStringLiteral("Shadow"), BlendMode::Multiply, 75, QColor(0x55, 0x3a, 0x7a), QRect(40, 170, 240, 50));
    const LayerId folder = doc.addFolder().value();
    setProps(doc, folder, [](LayerProps& p) { p.name = QStringLiteral("Character"); });
    const LayerId skin = add(QStringLiteral("Skin"), BlendMode::Normal, 100, QColor(0xf0, 0xc8, 0xa0), QRect(110, 50, 100, 140));
    const LayerId blush = add(QStringLiteral("Blush"), BlendMode::Multiply, 60, QColor(0xff, 0x90, 0xa0), QRect(125, 110, 70, 18));
    const LayerId hair = add(QStringLiteral("Hair"), BlendMode::Normal, 100, QColor(0x5a, 0x34, 0x20), QRect(100, 20, 120, 50));
    const LayerId lines =
        add(QStringLiteral("Line art with a rather long name"), BlendMode::Normal, 100, QColor(0x20, 0x20, 0x28), QRect(100, 18, 120, 6));
    setProps(doc, blush, [](LayerProps& p) { p.clipping = true; });
    setProps(doc, lines, [](LayerProps& p) { p.locked = true; });
    for (const LayerId id : {skin, blush, hair, lines})
        Sample::must(doc.moveLayer(id, folder, 1000));
    doc.setCurrentLayer(folder);
    add(QStringLiteral("Highlights"), BlendMode::Screen, 40, QColor(0xff, 0xf0, 0xb0), QRect(0, 0, 320, 70));
    const LayerId sketch = add(QStringLiteral("Sketch"), BlendMode::Normal, 100, QColor(0x80, 0x80, 0x80), QRect(0, 0, 320, 240));
    setProps(doc, sketch, [](LayerProps& p) { p.visible = false; });
    Sample::must(doc.addLayerMask(hair));
    Sample::must(doc.setSelection(selection::rectangle(doc.size(), QRectF(0, 0, 160, 240), false)));
    Sample::must(doc.clearLayer(hair));
    Sample::must(doc.deselect());
    doc.setCurrentLayer(blush);

    LayerPanel panel;
    panel.setDocument(&doc);
    panel.resize(test::px(300), test::px(640));
    panel.show();
    QCoreApplication::processEvents();
    const QPixmap shot = panel.grab();
    ASSERT_FALSE(shot.isNull());

    EXPECT_TRUE(test::saveScreenshot(shot, QStringLiteral("layer_panel")));
}

// The greyed Layer Effect row is gone, now that layer styles are here, and what it once held stays out of reach.
TEST(LayerPanelEffect, NoLayerEffectRow) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    panel.resize(test::px(260), test::px(600));
    panel.show();
    QCoreApplication::processEvents();
    EXPECT_EQ(panel.findChild<QWidget*>(QStringLiteral("layerEffectExpander")), nullptr);
    EXPECT_EQ(panel.findChild<QWidget*>(QStringLiteral("paperList")), nullptr) << "nothing of the paper texture is left to reach";
    EXPECT_EQ(panel.findChild<QWidget*>(QStringLiteral("paperIntensityBar")), nullptr);
}

// A layer that has a paper texture (from a file made before) keeps it: it is still shown, saved and marked "Pap" in its row.
TEST(LayerPanelEffect, ALayerWithPaperKeepsItAndShowsPap) {
    Sample s;
    LayerProps props = s.doc.layer(s.bottom)->props;
    props.paper.texture = QStringLiteral("Weave");
    ASSERT_TRUE(s.doc.setLayerProps(s.bottom, props, 0));
    LayerTreeModel model;
    model.setDocument(&s.doc);
    EXPECT_TRUE(model.data(model.indexOf(s.bottom), Role::PaperRole).toBool());
    EXPECT_FALSE(model.data(model.indexOf(s.top), Role::PaperRole).toBool());
    EXPECT_EQ(s.doc.layer(s.bottom)->props.paper.texture, QStringLiteral("Weave"));
}

namespace {

void hoverAt(QWidget* viewport, const QPoint& at) {
    QHoverEvent hover(QEvent::HoverMove, QPointF(at), QPointF(viewport->mapToGlobal(at)), QPointF(-1, -1));
    QCoreApplication::sendEvent(viewport, &hover);
    QCoreApplication::processEvents();
}

}

// Feedback (2026-12-16): "a subtle gray border when hovering over a layer that is bigger than the selected blue". The chosen row
// looks the same hovered or not; another row still shows its hover.
TEST(LayerPanel, HoverKeepsChosenRowShape) {
    test::applyTheme();  // the style sheet's row hover, as in the app
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    QWidget* viewport = view->viewport();
    const auto wholeRow = [&](LayerId id) {
        const QRect r = view->visualRect(model->indexOf(id));
        return QRect(0, r.top(), viewport->width(), r.height());
    };
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));  // below the rows: nothing hovered
    const QImage still = viewport->grab().toImage();

    hoverAt(viewport, wholeRow(s.top).center());
    const QImage chosen = viewport->grab().toImage();
    EXPECT_EQ(differing(still, chosen, wholeRow(s.top)), 0) << "the chosen row, hovered";
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_hover_chosen")));

    hoverAt(viewport, wholeRow(s.bottom).center());
    EXPECT_GT(differing(still, viewport->grab().toImage(), wholeRow(s.bottom)), 0) << "another row shows its hover";
}

// Feedback (2026-12-16): "i can see this white border when dragging a layer". Dragged below the rows, the list draws no frame round
// itself; the layer goes under the last row.
TEST(LayerPanel, DragBelowRowsDrawsNoFrame) {
    test::applyTheme();
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    QWidget* viewport = list.view->viewport();
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));
    const QImage still = viewport->grab().toImage();
    const int rowsEnd = list.view->visualRect(list.model->indexOf(s.bottom)).bottom();
    const QPoint below(list.onRow(s.top).x(), rowsEnd + test::px(40));

    list.mouse(QEvent::MouseButtonPress, list.onRow(s.top));
    for (int i = 1; i <= 12; ++i)
        list.mouse(QEvent::MouseMove, list.onRow(s.top) + (below - list.onRow(s.top)) * i / 12);
    QCoreApplication::processEvents();
    const QImage dragging = viewport->grab().toImage();
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_drag_below_rows")));
    // The list's edges, clear of the rows and of the drop bar.
    const int clear = below.y() + test::px(80);
    const int w = viewport->width(), h = viewport->height();
    EXPECT_EQ(differing(still, dragging, QRect(0, h - 2, w, 2)), 0) << "the bottom edge";
    EXPECT_EQ(differing(still, dragging, QRect(0, clear, 2, h - clear)), 0) << "the left edge";
    EXPECT_EQ(differing(still, dragging, QRect(w - 2, clear, 2, h - clear)), 0) << "the right edge";
    EXPECT_GT(differing(still, dragging, QRect(2, rowsEnd + 1, w - 4, 1)), 0) << "a line under the last row, where the layer goes";

    list.mouse(QEvent::MouseButtonRelease, below);
    QCoreApplication::processEvents();
    EXPECT_EQ(s.children(kNoLayer).front(), s.top) << "dropped under the last row, the lowest layer";
}

// Feedback (2026-12-16): "a black outline in the layer preview". The pixels just outside a layer's thumbnail square are its row's
// own fill, whether the row is chosen or not. Inside the square, past the 64 × 48 canvas's top and bottom edges, is Base.
TEST(LayerPanel, ThumbnailHasNoOutline) {
    test::applyTheme();
    Sample s;
    const QColor chosenPaint(0, 200, 0), otherPaint(200, 0, 0);
    paintRect(s.doc, s.top, QRect(0, 0, 64, 48), chosenPaint);
    paintRect(s.doc, s.bottom, QRect(0, 0, 64, 48), otherPaint);
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    QWidget* viewport = view->viewport();
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));  // below the rows: nothing hovered
    const QImage shot = viewport->grab().toImage();
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_thumbnail_no_outline")));

    const auto checkRow = [&](LayerId id, const QColor& paint, const char* which) {
        const QRect row = view->visualRect(model->indexOf(id));
        QRect thumb;
        for (int y = row.top(); y <= row.bottom(); ++y)
            for (int x = row.left(); x <= row.right(); ++x)
                if (shot.pixelColor(x, y) == paint)
                    thumb |= QRect(x, y, 1, 1);
        if (thumb.isEmpty()) {
            ADD_FAILURE() << which << ": no thumbnail found";
            return QColor();
        }
        // The whole picture was found, not an inset of it: a 64 × 48 document's thumbnail is as wide as the thumbnail box, or as the
        // document where the box is wider.
        EXPECT_EQ(thumb.width(), pictureWidth(s.doc)) << which;
        const QColor fill = shot.pixelColor(row.left() + test::px(2), row.center().y());
        const QColor border = Theme::color(Theme::Token::Border);
        const QRect square(thumb.left() - pictureInset(s.doc), row.top() + (row.height() - LayerTreeModel::kThumbSize) / 2,
                           LayerTreeModel::kThumbSize, LayerTreeModel::kThumbSize);
        const QPoint c = thumb.center();
        EXPECT_EQ(shot.pixelColor(c.x(), thumb.top() - 1), Theme::color(Theme::Token::Base)) << which << ": above the canvas";
        EXPECT_EQ(shot.pixelColor(c.x(), thumb.bottom() + 1), Theme::color(Theme::Token::Base)) << which << ": below the canvas";
        const QPoint outside[] = {
            {square.left() - 1, c.y()}, {square.right() + 1, c.y()}, {c.x(), square.top() - 1}, {c.x(), square.bottom() + 1}};
        // The row's fill stops 1 px inside the row (LayerItemDelegate::paint). At 75 % the square is 1 px from the row's top, so the
        // pixel above it is the row's own edge and not its fill; at 100 % and 150 % all four are in the fill.
        const QRect filled = row.adjusted(0, 1, 0, -1);
        for (const QPoint& at : outside) {
            if (filled.contains(at))
                EXPECT_EQ(shot.pixelColor(at), fill) << which << " at " << at.x() << "," << at.y();
            EXPECT_NE(shot.pixelColor(at), border) << which << " at " << at.x() << "," << at.y();
        }
        if (Theme::scaledF(1.0) >= 1.0)
            EXPECT_TRUE(std::ranges::all_of(outside, [&](const QPoint& at) { return filled.contains(at); }))
                << which << ": all four checked";
        return fill;
    };
    EXPECT_EQ(checkRow(s.top, chosenPaint, "chosen"), Theme::color(Theme::Token::Selected));
    checkRow(s.bottom, otherPaint, "not chosen");
}

// A mask's thumbnail has no Border frame either, as the layer's: Base round the picture in its square. The red frame stays on the
// mask being painted, the one sign of it in the row.
TEST(LayerPanel, MaskThumbHasNoOutline) {
    test::applyTheme();
    Sample s;
    const QColor maskGrey(77, 77, 77);  // a mask value no theme colour has, so the picture is found by it
    for (const LayerId id : {s.bottom, s.top}) {
        s.doc.setCurrentLayer(id);
        Sample::must(s.doc.addLayerMask(id));
        Sample::must(s.doc.fillLayer(id, maskGrey));  // on the mask, its target
    }
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    ASSERT_TRUE(s.doc.maskTarget());
    QWidget* viewport = view->viewport();
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));  // below the rows: nothing hovered
    const QImage shot = viewport->grab().toImage();
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_mask_thumbnail_no_outline")));

    const QColor frame = QColor::fromRgba(Theme::kMaskFrame), border = Theme::color(Theme::Token::Border),
                 base = Theme::color(Theme::Token::Base);
    const auto checkRow = [&](LayerId id, const char* which) {
        const QRect row = view->visualRect(model->indexOf(id));
        QRect mask;
        int framePixels = 0;
        for (int y = row.top(); y <= row.bottom(); ++y)
            for (int x = row.left(); x <= row.right(); ++x) {
                mask |= shot.pixelColor(x, y) == maskGrey ? QRect(x, y, 1, 1) : QRect();
                framePixels += shot.pixelColor(x, y) == frame;
            }
        if (mask.isEmpty()) {
            ADD_FAILURE() << which << ": no mask thumbnail found";
            return framePixels;
        }
        const QPoint c = mask.center();
        const QPoint around[] = {{mask.left() - 1, c.y()}, {mask.right() + 1, c.y()}, {c.x(), mask.top() - 1}, {c.x(), mask.bottom() + 1}};
        for (const QPoint& at : around)
            EXPECT_NE(shot.pixelColor(at), border) << which << " at " << at.x() << "," << at.y();
        if (framePixels == 0) {
            // Unframed, a 64 × 48 document's whole mask shows, as wide as the square (or the document), with Base above and below it.
            EXPECT_EQ(mask.width(), pictureWidth(s.doc)) << which;
            EXPECT_EQ(shot.pixelColor(c.x(), mask.top() - 1), base) << which << ": above the mask";
            EXPECT_EQ(shot.pixelColor(c.x(), mask.bottom() + 1), base) << which << ": below the mask";
        }
        return framePixels;
    };
    EXPECT_GT(checkRow(s.top, "painted"), 0) << "the mask being painted keeps its red frame";
    EXPECT_EQ(checkRow(s.bottom, "not painted"), 0);
}

// The row's check boxes (2026-12-17), in the eye's and the pencil's place: the top one shows and hides the layer, the bottom one
// locks and unlocks it, each click one undo step, and neither chooses the row. The lock box and the "Lock" check box above the list
// show the current layer's lock, whichever of them turned it.
TEST(LayerPanel, RowBoxesHideAndLock) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    auto* lockCheck = child<QCheckBox>(panel, "lockCheck");
    ASSERT_TRUE(list.view && list.model && lockCheck);
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    const auto click = [&list](const QPoint& at) {
        list.mouse(QEvent::MouseButtonPress, at);
        list.mouse(QEvent::MouseButtonRelease, at);
        QCoreApplication::processEvents();
    };
    const auto box = [&list](LayerId id, bool lock) { return checkBoxOf(*list.view, *list.model, id, lock); };

    click(box(s.bottom, false));
    EXPECT_FALSE(s.doc.layer(s.bottom)->props.visible);
    EXPECT_EQ(s.steps(), 1);
    click(box(s.bottom, false));
    EXPECT_TRUE(s.doc.layer(s.bottom)->props.visible);
    EXPECT_EQ(s.steps(), 2);

    click(box(s.top, true));
    EXPECT_TRUE(s.doc.layer(s.top)->props.locked);
    EXPECT_EQ(s.steps(), 3) << "one undo step";
    EXPECT_TRUE(lockCheck->isChecked()) << "the Lock check box follows the row's box";
    s.doc.undoStack()->undo();
    QCoreApplication::processEvents();
    EXPECT_FALSE(s.doc.layer(s.top)->props.locked) << "undone in one step";
    EXPECT_FALSE(lockCheck->isChecked());

    lockCheck->setChecked(true);
    QCoreApplication::processEvents();
    EXPECT_TRUE(list.model->data(list.model->indexOf(s.top), Role::LockedRole).toBool()) << "the row's box follows the Lock check box";
    click(box(s.top, true));
    EXPECT_FALSE(s.doc.layer(s.top)->props.locked);
    EXPECT_FALSE(lockCheck->isChecked());

    click(box(s.bottom, true));
    EXPECT_TRUE(s.doc.layer(s.bottom)->props.locked) << "another row's box locks that layer";
    EXPECT_FALSE(lockCheck->isChecked()) << "the Lock check box still shows the current layer's lock";
    click(box(s.folder, true));
    EXPECT_TRUE(s.doc.layer(s.folder)->props.locked) << "a folder locks as the Lock check box locks it";
    EXPECT_EQ(s.doc.currentLayerId(), s.top) << "no click on a box chose its row";
    EXPECT_EQ(panel.selectedLayers().size(), 1u);
}

// A press on a check box takes it: dragged from there over another row, with the mouse or the pen, no row moves and none is chosen,
// though the press was on the chosen row, which a drag would move.
TEST(LayerPanel, BoxPressStartsNoDrag) {
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    list.asTheAppDoes = true;
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    const Ids order = s.children(kNoLayer);
    for (const bool lock : {false, true}) {
        for (const bool withPen : {false, true}) {
            list.drag(checkBoxOf(*list.view, *list.model, s.top, lock), list.onRow(s.bottom), withPen);
            EXPECT_EQ(s.children(kNoLayer), order) << (lock ? "lock" : "visibility") << (withPen ? ", pen" : ", mouse");
            EXPECT_EQ(s.doc.currentLayerId(), s.top) << (lock ? "lock" : "visibility") << (withPen ? ", pen" : ", mouse");
        }
    }
    EXPECT_TRUE(s.doc.layer(s.top)->props.visible) << "turned twice";
    EXPECT_FALSE(s.doc.layer(s.top)->props.locked) << "turned twice";
    EXPECT_EQ(s.steps(), 4) << "a step for each press, none for the moves";
}

// "to the link and other button ... make them look like the visibility and lock buttons. Shift the layer preview to the left to make
// space for the new buttons": the mask's on and link switches are 16 px check boxes stacked as the visibility and lock boxes are, the
// layer's thumbnail 4 px further left, the mask's thumbnail and the name where they were. Each box turns its switch, is framed when
// hovered, and a press on it starts no drag.
TEST(LayerPanel, MaskSwitchesAreCheckBoxes) {
    test::applyTheme();
    Sample s;  // 64 × 48: Base above and below each picture in its square
    s.doc.setCurrentLayer(s.top);
    Sample::must(s.doc.addLayerMask(s.top));
    setProps(s.doc, s.top, [](LayerProps& p) {
        p.maskEnabled = false;
        p.maskLinked = false;
    });
    s.doc.setMaskTarget(false);  // the layer chosen, so no red frame covers the mask's square
    s.doc.undoStack()->clear();
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    QWidget* viewport = list.view->viewport();
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));  // below the rows: nothing hovered
    const QImage shot = viewport->grab().toImage();
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_mask_boxes_off")));

    // Where the row's parts start, the design's lengths each at the UI size: the margin, the check box column, the gap after it, the
    // arrow's lane less the 4 px the thumbnail moved left; then the thumbnail, a gap, a 12 px switch (16 px box less the 4) and a gap.
    const QRect row = list.view->visualRect(list.model->indexOf(s.top));
    const int thumb = row.left() + test::px(4) + test::px(16) + test::px(8) + test::px(12) - test::px(4);
    const int boxes = thumb + LayerTreeModel::kThumbSize + test::px(4);
    const int mask = row.left() + test::px(4) + test::px(16) + test::px(8) + test::px(12) + LayerTreeModel::kThumbSize + test::px(4) +
                     test::px(12) + test::px(4);
    const QColor base = Theme::color(Theme::Token::Base), frame = Theme::color(Theme::Token::BorderStrong);
    const auto firstBase = [&](int from) {
        for (int x = from; x <= row.right(); ++x)
            for (int y = row.top(); y <= row.bottom(); ++y)
                if (shot.pixelColor(x, y) == base)
                    return x;
        return -1;
    };
    EXPECT_EQ(firstBase(row.left() + test::px(30)), thumb) << "the layer's thumbnail, 4 px left";
    EXPECT_EQ(firstBase(boxes + test::px(16)), mask) << "the mask's thumbnail, where it was";

    // Each mask box's frame, measured from its middle as the visibility and lock boxes' are.
    const QPoint visible = checkBoxOf(*list.view, *list.model, s.top, false), lock = checkBoxOf(*list.view, *list.model, s.top, true);
    const QPoint maskOn(boxes + test::px(8), visible.y()), maskLink(boxes + test::px(8), lock.y());
    const auto frameOf = [&](const QPoint& middle) {
        const auto edge = [&](QPoint step) {
            QPoint at = middle;
            while (shot.rect().contains(at) && shot.pixelColor(at) != frame)
                at += step;
            while (shot.rect().contains(at + step) && shot.pixelColor(at + step) == frame)
                at += step;
            return at;
        };
        return QRect(QPoint(edge({-1, 0}).x(), edge({0, -1}).y()), QPoint(edge({1, 0}).x(), edge({0, 1}).y()));
    };
    const QRect onBox = frameOf(maskOn), linkBox = frameOf(maskLink), visibleBox = frameOf(visible), lockBox = frameOf(lock);
    EXPECT_EQ(onBox, QRect(QPoint(boxes, visibleBox.top()), visibleBox.size())) << "the mask on box, beside the visibility box";
    EXPECT_EQ(linkBox, QRect(QPoint(boxes, lockBox.top()), lockBox.size())) << "the link box, beside the lock box";

    // Hovering one box frames it and no other.
    const QImage onRow = [&] {
        hoverAt(viewport, QPoint(row.left() + test::px(200), row.center().y()));  // on the row's name: the row hovered, no box
        return viewport->grab().toImage();
    }();
    for (const QPoint& hovered : {maskOn, maskLink}) {
        hoverAt(viewport, hovered);
        const QImage now = viewport->grab().toImage();
        for (const QPoint& box : {visible, lock, maskOn, maskLink})
            EXPECT_EQ(differing(onRow, now, checkBoxAround(box)) > 0, box == hovered)
                << "hovering " << hovered.x() << "," << hovered.y() << ", the box at " << box.x() << "," << box.y();
    }

    // A click on each turns its switch on, ticking it; a press dragged to another row moves nothing and turns it back.
    list.drag(maskOn, maskOn, false);
    EXPECT_TRUE(s.doc.layer(s.top)->props.maskEnabled);
    list.drag(maskLink, maskLink, false);
    EXPECT_TRUE(s.doc.layer(s.top)->props.maskLinked);
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));
    EXPECT_GT(differing(shot, viewport->grab().toImage(), checkBoxAround(maskOn)), 0) << "the mask on box, ticked";
    EXPECT_GT(differing(shot, viewport->grab().toImage(), checkBoxAround(maskLink)), 0) << "the link box, ticked";
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_mask_boxes_on")));
    const Ids order = s.children(kNoLayer);
    list.asTheAppDoes = true;
    for (const bool withPen : {false, true}) {
        list.drag(withPen ? maskLink : maskOn, list.onRow(s.bottom), withPen);
        EXPECT_EQ(s.children(kNoLayer), order) << (withPen ? "pen" : "mouse");
        EXPECT_EQ(s.doc.currentLayerId(), s.top) << (withPen ? "pen" : "mouse");
    }
    EXPECT_FALSE(s.doc.layer(s.top)->props.maskEnabled);
    EXPECT_FALSE(s.doc.layer(s.top)->props.maskLinked);
    EXPECT_EQ(s.steps(), 4) << "a step for each press, none for the moves";
}

// "To the new buttons, add tooltips when hovering over them so users know what they are": each of a row's four check boxes shows a tip
// in the app's tip style while the pointer is over it, saying "folder" on a folder's row; off the boxes the row shows none, as before.
constexpr int kTipFadeMs = 2000;  // ms: longest a hidden tip is waited for to go, well past Qt's moment
constexpr int kTipPollMs = 20;    // ms: how often it is looked at meanwhile

TEST(LayerPanel, RowBoxesShowTips) {
    Sample s;
    s.doc.setCurrentLayer(s.top);
    Sample::must(s.doc.addLayerMask(s.top));
    s.doc.undoStack()->clear();
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    QWidget* viewport = list.view->viewport();
    const auto tipAt = [viewport](const QPoint& at) {
        QToolTip::showText(QPoint(), QString());
        QHelpEvent help(QEvent::ToolTip, at, viewport->mapToGlobal(at));
        QCoreApplication::sendEvent(viewport, &help);
        return QToolTip::isVisible() ? QToolTip::text() : QString();
    };
    const auto tip = [](const QString& text) { return components::tipHtml(text); };
    const QPoint visible = checkBoxOf(*list.view, *list.model, s.top, false), lock = checkBoxOf(*list.view, *list.model, s.top, true);
    // The mask's boxes, beside the layer's thumbnail (MaskSwitchesAreCheckBoxes).
    const int boxes = list.view->visualRect(list.model->indexOf(s.top)).left() + test::px(4) + test::px(16) + test::px(8) + test::px(12) -
                      test::px(4) + LayerTreeModel::kThumbSize + test::px(4) + test::px(8);
    // Off the boxes first: a tip shown stays up a moment after it is hidden, so these start with none up.
    QElapsedTimer fading;
    fading.start();
    while (QToolTip::isVisible() && fading.elapsed() < kTipFadeMs)
        wait(kTipPollMs);
    ASSERT_FALSE(QToolTip::isVisible()) << "a tip from before";
    for (const QPoint& off : {list.onRow(s.top), list.onRow(s.folder), QPoint(boxes, list.onRow(s.top).y())})
        EXPECT_EQ(tipAt(off), QString()) << "off the boxes, at " << off.x() << "," << off.y();
    EXPECT_EQ(tipAt(QPoint(viewport->width() / 2, viewport->height() - 1)), QString()) << "below the rows";

    EXPECT_EQ(tipAt(visible), tip(QStringLiteral("Show or hide this layer")));
    EXPECT_EQ(tipAt(lock), tip(QStringLiteral("Lock this layer so it can't be changed")));
    EXPECT_EQ(tipAt({boxes, visible.y()}), tip(QStringLiteral("Turn the layer mask on or off")));
    EXPECT_EQ(tipAt({boxes, lock.y()}), tip(QStringLiteral("Link the mask to the layer, so moving the layer moves the mask")));
    EXPECT_EQ(tipAt(checkBoxOf(*list.view, *list.model, s.folder, false)), tip(QStringLiteral("Show or hide this folder")));
    EXPECT_EQ(tipAt(checkBoxOf(*list.view, *list.model, s.folder, true)), tip(QStringLiteral("Lock this folder so it can't be changed")));
    QToolTip::showText(QPoint(), QString());
}

// A new layer or folder is shown and unlocked: its visibility box ticked, its lock box not.
TEST(LayerPanel, NewLayerIsVisibleUnlocked) {
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(model);
    for (const LayerId id : {s.doc.addLayer().value(), s.doc.addFolder().value()}) {
        EXPECT_TRUE(model->data(model->indexOf(id), Role::VisibleRole).toBool());
        EXPECT_FALSE(model->data(model->indexOf(id), Role::LockedRole).toBool());
    }
}

namespace {

constexpr double kHiddenOpacity = 0.15;  // LayerPanel.cpp's kHiddenRowOpacity, as asked for

// Whether a thumbnail's pixel, painted `paint` on the layer, is drawn at 15 % as a hidden row's is: its square's Base over the row's
// fill, its checkerboard over that, then its picture, each at 15 %. In premultiplied colour, alpha too: the list's own background is
// see-through in a grab, the panel's showing through in the app. The row's fill is read at its left edge, clear of the boxes.
bool fadedTo15(const QImage& shot, const QRect& row, const QPoint& at, const QColor& paint) {
    constexpr int kTolerance = 3;  // per channel: the painter's 8-bit opacity and blending round
    const QImage premultiplied = shot.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const QRgb fill = premultiplied.pixel(row.left() + test::px(2), row.center().y());
    const auto over = [](QRgb under, QRgb opaque, double a) {
        const auto channel = [a](int u, int t) { return static_cast<int>(std::lround(u + (t - u) * a)); };
        return qRgba(channel(qRed(under), qRed(opaque)), channel(qGreen(under), qGreen(opaque)), channel(qBlue(under), qBlue(opaque)),
                     channel(qAlpha(under), qAlpha(opaque)));
    };
    const auto closeTo = [](QRgb a, QRgb b) {
        return std::abs(qRed(a) - qRed(b)) <= kTolerance && std::abs(qGreen(a) - qGreen(b)) <= kTolerance &&
               std::abs(qBlue(a) - qBlue(b)) <= kTolerance && std::abs(qAlpha(a) - qAlpha(b)) <= kTolerance;
    };
    const QRgb drawn = premultiplied.pixel(at);
    const QRgb square = over(fill, Theme::color(Theme::Token::Base).rgb(), kHiddenOpacity);  // the thumbnail's square, under the canvas
    const QRgb onLight = over(over(square, Theme::kCheckerLight, kHiddenOpacity), paint.rgb(), kHiddenOpacity);
    const QRgb onDark = over(over(square, Theme::kCheckerDark, kHiddenOpacity), paint.rgb(), kHiddenOpacity);
    const bool faded = closeTo(drawn, onLight) || closeTo(drawn, onDark);
    EXPECT_TRUE(faded) << std::hex << drawn << " is neither " << onLight << " nor " << onDark;
    return faded;
}

// The pixels of a row painted `paint`: its thumbnail's picture. Only the part of the row in the picture is read: a row more than two
// folders deep runs on past the list's right edge.
QRect pixelsOf(const QImage& shot, const QRect& row, const QColor& paint) {
    const QRect area = row & shot.rect();
    QRect found;
    for (int y = area.top(); y <= area.bottom(); ++y)
        for (int x = area.left(); x <= area.right(); ++x)
            if (shot.pixelColor(x, y) == paint)
                found |= QRect(x, y, 1, 1);
    return found;
}

// The most opaque pixel of an area of the list's grab, whose own background is see-through: for text, its most covered pixel at full
// strength, or at the opacity it is drawn at.
int strongestAlpha(const QImage& shot, const QRect& area) {
    const QImage premultiplied = shot.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const QRect inside = area & premultiplied.rect();
    int strongest = 0;
    for (int y = inside.top(); y <= inside.bottom(); ++y)
        for (int x = inside.left(); x <= inside.right(); ++x)
            strongest = std::max(strongest, qAlpha(premultiplied.pixel(x, y)));
    return strongest;
}

}

// Feedback (2026-12-17): tried at 35 % and 45 %, "I want the hidden layers to have 15% opacity instead, they are too light". A hidden
// row's thumbnail is drawn at 15 %: its square's Base over the row's fill, its checkerboard over that, then its picture, each at
// 15 %. Its check boxes are drawn whole.
TEST(LayerPanel, HiddenRowFadesTo15) {
    test::applyTheme();
    Sample s;
    const QColor paint(200, 0, 0);
    paintRect(s.doc, s.bottom, QRect(0, 0, 64, 48), paint);
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    QWidget* viewport = view->viewport();
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));  // below the rows: nothing hovered
    const QRect row = view->visualRect(model->indexOf(s.bottom));
    const QImage shown = viewport->grab().toImage();
    const QRect thumb = pixelsOf(shown, row, paint);
    ASSERT_FALSE(thumb.isEmpty());

    setProps(s.doc, s.bottom, [](LayerProps& p) { p.visible = false; });
    QCoreApplication::processEvents();
    const QImage hidden = viewport->grab().toImage();
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_hidden_row")));
    fadedTo15(hidden, row, thumb.center(), paint);

    const QPoint lock = checkBoxOf(*view, *model, s.bottom, true);
    EXPECT_EQ(differing(shown, hidden, checkBoxAround(lock)), 0) << "the unticked lock box, drawn the same hidden or shown";
}

// A check box shows the style's hover frame while the pointer is on it, and only that box does.
TEST(LayerPanel, BoxHoverFramesOnlyThatBox) {
    test::applyTheme();
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    QWidget* viewport = view->viewport();
    const QPoint eye = checkBoxOf(*view, *model, s.bottom, false), lock = checkBoxOf(*view, *model, s.bottom, true);
    const auto around = checkBoxAround;
    const QRect row = view->visualRect(model->indexOf(s.bottom));

    hoverAt(viewport, QPoint(row.left() + test::px(120), row.center().y()));  // on the row's name: the row hovered, no box
    const QImage onRow = viewport->grab().toImage();
    hoverAt(viewport, lock);
    const QImage onLock = viewport->grab().toImage();
    EXPECT_TRUE(test::saveScreenshot(viewport->grab(), QStringLiteral("layer_lock_box_hovered")));
    hoverAt(viewport, eye);
    const QImage onEye = viewport->grab().toImage();

    EXPECT_GT(differing(onRow, onLock, around(lock)), 0) << "the lock box, hovered";
    EXPECT_EQ(differing(onRow, onLock, around(eye)), 0) << "the visibility box, while the lock box is hovered";
    EXPECT_GT(differing(onRow, onEye, around(eye)), 0) << "the visibility box, hovered";
    EXPECT_EQ(differing(onRow, onEye, around(lock)), 0) << "the lock box, while the visibility box is hovered";
}

// "Make the lock and visibility buttons a little bit bigger, and shift them to the right by 5px": each box is 16 px square at 100 %,
// its frame crisp in BorderStrong, its left edge 4 + 5 px in from the row's.
TEST(LayerPanel, CheckBoxesBiggerAndShifted) {
    test::applyTheme();
    Sample s;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&s.doc);
    panel.show();
    s.doc.setCurrentLayer(s.top);
    QCoreApplication::processEvents();
    auto* view = child<QTreeView>(panel, "layerTree");
    auto* model = panel.findChild<LayerTreeModel*>();
    ASSERT_TRUE(view && model);
    QWidget* viewport = view->viewport();
    hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));  // below the rows: nothing hovered
    const QImage shot = viewport->grab().toImage();
    const QColor frame = Theme::color(Theme::Token::BorderStrong);
    const QRect row = view->visualRect(model->indexOf(s.bottom));
    const QPoint middle = checkBoxOf(*view, *model, s.bottom, true);  // the lock box, unticked: nothing drawn inside it
    // The frame's outer pixel, going one way from the box's middle: past the inside, then across the frame (2 px wide at 150 %).
    const auto edge = [&](QPoint step) {
        QPoint at = middle;
        while (shot.rect().contains(at) && shot.pixelColor(at) != frame)
            at += step;
        while (shot.rect().contains(at + step) && shot.pixelColor(at + step) == frame)
            at += step;
        return at;
    };
    const int left = edge({-1, 0}).x(), right = edge({1, 0}).x(), top = edge({0, -1}).y(), bottom = edge({0, 1}).y();
    EXPECT_EQ(left, row.left() + test::px(4) + test::px(5)) << "its left edge";
    EXPECT_EQ(right - left + 1, test::px(16)) << "its width";
    EXPECT_EQ(bottom - top + 1, test::px(16)) << "its height";
    const int gap = test::px(2);  // between the visibility box's frame and the lock box's
    EXPECT_NE(shot.pixelColor(middle.x(), top - 1), frame) << "the gap above the lock box";
    EXPECT_NE(shot.pixelColor(middle.x(), top - gap), frame) << "the gap above the lock box";
    EXPECT_EQ(shot.pixelColor(middle.x(), top - gap - 1), frame) << "the visibility box's frame, 2 px above";
}

// "layer previews should always have the same amount of background regardless of the canvas size": a tall or a wide canvas's empty
// layer fills its whole thumbnail square, the canvas's checkerboard in the middle and Base past the canvas's edges.
TEST(LayerPanel, ThumbnailFillsItsSquare) {
    test::applyTheme();
    for (const bool tall : {true, false}) {
        Document doc(tall ? QSize(20, 80) : QSize(80, 20), Qt::white);
        const LayerId background = doc.currentLayerId();
        const LayerId empty = doc.addLayer().value();
        LayerPanel panel;
        panel.resize(test::px(320), test::px(600));
        panel.setDocument(&doc);
        panel.show();
        doc.setCurrentLayer(background);
        QCoreApplication::processEvents();
        auto* view = child<QTreeView>(panel, "layerTree");
        auto* model = panel.findChild<LayerTreeModel*>();
        ASSERT_TRUE(view && model);
        QWidget* viewport = view->viewport();
        hoverAt(viewport, QPoint(viewport->width() / 2, viewport->height() - 1));  // below the rows: nothing hovered
        const QImage shot = viewport->grab().toImage();
        EXPECT_TRUE(test::saveScreenshot(panel.grab(), tall ? QStringLiteral("layer_thumb_tall") : QStringLiteral("layer_thumb_wide")));

        // The square: every Base pixel in the row past the check boxes.
        const QColor base = Theme::color(Theme::Token::Base);
        const QRect row = view->visualRect(model->indexOf(empty));
        QRect square;
        for (int y = row.top(); y <= row.bottom(); ++y)
            for (int x = row.left() + test::px(30); x <= row.right(); ++x)
                if (shot.pixelColor(x, y) == base)
                    square |= QRect(x, y, 1, 1);
        const char* which = tall ? "tall" : "wide";
        EXPECT_EQ(square.size(), QSize(LayerTreeModel::kThumbSize, LayerTreeModel::kThumbSize)) << which;
        const QPoint c = square.center();
        const QPoint edges[] = {tall ? QPoint(square.left(), c.y()) : QPoint(c.x(), square.top()),
                                tall ? QPoint(square.right(), c.y()) : QPoint(c.x(), square.bottom())};
        for (const QPoint& at : edges)
            EXPECT_EQ(shot.pixelColor(at), base) << which << " at " << at.x() << "," << at.y();
        const QRgb middle = shot.pixel(c);
        EXPECT_TRUE(middle == Theme::kCheckerLight || middle == Theme::kCheckerDark) << which << ": the checkerboard in the middle";
    }
}

namespace {

// root (bottom → top): bottom, then a folder in a folder, `levels` deep, with a layer in the deepest, then `more` layers at the top
// level (to make the list taller than the panel). rows[d] is the row `d` folders deep: the folders, then the layer.
struct Nested {
    Document doc{QSize(64, 48), Qt::white};
    LayerId bottom;
    std::vector<LayerId> rows;

    explicit Nested(int levels, int more = 0) {
        bottom = doc.currentLayerId();
        LayerId parent = kNoLayer;
        for (int d = 0; d <= levels; ++d) {
            const LayerId id = d < levels ? doc.addFolder().value() : doc.addLayer().value();
            if (parent)
                Sample::must(doc.moveLayer(id, parent, 0));
            rows.push_back(id);
            parent = id;
        }
        doc.setCurrentLayer(bottom);
        for (int i = 0; i < more; ++i)
            EXPECT_TRUE(doc.addLayer().ok());
        doc.undoStack()->clear();
    }
};

// A layer panel as wide as the dock's column, 214 px at 100 %, showing `doc` with nothing hovered.
struct NestedPanel {
    LayerPanel panel;
    QTreeView* view = nullptr;
    LayerTreeModel* model = nullptr;

    explicit NestedPanel(Document& doc, int width = test::px(214)) {
        panel.resize(width, test::px(600));
        panel.setDocument(&doc);
        panel.show();
        QCoreApplication::processEvents();
        view = child<QTreeView>(panel, "layerTree");
        model = panel.findChild<LayerTreeModel*>();
    }
    QWidget* viewport() const { return view->viewport(); }
    // The row's box: the list's row, moved in by 16 px for each folder it is inside. Up to two folders deep shown, as wide as the list
    // less that; deeper, while the list scrolls sideways, every row as wide as the list.
    QRect box(LayerId id) const {
        const int depth = depthOf(*model, id);
        const QRect row = view->visualRect(model->indexOf(id));
        const bool scrolls = view->horizontalScrollBar()->maximum() > 0;
        return {row.left() + depth * test::px(16), row.top(), viewport()->width() - (scrolls ? 0 : depth * test::px(16)), row.height()};
    }
    QImage shot() const {
        hoverAt(viewport(), QPoint(viewport()->width() / 2, viewport()->height() - 1));  // below the rows: nothing hovered
        return viewport()->grab().toImage();
    }
};

// The left edge of the frame round a check box, walking left from its middle across its inside to the frame's outer pixel.
int frameLeft(const QImage& shot, QPoint at) {
    const QColor frame = Theme::color(Theme::Token::BorderStrong);
    while (shot.rect().contains(at) && shot.pixelColor(at) != frame)
        at.rx() -= 1;
    while (shot.rect().contains(at - QPoint(1, 0)) && shot.pixelColor(at - QPoint(1, 0)) == frame)
        at.rx() -= 1;
    return at.x();
}

}

// "Layer nesting under folders dont look nested enough. We must add a left margin the nested layer's bounding box rather than just
// the preview", at "16 px a level": a row's check boxes, thumbnail and chosen fill all start 16 px further in for each folder it is in.
TEST(LayerPanel, NestedRowsMoveInWhole) {
    test::applyTheme();
    Nested n(3);
    paintRect(n.doc, n.rows.back(), QRect(0, 0, 64, 48), QColor(200, 0, 0));
    NestedPanel list(n.doc, test::px(320));
    ASSERT_TRUE(list.view && list.model);
    n.doc.setCurrentLayer(n.bottom);
    QCoreApplication::processEvents();
    const QImage shot = list.shot();
    EXPECT_TRUE(test::saveScreenshot(list.panel.grab(), QStringLiteral("layer_nested_rows")));

    for (int d = 0; d < static_cast<int>(n.rows.size()); ++d) {
        const LayerId id = n.rows[d];
        const QRect row = list.view->visualRect(list.model->indexOf(id));
        const int in = d * test::px(16);
        ASSERT_EQ(depthOf(*list.model, id), d);
        for (const bool lock : {false, true})
            EXPECT_EQ(frameLeft(shot, checkBoxOf(*list.view, *list.model, id, lock)), row.left() + in + test::px(4) + test::px(5))
                << "depth " << d << (lock ? ", the lock box" : ", the visibility box");
    }

    // The layer's thumbnail: its square starts after the margin, the boxes' column, the gap and the arrow's room, less the 4 px it
    // stands into that room (MaskSwitchesAreCheckBoxes).
    const LayerId layer = n.rows.back();
    const QRect row = list.view->visualRect(list.model->indexOf(layer));
    const int in = static_cast<int>(n.rows.size() - 1) * test::px(16);
    const QRect thumb = pixelsOf(shot, row, QColor(200, 0, 0));
    ASSERT_FALSE(thumb.isEmpty());
    EXPECT_EQ(thumb.left(), row.left() + in + test::px(4) + test::px(16) + test::px(8) + test::px(12) - test::px(4) + pictureInset(n.doc))
        << "the thumbnail, moved once";

    // Each row chosen in turn: its fill starts 1 px inside its box, and nothing is filled left of that.
    const QColor selected = Theme::color(Theme::Token::Selected);
    for (int d = 0; d < static_cast<int>(n.rows.size()); ++d) {
        n.doc.setCurrentLayer(n.rows[d]);
        QCoreApplication::processEvents();
        const QImage chosen = list.shot();
        const QRect box = list.box(n.rows[d]);
        EXPECT_NE(chosen.pixelColor(box.left(), box.center().y()), selected) << "depth " << d;
        EXPECT_EQ(chosen.pixelColor(box.left() + 1, box.center().y()), selected) << "depth " << d;
    }
}

// A nested row's check boxes and folder arrow take clicks where they are drawn, at any depth, and the boxes still choose no row.
TEST(LayerPanel, NestedRowBoxesTakeClicks) {
    Nested n(3);
    NestedPanel panel(n.doc, test::px(320));
    ASSERT_TRUE(panel.view && panel.model);
    ListDrag list{panel.view, panel.model};
    n.doc.setCurrentLayer(n.bottom);
    QCoreApplication::processEvents();
    const auto click = [&list](const QPoint& at) {
        list.mouse(QEvent::MouseButtonPress, at);
        list.mouse(QEvent::MouseButtonRelease, at);
        QCoreApplication::processEvents();
    };
    for (int d = static_cast<int>(n.rows.size()) - 1; d >= 0; --d) {
        const LayerId id = n.rows[d];
        click(checkBoxOf(*list.view, *list.model, id, false));
        EXPECT_FALSE(n.doc.layer(id)->props.visible) << "depth " << d;
        click(checkBoxOf(*list.view, *list.model, id, true));
        EXPECT_TRUE(n.doc.layer(id)->props.locked) << "depth " << d;
    }
    EXPECT_EQ(n.doc.currentLayerId(), n.bottom) << "no click on a box chose its row";

    // The deepest folder's arrow, between the boxes' column and the thumbnail.
    const LayerId folder = n.rows[n.rows.size() - 2];
    const QRect box = panel.box(folder);
    ASSERT_TRUE(list.view->isExpanded(list.model->indexOf(folder)));
    click(QPoint(box.left() + test::px(4) + test::px(16) + test::px(8) + test::px(6), box.center().y()));
    EXPECT_FALSE(list.view->isExpanded(list.model->indexOf(folder))) << "the arrow folds the folder";
}

// "Clicking a mask creates a red bounding box which is fine, but its popping out of the layer border. It should instead stay inside of
// it." The red frame round the mask being painted is drawn inside the mask's square, its outer edge on the square's edge and as thick
// as kBorderStrong, so it never passes the row's chosen fill, at the top level, two folders deep or deeper (the list scrolled
// sideways). A square document's mask fills its square, so the frame would otherwise stand past the fill's top and bottom.
TEST(LayerPanel, MaskFrameStaysInItsSquare) {
    test::applyTheme();
    const QColor maskGrey(77, 77, 77);  // a mask value no theme colour has, so the square is found by it
    for (const int levels : {0, 2, 3}) {  // the top level, the deepest that fits the list, and one that scrolls it
        SCOPED_TRACE(levels);
        // Never smaller than the square, so its mask fills it at any UI size.
        const QSize side(LayerTreeModel::kThumbSize, LayerTreeModel::kThumbSize);
        Document doc{QSize(64, 64).expandedTo(side), Qt::white};
        LayerId layer = kNoLayer;
        for (int d = 0; d <= levels; ++d) {  // a folder in a folder, `levels` deep, with the layer in the deepest
            const LayerId id = d < levels ? doc.addFolder().value() : doc.addLayer().value();
            if (layer)
                Sample::must(doc.moveLayer(id, layer, 0));
            layer = id;
        }
        doc.setCurrentLayer(layer);
        Sample::must(doc.addLayerMask(layer));
        Sample::must(doc.fillLayer(layer, maskGrey));  // on the mask, its target
        NestedPanel list(doc);
        ASSERT_TRUE(list.view && list.model);
        ASSERT_EQ(depthOf(*list.model, layer), levels);
        ASSERT_TRUE(doc.maskTarget());
        const QImage framed = list.shot();
        EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(framed), QStringLiteral("layer_mask_frame_%1_deep").arg(levels)));
        doc.setMaskTarget(false);
        QCoreApplication::processEvents();
        const QImage unframed = list.shot();

        const QRect row = list.view->visualRect(list.model->indexOf(layer)) & unframed.rect();
        QRect square, frame;
        for (int y = row.top(); y <= row.bottom(); ++y)
            for (int x = row.left(); x <= row.right(); ++x) {
                square |= unframed.pixelColor(x, y) == maskGrey ? QRect(x, y, 1, 1) : QRect();
                frame |= framed.pixel(x, y) != unframed.pixel(x, y) ? QRect(x, y, 1, 1) : QRect();
            }
        ASSERT_EQ(square.size(), QSize(LayerTreeModel::kThumbSize, LayerTreeModel::kThumbSize)) << "the mask fills its square";
        EXPECT_EQ(frame, square) << "the frame's outer edge lies on the square's edge, never past it";
        const QRect fill = list.box(layer).adjusted(1, 1, -1, -1);  // the chosen fill, inset as it is drawn
        EXPECT_TRUE(fill.contains(frame)) << "the frame stays inside the row's box";
        const int width = Theme::kBorderStrong, middle = square.center().y();
        EXPECT_NE(framed.pixel(square.left() + width - 1, middle), unframed.pixel(square.left() + width - 1, middle))
            << "the frame is kBorderStrong thick";
        EXPECT_EQ(framed.pixel(square.left() + width, middle), unframed.pixel(square.left() + width, middle))
            << "and no thicker";
    }
}

namespace {

// Screen scales that put a row's squares part way across device pixels, as a desktop at 125 % does, and 1 for whole ones.
constexpr qreal kScreenScales[] = {1.0, 1.25, 1.5, 1.75};
// How far the list is drawn from the picture's corner, in logical px: 0 to 3 moves the squares through every part-pixel phase the
// scales above have.
constexpr int kLastPhaseOffset = 3;

// The view drawn as a screen at `scale` would draw it, `offset` logical px in from the picture's corner.
QImage shotAtScale(QWidget* viewport, qreal scale, int offset) {
    const QSize logical = viewport->size() + QSize(offset, offset);
    QImage shot((QSizeF(logical) * scale).toSize(), QImage::Format_ARGB32_Premultiplied);
    shot.setDevicePixelRatio(scale);
    shot.fill(Qt::transparent);
    viewport->render(&shot, QPoint(offset, offset));
    return shot;
}

// The device pixels that differ between two pictures of the same size.
QRect differing(const QImage& a, const QImage& b) {
    QRect out;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x)
            out |= a.pixel(x, y) != b.pixel(x, y) ? QRect(x, y, 1, 1) : QRect();
    return out;
}

}

// "There is a small visual artifact on the right side of the square, you can see some white bleeding through the mask on the
// preview": on a screen scaled part way (125 %), the mask's picture reached a device pixel the red frame only partly covers. The mask
// shows only inside the frame, at any scale and wherever the row falls on the device pixels, corners too. The frame is a whole number
// of device pixels wide (2 px rounded half up: 3 at 125 %), every one of them wholly red, with no part-covered pixel inside it.
TEST(LayerPanel, MaskShowsOnlyInsideItsFrame) {
    test::applyTheme();
    Document doc{QSize(64, 64), Qt::white};
    const LayerId layer = doc.addLayer().value();
    Sample::must(doc.addLayerMask(layer));
    ASSERT_TRUE(doc.maskTarget());
    NestedPanel list(doc);
    ASSERT_TRUE(list.view && list.model);
    list.shot();  // nothing hovered
    QWidget* viewport = list.viewport();
    const auto shots = [&] {
        wait(LayerTreeModel::kThumbDelayMs * 3);  // the thumbnail redrawn
        std::vector<QImage> out;
        for (const qreal scale : kScreenScales)
            for (int offset = 0; offset <= kLastPhaseOffset; ++offset)
                out.push_back(shotAtScale(viewport, scale, offset));
        return out;
    };
    Sample::must(doc.fillLayer(layer, Qt::black));  // on the mask, its target
    const std::vector<QImage> black = shots();
    Sample::must(doc.fillLayer(layer, Qt::white));
    const std::vector<QImage> white = shots();
    doc.setMaskTarget(false);
    const std::vector<QImage> unframed = shots();
    std::size_t i = 0;
    for (const qreal scale : kScreenScales)
        for (int offset = 0; offset <= kLastPhaseOffset; ++offset, ++i) {
            SCOPED_TRACE(testing::Message() << "scale " << scale << ", offset " << offset);
            const QRect frame = differing(white[i], unframed[i]), shown = differing(white[i], black[i]);
            ASSERT_FALSE(frame.isEmpty());
            ASSERT_FALSE(shown.isEmpty());
            const int width = static_cast<int>(std::round(Theme::kBorderStrong * scale));  // the frame, in device pixels
            const QRect inside = frame.adjusted(width, width, -width, -width);
            EXPECT_TRUE(inside.contains(shown))
                << "the mask shows at " << shown.x() << "," << shown.y() << " " << shown.width() << " x " << shown.height()
                << ", the frame covers " << frame.x() << "," << frame.y() << " " << frame.width() << " x " << frame.height();
            int partFrame = 0, ringNotFrame = 0;
            for (int y = frame.top(); y <= frame.bottom(); ++y)
                for (int x = frame.left(); x <= frame.right(); ++x) {
                    const bool onFrame = white[i].pixel(x, y) != unframed[i].pixel(x, y);
                    partFrame += inside.contains(x, y) && onFrame;
                    ringNotFrame += !inside.contains(x, y) && white[i].pixel(x, y) != Theme::kMaskFrame;
                }
            EXPECT_EQ(partFrame, 0) << "pixels inside the frame that it partly covers";
            EXPECT_EQ(ringNotFrame, 0) << "pixels of the frame's " << width << " device px that aren't wholly its red";
        }
}

// With the thumbnail 4 px further left (MaskSwitchesAreCheckBoxes), a folder's arrow still stands clear of its check boxes and of its
// folder icon, at every depth, the list scrolled sideways or not.
TEST(LayerPanel, FolderArrowClearsItsNeighbours) {
    test::applyTheme();
    Nested n(4);
    NestedPanel list(n.doc);
    ASSERT_TRUE(list.view && list.model);
    const QImage shot = list.shot();
    EXPECT_TRUE(test::saveScreenshot(QPixmap::fromImage(shot), QStringLiteral("layer_folder_arrows")));
    const QColor arrowColour = Theme::color(Theme::Token::TextMuted);  // a folder's arrow on a row not chosen
    const auto iconPixel = [](const QColor& c) {  // the folder icon's strokes, #e3e5e8 where whole
        return c.alpha() == 255 && std::min({c.red(), c.green(), c.blue()}) >= 0xe0;
    };
    for (std::size_t d = 0; d + 1 < n.rows.size(); ++d) {  // the folders, the last row being the layer
        SCOPED_TRACE(d);
        const QRect row = list.box(n.rows[d]) & shot.rect();
        const int boxesRight = checkBoxAround(checkBoxOf(*list.view, *list.model, n.rows[d], false)).right();
        int iconLeft = row.right();
        for (int x = boxesRight + 1; x <= row.right() && iconLeft == row.right(); ++x)
            for (int y = row.top(); y <= row.bottom(); ++y)
                if (iconPixel(shot.pixelColor(x, y))) {
                    iconLeft = x;
                    break;
                }
        QRect arrow;
        for (int x = row.left(); x < iconLeft; ++x)
            for (int y = row.top(); y <= row.bottom(); ++y)
                arrow |= shot.pixelColor(x, y) == arrowColour ? QRect(x, y, 1, 1) : QRect();
        ASSERT_FALSE(arrow.isEmpty()) << "the arrow is drawn";
        EXPECT_GT(arrow.left(), boxesRight) << "the arrow stands right of the check boxes";
        EXPECT_LT(arrow.right(), iconLeft) << "and left of the folder icon";
    }
}

// "If a parent folder is hidden, children dont show as faded on the tree": every row inside a hidden folder, at any depth, draws at
// 15 % as a hidden row does, while its own check boxes stay whole and show its own visibility.
TEST(LayerPanel, HiddenFolderFadesItsRows) {
    test::applyTheme();
    Nested n(2);
    const QColor paint(200, 0, 0);
    const LayerId layer = n.rows.back(), inner = n.rows[1];
    paintRect(n.doc, layer, QRect(0, 0, 64, 48), paint);
    NestedPanel list(n.doc, test::px(320));
    ASSERT_TRUE(list.view && list.model);
    n.doc.setCurrentLayer(n.bottom);
    QCoreApplication::processEvents();
    const QImage shown = list.shot();
    const QRect thumb = pixelsOf(shown, list.box(layer), paint);
    ASSERT_FALSE(thumb.isEmpty());

    setProps(n.doc, n.rows.front(), [](LayerProps& p) { p.visible = false; });
    QCoreApplication::processEvents();
    const QImage hidden = list.shot();
    EXPECT_TRUE(test::saveScreenshot(list.panel.grab(), QStringLiteral("layer_hidden_folder")));
    EXPECT_TRUE(fadedTo15(hidden, list.box(layer), thumb.center(), paint)) << "the layer two folders in";
    // The inner folder's name is faded too: its most covered pixel at 15 % of its strength shown, whatever the text's size, and no
    // pixel of the full Text colour left. At 100 % and over, the name shown has such pixels; at 75 % its small strokes may not.
    constexpr int kTolerance = 3;  // alpha: the painter's 8-bit opacity rounds
    // alpha: shown, the name's most covered pixel is at least this: measured 247 at 75 %, 255 at 100 % and 150 %.
    constexpr int kWholeTextLeast = 200;
    const QRect innerBox = list.box(inner);
    const QRect innerName(innerBox.left() + test::px(88), innerBox.top(), innerBox.width() - test::px(88), innerBox.height());
    const int whole = strongestAlpha(shown, innerName), faded = strongestAlpha(hidden, innerName);
    EXPECT_GE(whole, kWholeTextLeast) << "its name shown whole before";
    EXPECT_NEAR(faded, whole * kHiddenOpacity, kTolerance) << "the folder inside, its name faded to 15 % (shown at " << whole << ")";
    EXPECT_EQ(pixelsOf(hidden, innerName, Theme::color(Theme::Token::Text)), QRect()) << "the folder inside, its name faded";
    if (Theme::scaledF(1.0) >= 1.0)
        EXPECT_FALSE(pixelsOf(shown, innerName, Theme::color(Theme::Token::Text)).isEmpty()) << "its name shown whole before";
    for (const LayerId id : {inner, layer})
        for (const bool lock : {false, true}) {
            const QPoint box = checkBoxOf(*list.view, *list.model, id, lock);
            EXPECT_EQ(differing(shown, hidden, checkBoxAround(box)), 0) << (lock ? "the lock box" : "the ticked visibility box");
        }
}

namespace {

// One notch of a mouse wheel turned towards the user (scrolling down), on the list at `at`.
void wheelDown(QWidget* viewport, const QPoint& at, Qt::KeyboardModifiers mods) {
    const QPoint notch(0, -120);  // QWheelEvent's angle delta for one notch, in eighths of a degree
    QWheelEvent wheel(QPointF(at), QPointF(viewport->mapToGlobal(at)), QPoint(), notch, Qt::NoButton, mods, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(viewport, &wheel);
    QCoreApplication::processEvents();
}

}

// Rows two folders deep or less fit the list, their names shortened with "…": the list has no sideways range, and Shift and the wheel
// leave it where it is.
TEST(LayerPanel, NoSidewaysRangeAtDepthTwo) {
    Nested n(2);
    NestedPanel panel(n.doc);
    ASSERT_TRUE(panel.view && panel.model);
    QScrollBar* sideways = panel.view->horizontalScrollBar();
    EXPECT_EQ(sideways->maximum(), 0);
    EXPECT_EQ(panel.box(n.rows.back()).right(), panel.viewport()->width() - 1) << "the deepest row ends at the list's edge";
    wheelDown(panel.viewport(), panel.box(n.rows.back()).center(), Qt::ShiftModifier);
    EXPECT_EQ(sideways->value(), 0);
}

// "The layer view can be scrolled to the right and left if there are more than 2 nested folders on the tree", and then "the layer
// cards can have their normal width, no need to squeeze them": while a row more than two folders deep is shown, every row is as wide
// as the list, moved in 16 px a level, and the list scrolls sideways as far as the deepest row shown needs. Folding the deep rows
// away takes the range back, the rows fit the list again, and the list returns to its left.
TEST(LayerPanel, DeepRowsWidenTheList) {
    Nested n(4);
    NestedPanel panel(n.doc);
    ASSERT_TRUE(panel.view && panel.model);
    QScrollBar* sideways = panel.view->horizontalScrollBar();
    EXPECT_EQ(sideways->maximum(), 4 * test::px(16)) << "the deepest row's indent";
    // Each row's right edge, read off the chosen row's fill: as wide as the list, wherever it starts.
    const QColor selected = Theme::color(Theme::Token::Selected);
    for (int d = 0; d < static_cast<int>(n.rows.size()); ++d) {
        n.doc.setCurrentLayer(n.rows[d]);
        sideways->setValue(d * test::px(16));  // the row's left edge at the list's
        QCoreApplication::processEvents();
        const QImage shot = panel.shot();
        const QRect row = panel.view->visualRect(panel.model->indexOf(n.rows[d]));
        ASSERT_EQ(row.left() + d * test::px(16), 0) << "depth " << d;
        EXPECT_EQ(shot.pixelColor(panel.viewport()->width() - 2, row.center().y()), selected) << "depth " << d << ", to the list's edge";
        EXPECT_EQ(shot.pixelColor(1, row.center().y()), selected) << "depth " << d << ", from its own left";
    }
    sideways->setValue(0);
    n.doc.setCurrentLayer(n.bottom);
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(panel.panel.grab(), QStringLiteral("layer_deep_at_left")));

    sideways->setValue(sideways->maximum());
    QCoreApplication::processEvents();
    EXPECT_TRUE(test::saveScreenshot(panel.panel.grab(), QStringLiteral("layer_deep_scrolled")));
    panel.view->collapse(panel.model->indexOf(n.rows[3]));
    QCoreApplication::processEvents();
    EXPECT_EQ(sideways->maximum(), 3 * test::px(16)) << "three deep shown at most";
    panel.view->collapse(panel.model->indexOf(n.rows[1]));
    QCoreApplication::processEvents();
    EXPECT_EQ(sideways->maximum(), 0) << "folded to two deep";
    EXPECT_EQ(sideways->value(), 0) << "back at the left";
    EXPECT_EQ(panel.view->visualRect(panel.model->indexOf(n.rows[0])).left(), 0);
    EXPECT_EQ(panel.box(n.rows[1]).right(), panel.viewport()->width() - 1) << "the rows fit the list again";
}

// "Its a feature that must be implemented via shift and wheel": Shift and the wheel scroll the list sideways, the wheel alone scrolls
// it up and down as before.
TEST(LayerPanel, ShiftWheelScrollsSideways) {
    Nested n(4, 12);
    NestedPanel panel(n.doc);
    ASSERT_TRUE(panel.view && panel.model);
    QScrollBar* sideways = panel.view->horizontalScrollBar();
    QScrollBar* upDown = panel.view->verticalScrollBar();
    ASSERT_GT(upDown->maximum(), 0) << "the list is taller than the panel";
    ASSERT_GT(sideways->maximum(), 0);
    const QPoint on(panel.viewport()->width() / 2, panel.viewport()->height() / 2);

    wheelDown(panel.viewport(), on, Qt::NoModifier);
    EXPECT_EQ(sideways->value(), 0) << "the wheel alone";
    EXPECT_GT(upDown->value(), 0) << "the wheel alone scrolls down";
    const int down = upDown->value();
    wheelDown(panel.viewport(), on, Qt::ShiftModifier);
    EXPECT_GT(sideways->value(), 0) << "Shift and the wheel scroll right";
    EXPECT_EQ(upDown->value(), down) << "and not down";
}

// Scrolled sideways, a deep row's check boxes and its folder's arrow take clicks where they are drawn.
TEST(LayerPanel, ClicksLandWhileScrolled) {
    Nested n(4);
    NestedPanel panel(n.doc);
    ASSERT_TRUE(panel.view && panel.model);
    ListDrag list{panel.view, panel.model};
    QScrollBar* sideways = panel.view->horizontalScrollBar();
    sideways->setValue(sideways->maximum());
    QCoreApplication::processEvents();
    ASSERT_GT(sideways->value(), 0);
    const auto click = [&list](const QPoint& at) {
        list.mouse(QEvent::MouseButtonPress, at);
        list.mouse(QEvent::MouseButtonRelease, at);
        QCoreApplication::processEvents();
    };
    n.doc.setCurrentLayer(n.bottom);
    QCoreApplication::processEvents();
    const LayerId layer = n.rows.back(), folder = n.rows[n.rows.size() - 2];
    click(checkBoxOf(*list.view, *list.model, layer, false));
    EXPECT_FALSE(n.doc.layer(layer)->props.visible);
    click(checkBoxOf(*list.view, *list.model, layer, true));
    EXPECT_TRUE(n.doc.layer(layer)->props.locked);
    EXPECT_EQ(n.doc.currentLayerId(), n.bottom) << "no click on a box chose its row";
    const QRect box = panel.box(folder);
    click(QPoint(box.left() + test::px(4) + test::px(16) + test::px(8) + test::px(6), box.center().y()));
    EXPECT_FALSE(list.view->isExpanded(list.model->indexOf(folder))) << "the arrow folds the folder";
    list.view->expand(list.model->indexOf(folder));
    QCoreApplication::processEvents();
    const int scrolled = sideways->value();
    click(list.onRow(layer));
    EXPECT_EQ(n.doc.currentLayerId(), layer) << "a click on its name chooses the row";
    EXPECT_EQ(sideways->value(), scrolled) << "and leaves the list where it was scrolled";
}

// A Pass Through folder with styles is drawn as Normal, and its Blend Mode's tip says so while it has them.
TEST(LayerPanel, StyledPassThroughSaysNormal) {
    test::applyTheme();
    Sample s;
    LayerPanel panel;
    panel.setDocument(&s.doc);
    s.doc.setCurrentLayer(s.folder);
    LayerProps props = s.doc.layer(s.folder)->props;
    props.mode = BlendMode::PassThrough;
    LayerStyles styles;
    styles.stroke.on = true;
    props.styles = styles;
    Sample::must(s.doc.setLayerProps(s.folder, props));
    auto* modes = child<QComboBox>(panel, "blendModeCombo");
    ASSERT_TRUE(modes);
    EXPECT_TRUE(modes->toolTip().contains(QStringLiteral("Drawn as Normal while the folder has layer styles")));
    panel.resize(test::px(205), test::px(355));
    panel.show();
    QCoreApplication::processEvents();  // the panel's activation would hide the tip
    QToolTip::showText(modes->mapToGlobal(modes->rect().bottomLeft()), modes->toolTip(), modes);
    QCoreApplication::processEvents();
    bool shot = false;
    for (QWidget* top : QApplication::topLevelWidgets())
        if (top->isVisible() && top->objectName() == QLatin1String("qtooltip_label"))
            shot = test::saveScreenshot(top->grab(), QStringLiteral("styles_pass_through_tip"));
    EXPECT_TRUE(shot);
    QToolTip::hideText();
    props.styles = {};
    Sample::must(s.doc.setLayerProps(s.folder, props));
    EXPECT_TRUE(modes->toolTip().isEmpty());
}

// The fx mark is on the row of a layer whose styles show, also deep in folders and scrolled: a click on it makes the row current and asks
// for the dialog, with Shift or Ctrl held it chooses rows as the rest of the row does, and a long name ends before it.
TEST(LayerPanel, FxMarkOpensStyles) {
    Nested n(4);
    const LayerId layer = n.rows.back();
    LayerProps named = n.doc.layer(layer)->props;
    named.name = QStringLiteral("A name far too long to fit");
    Sample::must(n.doc.setLayerProps(layer, named));
    NestedPanel panel(n.doc);
    ASSERT_TRUE(panel.view && panel.model);
    ListDrag list{panel.view, panel.model};
    QScrollBar* sideways = panel.view->horizontalScrollBar();
    int asked = 0;
    QObject::connect(&panel.panel, &LayerPanel::stylesAsked, [&] { ++asked; });
    const auto click = [&](const QPoint& at, Qt::KeyboardModifiers held = Qt::NoModifier) {
        list.modifiers = held;
        list.mouse(QEvent::MouseButtonPress, at);
        list.mouse(QEvent::MouseButtonRelease, at);
        QCoreApplication::processEvents();
    };
    // The mark's middle: 8 px in from the row's right edge, 20 px wide, on the name's line.
    const auto markOf = [&](LayerId id) {
        const QRect box = panel.box(id);
        return QPoint(box.right() + 1 - test::px(8) - test::px(10), box.center().y() - test::px(9));
    };
    for (const bool scrolled : {false, true}) {
        SCOPED_TRACE(scrolled);
        LayerProps props = n.doc.layer(layer)->props;
        props.styles = {};
        (void)n.doc.setLayerProps(layer, props);
        sideways->setValue(scrolled ? sideways->maximum() : 0);
        n.doc.setCurrentLayer(n.bottom);
        QCoreApplication::processEvents();
        asked = 0;
        click(markOf(layer));
        EXPECT_EQ(asked, 0) << "no styles, no mark";

        LayerStyles styles;
        styles.stroke.on = true;
        props.styles = styles;
        Sample::must(n.doc.setLayerProps(layer, props));
        n.doc.setCurrentLayer(n.bottom);
        sideways->setValue(scrolled ? sideways->maximum() : 0);
        QCoreApplication::processEvents();
        for (const Qt::KeyboardModifiers held : {Qt::KeyboardModifiers(Qt::ShiftModifier), Qt::KeyboardModifiers(Qt::ControlModifier)})
            click(markOf(layer), held);
        EXPECT_EQ(asked, 0);
        n.doc.setCurrentLayer(n.bottom);
        QCoreApplication::processEvents();
        click(markOf(layer));
        EXPECT_EQ(asked, 1);
        EXPECT_EQ(n.doc.currentLayerId(), layer);
        EXPECT_TRUE(test::saveScreenshot(panel.panel.grab(), QStringLiteral("layer_fx_mark_nested_%1").arg(scrolled)));

        // The mark, with the gap before it, looks the same after a short name: none of the long one is under it.
        const QRect mark(markOf(layer) - QPoint(test::px(13), test::px(8)), QSize(test::px(22), test::px(16)));
        const QImage afterLong = panel.shot().copy(mark);
        LayerProps renamed = n.doc.layer(layer)->props;
        renamed.name = QStringLiteral("A");
        Sample::must(n.doc.setLayerProps(layer, renamed));
        QCoreApplication::processEvents();
        EXPECT_EQ(panel.shot().copy(mark), afterLong);
        renamed.name = named.name;
        Sample::must(n.doc.setLayerProps(layer, renamed));
    }
}

namespace {

// root (bottom → top): bottom, `empty` folder, `full` folder [inside, `nested` folder [deep]], top.
struct Folders {
    Document doc{QSize(64, 48), Qt::white};
    LayerId bottom, empty, full, inside, nested, deep, top;

    Folders() {
        bottom = doc.currentLayerId();
        empty = doc.addFolder().value();
        full = doc.addFolder().value();
        inside = doc.addLayer().value();
        place(inside, full, 0);
        nested = doc.addFolder().value();
        place(nested, full, 1);
        deep = doc.addLayer().value();
        place(deep, nested, 0);
        doc.setCurrentLayer(full);
        top = doc.addLayer().value();
        place(top, kNoLayer, 3);
        doc.undoStack()->clear();
    }
    // A move that may already be in place: a new layer lands above the current one, which can be where it is wanted.
    void place(LayerId id, LayerId parent, int index) {
        const auto r = doc.moveLayer(id, parent, index);
        ASSERT_TRUE(r.ok() || r.error() == EditError::NoChange) << describe(r.error()).toStdString();
    }
    LayerId parentOf(LayerId id) const {
        const LayerNode* parent = doc.layers().parentOf(id);
        return parent && parent != &doc.layers().root() ? parent->props.id : kNoLayer;
    }
};

}

// "I cannot drag layers into folders using the mouse or pen, or folders into folders": a row dropped on the middle of a folder's row,
// on its name or its icon, lands inside that folder, with the mouse and with the pen as the app hands it over, at the top level and
// nested.
TEST(LayerPanel, DragsIntoFolders) {
    struct Case {
        const char* what;
        LayerId Folders::* moved;
        LayerId Folders::* into;
    };
    const Case cases[] = {
        {"a layer into an empty folder", &Folders::top, &Folders::empty},
        {"a layer into the empty folder just above it", &Folders::bottom, &Folders::empty},
        {"a layer into a folder with layers", &Folders::bottom, &Folders::full},
        {"a layer into a nested folder", &Folders::top, &Folders::nested},
        {"a folder into a folder", &Folders::empty, &Folders::full},
        {"a folder into a nested folder", &Folders::empty, &Folders::nested},
        {"a nested folder into a top folder", &Folders::nested, &Folders::empty},
    };
    for (const Case& c : cases)
        for (const bool withPen : {false, true})
            for (const bool onIcon : {false, true}) {
                Folders f;
                ASSERT_EQ(f.parentOf(f.inside), f.full);
                ASSERT_EQ(f.parentOf(f.nested), f.full);
                ASSERT_EQ(f.parentOf(f.deep), f.nested);
                ASSERT_EQ(f.parentOf(f.top), kNoLayer);
                LayerPanel panel;
                panel.resize(test::px(320), test::px(600));
                panel.setDocument(&f.doc);
                panel.show();
                QCoreApplication::processEvents();
                ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
                ASSERT_TRUE(list.view && list.model);
                list.asTheAppDoes = true;
                const LayerId moved = f.*c.moved, into = f.*c.into;
                f.doc.setCurrentLayer(moved);
                QCoreApplication::processEvents();
                const QRect target = list.view->visualRect(list.model->indexOf(into));
                // The folder's icon stands where a layer's thumbnail does: 4 + 16 + 8 + 12 px in, 20 px to its middle, and 16 px a level.
                const QPoint onFolder = onIcon ? QPoint(target.left() + depthOf(*list.model, into) * test::px(16) + test::px(60),
                                                        target.center().y())
                                               : list.onRow(into);
                list.drag(list.onRow(moved), onFolder, withPen);
                EXPECT_EQ(f.parentOf(moved), into) << c.what << (withPen ? ", pen" : ", mouse") << (onIcon ? ", on the icon" : ", on the name");
                EXPECT_EQ(f.doc.undoStack()->count(), 1) << c.what << (withPen ? ", pen" : ", mouse");
            }
}

namespace {

// ms: longer than Qt's folding animation (the style's SH_Widget_Animation_Duration, 100 ms), as a hand's next press would be.
constexpr int kFoldSettleMs = 300;

}

// The line under an open folder's row is also the line over its top layer: a row dropped there lands inside the folder, at its top,
// with the mouse and the pen, at the top level and nested. Under a folded folder's row, it lands below the folder, as the line shows.
TEST(LayerPanel, DropUnderOpenFolderGoesIn) {
    for (const bool withPen : {false, true})
        for (const bool folded : {false, true})
            for (const LayerId Folders::* into : {&Folders::full, &Folders::nested}) {
                Folders f;
                LayerPanel panel;
                panel.resize(test::px(320), test::px(600));
                panel.setDocument(&f.doc);
                panel.show();
                QCoreApplication::processEvents();
                ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
                ASSERT_TRUE(list.view && list.model);
                list.asTheAppDoes = true;
                const LayerId folder = f.*into;
                if (folded) {
                    list.view->collapse(list.model->indexOf(folder));
                    wait(kFoldSettleMs);
                }
                f.doc.setCurrentLayer(f.top);
                QCoreApplication::processEvents();
                const LayerId parentBefore = f.parentOf(folder);
                const QRect row = list.view->visualRect(list.model->indexOf(folder));
                list.drag(list.onRow(f.top), QPoint(list.onRow(folder).x(), row.bottom() - test::px(2)), withPen);
                const char* how = withPen ? "pen" : "mouse";
                if (folded) {
                    EXPECT_EQ(f.parentOf(f.top), parentBefore) << how << ": beside the folded folder, not in it";
                } else {
                    EXPECT_EQ(f.parentOf(f.top), folder) << how << (folder == f.full ? ", top folder" : ", nested folder");
                    EXPECT_EQ(f.doc.layer(folder)->children.back().props.id, f.top) << how << ": at the folder's top";
                }
                EXPECT_EQ(f.doc.undoStack()->count(), 1) << how;
            }

    // An open folder dragged to under its own row stays where it is, with no refusal of a folder inside itself.
    Folders f;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&f.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    int refusals = 0;
    QObject::connect(&panel, &LayerPanel::editRefused, [&refusals] { ++refusals; });
    f.doc.setCurrentLayer(f.full);
    QCoreApplication::processEvents();
    const QRect row = list.view->visualRect(list.model->indexOf(f.full));
    list.drag(list.onRow(f.full), QPoint(list.onRow(f.full).x(), row.bottom() - test::px(2)), false);
    EXPECT_EQ(refusals, 0);
    EXPECT_EQ(f.parentOf(f.full), kNoLayer);
    EXPECT_EQ(f.doc.layer(f.full)->children.size(), 2u);
}

// After any change to the layers the list opens its folders again; animated, a mouse press while they opened was taken as a selection
// drag, and the layer dragged from it went nowhere. Folders now open and close at once ("No fold animation"), so a drag straight after
// a change, or straight after folding a folder, lands.
TEST(LayerPanel, DragRightAfterAChangeLands) {
    for (const bool withFold : {false, true}) {
        Folders f;
        LayerPanel panel;
        panel.resize(test::px(320), test::px(600));
        panel.setDocument(&f.doc);
        panel.show();
        QCoreApplication::processEvents();
        ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
        ASSERT_TRUE(list.view && list.model);
        const char* first = withFold ? "into a folded folder" : "into an open folder";
        if (withFold) {
            list.view->collapse(list.model->indexOf(f.full));
            wait(kFoldSettleMs);
        }
        f.doc.setCurrentLayer(f.top);
        QCoreApplication::processEvents();
        list.drag(list.onRow(f.top), list.onRow(f.full), false);
        ASSERT_EQ(f.parentOf(f.top), f.full) << first << ": the first drag, a change to the layers";

        f.doc.setCurrentLayer(f.bottom);
        list.drag(list.onRow(f.bottom), list.onRow(f.full), false);
        EXPECT_EQ(f.parentOf(f.bottom), f.full) << "dragged straight after a drop " << first;
    }

    // Straight after folding a folder by its arrow.
    Folders f;
    LayerPanel panel;
    panel.resize(test::px(320), test::px(600));
    panel.setDocument(&f.doc);
    panel.show();
    QCoreApplication::processEvents();
    ListDrag list{child<QTreeView>(panel, "layerTree"), panel.findChild<LayerTreeModel*>()};
    ASSERT_TRUE(list.view && list.model);
    f.doc.setCurrentLayer(f.top);
    QCoreApplication::processEvents();
    const QRect box = list.view->visualRect(list.model->indexOf(f.nested)).adjusted(test::px(16), 0, 0, 0);
    const QPoint arrow(box.left() + test::px(4) + test::px(16) + test::px(8) + test::px(6), box.center().y());
    list.mouse(QEvent::MouseButtonPress, arrow);
    list.mouse(QEvent::MouseButtonRelease, arrow);
    ASSERT_FALSE(list.view->isExpanded(list.model->indexOf(f.nested)));
    list.drag(list.onRow(f.top), list.onRow(f.empty), false);
    EXPECT_EQ(f.parentOf(f.top), f.empty) << "dragged straight after folding a folder";
}

namespace {

// The pen as the window system hands it to the app: each tablet event goes to the panel's window, which finds the widget under it (and
// keeps it for the stroke). Its mouse events come one of two ways:
// - Qt's own: made from a tablet event no widget accepted (QGuiApplication, when the platform says it makes none itself);
// - the platform's: one for every tablet event, whatever the app did with it, `lag` events behind (Qt's default is that the platform
//   makes them, and the pen clicks widgets on Wayland).
// Points are in the list's viewport.
struct WindowPen {
    static constexpr int kQtMakesMouse = -1;
    QTreeView* view;
    int lag = kQtMakesMouse;
    QPointingDevice stylus{QStringLiteral("window test pen"),
                           2,
                           QInputDevice::DeviceType::Stylus,
                           QPointingDevice::PointerType::Pen,
                           QInputDevice::Capability::Position | QInputDevice::Capability::Pressure,
                           1,
                           3};
    std::vector<std::pair<QEvent::Type, QPoint>> waiting = {};  // the platform's mouse events not yet sent
    int steps = 16;  // of a drag

    void mouse(QEvent::Type type, const QPoint& at) {
        const QPointF local = view->viewport()->mapTo(view->window(), QPointF(at));
        const QPointF global = view->viewport()->mapToGlobal(QPointF(at));
        const bool up = type == QEvent::MouseButtonRelease;
        QMouseEvent event(type, local, local, global, Qt::LeftButton, up ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier,
                          Qt::MouseEventSynthesizedByQt, &stylus);
        QCoreApplication::sendEvent(view->window()->windowHandle(), &event);
    }
    static QEvent::Type mouseTypeOf(QEvent::Type tablet) {
        return tablet == QEvent::TabletPress ? QEvent::MouseButtonPress : tablet == QEvent::TabletRelease ? QEvent::MouseButtonRelease
                                                                                                           : QEvent::MouseMove;
    }
    void send(QEvent::Type type, const QPoint& at) {
        const QPointF local = view->viewport()->mapTo(view->window(), QPointF(at));
        const QPointF global = view->viewport()->mapToGlobal(QPointF(at));
        const bool up = type == QEvent::TabletRelease;
        QTabletEvent tablet(type, &stylus, local, global, up ? 0.0 : 0.6, 0, 0, 0, 0, 0, Qt::NoModifier, Qt::LeftButton,
                            up ? Qt::NoButton : Qt::LeftButton);
        tablet.setAccepted(false);
        QCoreApplication::sendEvent(view->window()->windowHandle(), &tablet);
        if (lag == kQtMakesMouse) {
            if (!tablet.isAccepted())
                mouse(mouseTypeOf(type), at);
            return;
        }
        waiting.emplace_back(mouseTypeOf(type), at);
        while (static_cast<int>(waiting.size()) > lag) {
            mouse(waiting.front().first, waiting.front().second);
            waiting.erase(waiting.begin());
        }
    }
    // From one point to another in small steps, as a hand moves, calling `during` after each step.
    void drag(const QPoint& from, const QPoint& to, const std::function<void()>& during = {}) {
        send(QEvent::TabletPress, from);
        for (int i = 1; i <= steps; ++i) {
            send(QEvent::TabletMove, from + (to - from) * i / steps);
            if (during)
                during();
        }
        send(QEvent::TabletRelease, to);
        for (const auto& [type, at] : waiting) {  // the platform's late mouse events, after the pen has left the tablet
            mouse(type, at);
            if (during)
                during();
        }
        waiting.clear();
        QCoreApplication::processEvents();
    }
};

}

// "When dragging a layer over other layers with the pen, it selects them. Same with folders": a pen drag moves its row as the mouse's
// does, the rows it passes over never joining the selection, for a layer, a folder and a nested row.
TEST(LayerPanel, PenDragSelectsOnlyItsRow) {
    struct Case {
        const char* what;
        LayerId Folders::* moved;
        bool down;  // dragged down past the bottom row, or up past the top one
    };
    const Case cases[] = {{"a layer", &Folders::top, true}, {"a folder", &Folders::empty, false}, {"a nested layer", &Folders::deep, false}};
    for (const Case& c : cases)
      for (const int lag : {WindowPen::kQtMakesMouse, 0, 1, 3, 8}) {
        Folders f;
        LayerPanel panel;
        panel.resize(test::px(320), test::px(600));
        panel.setDocument(&f.doc);
        panel.show();
        QCoreApplication::processEvents();
        auto* view = child<QTreeView>(panel, "layerTree");
        auto* model = panel.findChild<LayerTreeModel*>();
        ASSERT_TRUE(view && model);
        const LayerId moved = f.*c.moved;
        f.doc.setCurrentLayer(moved);
        QCoreApplication::processEvents();
        ListDrag rows{view, model};
        const QPoint from = rows.onRow(moved);
        const QPoint to = c.down ? QPoint(from.x(), view->visualRect(model->indexOf(f.bottom)).bottom() - 1) : rows.topEdgeOf(f.top);
        int widest = 0;
        WindowPen pen{view, lag};
        pen.drag(from, to, [&] { widest = std::max(widest, static_cast<int>(view->selectionModel()->selectedRows().size())); });
        const std::string how = std::string(c.what) + (lag == WindowPen::kQtMakesMouse ? ", Qt's mouse" : ", the platform's mouse " +
                                                                                                      std::to_string(lag) + " behind");
        EXPECT_EQ(widest, 1) << how << ": rows joined the selection while dragged over";
        EXPECT_EQ(panel.selectedLayers(), std::vector<LayerId>{moved}) << how;
        EXPECT_EQ(f.parentOf(moved), kNoLayer) << how << ": landed at the top level";
        const auto& top = f.doc.layers().root().children;
        EXPECT_EQ((c.down ? top.front() : top.back()).props.id, moved) << how << (c.down ? ": at the bottom" : ": at the top");
        EXPECT_EQ(f.doc.undoStack()->count(), 1) << how << ": one move";
      }
}

namespace {

// A sample's layers dragged from the list onto the panel's buttons.
struct ButtonDrag {
    Sample s;
    std::unique_ptr<PanelCard> card;  // the panel's, as in its dock: what it draws on
    LayerPanel panel;
    ListDrag list;
    QStringList refused;

    ButtonDrag() : list{nullptr, nullptr} {
        test::applyTheme();
        panel.setDocument(&s.doc);
        card = std::make_unique<PanelCard>(QStringLiteral("Layers"), &panel);
        card->resize(QSize(test::px(236), test::px(560)) + card->chrome());
        card->show();
        QCoreApplication::processEvents();
        list.view = child<QTreeView>(panel, "layerTree");
        list.model = panel.findChild<LayerTreeModel*>();
        list.asTheAppDoes = true;
        QObject::connect(&panel, &LayerPanel::editRefused, &panel, [this](const QString& m) { refused << m; });
    }
    QToolButton* button(const char* name) { return child<QToolButton>(panel, name); }
    QPoint on(const char* name) {
        const QWidget* w = child<QWidget>(panel, name);
        return list.view->viewport()->mapFrom(&panel, w->mapTo(&panel, w->rect().center()));
    }
    void choose(std::initializer_list<LayerId> ids) {
        selectRows(panel, *list.model, ids);
        s.doc.undoStack()->clear();
        QCoreApplication::processEvents();
    }
    QImage shot() { return card->grab().toImage(); }
    // With nothing hovered, as before a drag.
    QImage stillShot() {
        const QWidget* viewport = list.view->viewport();
        hoverAt(list.view->viewport(), QPoint(viewport->width() / 2, viewport->height() - 1));
        QCoreApplication::processEvents();
        return shot();
    }
    // A place in the list's viewport, in shot().
    QRect inShot(const QRect& r) { return {list.view->viewport()->mapTo(card.get(), r.topLeft()), r.size()}; }
    // The row's box in shot(), moved in by 16 px for each folder it is inside.
    QRect box(LayerId id) {
        return inShot(list.view->visualRect(list.model->indexOf(id)).adjusted(depthOf(*list.model, id) * test::px(16), 0, 0, 0));
    }
    // A grab leaves the cursor out: drawn in with its hot spot at `at`.
    bool save(const QPoint& at, const QString& name) {
        QPixmap picture = card->grab();
        const QCursor cursor = list.view->viewport()->cursor();
        QPainter(&picture).drawPixmap(inShot(QRect(at, QSize(1, 1))).topLeft() - cursor.hotSpot(), cursor.pixmap());
        return test::saveScreenshot(picture, name);
    }
    // Pressed on the row and moved to `to`, not let go.
    void hold(LayerId row, const QPoint& to, bool withPen) {
        const QPoint from = list.onRow(row);
        withPen ? list.pen(QEvent::TabletPress, from) : list.mouse(QEvent::MouseButtonPress, from);
        moveOn(from, to, withPen);
    }
    void moveOn(const QPoint& from, const QPoint& to, bool withPen) {
        const int steps = 12;
        for (int i = 1; i <= steps; ++i) {
            const QPoint at = from + (to - from) * i / steps;
            withPen ? list.pen(QEvent::TabletMove, at) : list.mouse(QEvent::MouseMove, at);
        }
    }
    void release(const QPoint& at, bool withPen) {
        withPen ? list.pen(QEvent::TabletRelease, at) : list.mouse(QEvent::MouseButtonRelease, at);
        QCoreApplication::processEvents();
    }
};

// Each channel within `within` of the other colour's.
bool nearly(const QColor& a, const QColor& b, int within) {
    return std::abs(a.red() - b.red()) <= within && std::abs(a.green() - b.green()) <= within && std::abs(a.blue() - b.blue()) <= within;
}

// `share` of `over` on `under`.
QColor mixed(const QColor& over, const QColor& under, double share) {
    const auto mix = [share](int a, int b) { return int(std::lround(a * share + b * (1.0 - share))); };
    return {mix(over.red(), under.red()), mix(over.green(), under.green()), mix(over.blue(), under.blue())};
}

constexpr int kRounding = 2;  // of 255: two blends' rounding

// The part of `region` drawn in the drop bar's colour, its smoothed edges left out.
QRect ringColoured(const QImage& shot, const QRect& region) {
    constexpr int kSolid = 24;  // of 255, clear of a chosen row's blue
    QRect found;
    for (int y = region.top(); y <= region.bottom(); ++y)
        for (int x = region.left(); x <= region.right(); ++x)
            if (nearly(shot.pixelColor(x, y), Theme::color(Theme::Token::FocusRing), kSolid))
                found |= QRect(x, y, 1, 1);
    return found;
}

}

// The dragged rows stay in their places, chosen, at half strength over the card; the other rows are as they were.
TEST(LayerPanel, DraggedRowsHalfStrength) {
    for (const bool withPen : {false, true}) {
        SCOPED_TRACE(withPen ? "pen" : "mouse");
        ButtonDrag d;
        Sample& s = d.s;
        d.choose({s.bottom, s.top});
        const QImage still = d.shot();
        const QPoint bin = d.on("deleteButton");
        d.hold(s.top, bin, withPen);
        const QImage dragging = d.shot();
        for (const LayerId id : {s.top, s.bottom}) {
            const QRect box = d.box(id);
            int off = 0;
            for (int y = box.top(); y <= box.bottom(); ++y)
                for (int x = box.left(); x <= box.right(); ++x)
                    off += !nearly(dragging.pixelColor(x, y), mixed(still.pixelColor(x, y), Theme::color(Theme::Token::Surface), 0.5),
                                   kRounding);
            EXPECT_EQ(off, 0) << (id == s.top ? "the top row" : "the bottom row");
        }
        for (const LayerId id : {s.folder, s.inner1, s.inner2})
            EXPECT_EQ(differing(still, dragging, d.box(id)), 0);
        EXPECT_EQ(d.panel.selectedLayers().size(), 2u);
        if (!withPen) {
            EXPECT_TRUE(d.save(bin, QStringLiteral("layer_drag_onto_button")));
        }
        d.release(QPoint(-test::px(200), bin.y()), withPen);
    }
}

// However a drag ends, the rows, the cursor and the buttons are as before it, nothing moves, and the next drag is a drag.
TEST(LayerPanel, EveryEndPutsTheListBack) {
    Document other{QSize(64, 48), Qt::white};
    const QPoint away(-test::px(200), test::px(20));
    struct End {
        const char* how;
        std::function<void(ButtonDrag&, bool withPen)> end;
    };
    const End ends[] = {
        {"let go outside", [&](ButtonDrag& d, bool withPen) { d.release(away, withPen); }},
        {"Escape",
         [](ButtonDrag& d, bool) {
             QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
             QCoreApplication::sendEvent(d.list.view, &escape);
         }},
        {"its release lost, then a move", [](ButtonDrag& d, bool withPen) { d.list.hover(d.list.onRow(d.s.folder), withPen); }},
        {"its release lost, then a press",
         [](ButtonDrag& d, bool withPen) {
             const QPoint at = d.list.onRow(d.s.top);
             withPen ? d.list.pen(QEvent::TabletPress, at) : d.list.mouse(QEvent::MouseButtonPress, at);
         }},
        {"the panel hidden",
         [](ButtonDrag& d, bool) {
             d.card->hide();
             d.card->show();
         }},
        {"the list greyed",
         [](ButtonDrag& d, bool) {
             d.panel.setFramesSelected(true);
             d.panel.setFramesSelected(false);
         }},
        {"another canvas",
         [&](ButtonDrag& d, bool) {
             d.panel.setDocument(&other);
             EXPECT_EQ(d.list.view->viewport()->cursor().shape(), Qt::ArrowCursor);
             d.panel.setDocument(&d.s.doc);
             d.choose({d.s.bottom, d.s.top});
         }},
    };
    for (const bool withPen : {false, true})
        for (const End& e : ends) {
            SCOPED_TRACE(std::string(withPen ? "pen, " : "mouse, ") + e.how);
            ButtonDrag d;
            Sample& s = d.s;
            const QWidget* viewport = d.list.view->viewport();
            d.choose({s.bottom, s.top});
            const QImage still = d.stillShot();
            const Ids order = s.children(kNoLayer);
            d.hold(s.top, d.list.onRow(s.inner1), withPen);
            ASSERT_EQ(viewport->cursor().shape(), Qt::BitmapCursor);
            if (withPen) {  // some desktops move the mouse with the pen, its button up
                d.list.hover(d.list.onRow(s.inner1), false);
                EXPECT_EQ(viewport->cursor().shape(), Qt::BitmapCursor);
            }
            e.end(d, withPen);
            EXPECT_EQ(viewport->cursor().shape(), Qt::ArrowCursor);
            EXPECT_EQ(differing(still, d.stillShot(), still.rect()), 0);
            EXPECT_EQ(d.button("deleteButton")->property("drop").toString(), QString());
            EXPECT_EQ(s.children(kNoLayer), order);
            EXPECT_EQ(s.steps(), 0);

            d.hold(s.top, d.on("newLayerButton"), withPen);
            EXPECT_EQ(viewport->cursor().shape(), Qt::BitmapCursor);
            d.release(d.on("newLayerButton"), withPen);
            EXPECT_EQ(s.steps(), 1);
        }
}

// Another window comes to the front with the button or the pen still down (Alt+Tab, another program's message): the drag ends there, and
// the moves and the release that may still come do nothing.
TEST(LayerPanel, LeavingTheWindowEndsDrag) {
    for (const bool withPen : {false, true}) {
        SCOPED_TRACE(withPen ? "pen" : "mouse");
        ButtonDrag d;
        Sample& s = d.s;
        const QWidget* viewport = d.list.view->viewport();
        QWidget elsewhere;
        elsewhere.show();
        d.card->activateWindow();
        QCoreApplication::processEvents();
        ASSERT_TRUE(d.card->isActiveWindow());
        d.choose({s.bottom, s.top});
        const Ids order = s.children(kNoLayer);
        d.hold(s.top, d.list.onRow(s.inner1), withPen);
        ASSERT_EQ(viewport->cursor().shape(), Qt::BitmapCursor);

        elsewhere.activateWindow();
        QCoreApplication::processEvents();
        ASSERT_FALSE(d.card->isActiveWindow());
        EXPECT_EQ(viewport->cursor().shape(), Qt::ArrowCursor);
        EXPECT_EQ(d.button("deleteButton")->property("drop").toString(), QString());
        d.moveOn(d.list.onRow(s.inner1), d.list.onRow(s.folder), withPen);
        EXPECT_EQ(viewport->cursor().shape(), Qt::ArrowCursor) << "moved on, still pressed";
        d.release(d.list.onRow(s.folder), withPen);
        EXPECT_EQ(s.children(kNoLayer), order);
        EXPECT_EQ(s.steps(), 0);

        d.card->activateWindow();
        QCoreApplication::processEvents();
        d.hold(s.top, d.on("newLayerButton"), withPen);
        EXPECT_EQ(viewport->cursor().shape(), Qt::BitmapCursor) << "the next drag";
        d.release(d.on("newLayerButton"), withPen);
        EXPECT_EQ(s.steps(), 1);
    }
}

// The cursor of a drag: an arrow with a file, its hot spot the arrow's point, drawn for the screen's own scale. The same for one layer
// and several, over the list and over the buttons.
TEST(LayerPanel, DragCursorIsAnArrowAndFile) {
    QImage before;
    for (const bool several : {false, true}) {
        SCOPED_TRACE(several ? "two layers" : "one layer");
        ButtonDrag d;
        Sample& s = d.s;
        several ? d.choose({s.bottom, s.top}) : d.choose({s.top});
        const QWidget* viewport = d.list.view->viewport();
        d.hold(s.top, d.list.onRow(s.inner1), false);
        const QCursor cursor = viewport->cursor();
        ASSERT_EQ(cursor.shape(), Qt::BitmapCursor);
        const double scale = viewport->devicePixelRatioF();
        EXPECT_EQ(cursor.pixmap().devicePixelRatio(), scale);
        EXPECT_EQ(cursor.pixmap().deviceIndependentSize(), QSizeF(28, 28));
        const QImage image = cursor.pixmap().toImage();
        const auto inkAt = [&](const QPointF& at) { return qAlpha(image.pixel((at * scale).toPoint())); };
        EXPECT_GT(inkAt(cursor.hotSpot() + QPointF(1, 2)), 200) << "the arrow, just inside its point";
        for (int i = 0; i < 28; ++i) {
            EXPECT_EQ(inkAt(QPointF(i, 0)), 0) << "nothing above the point";
            EXPECT_EQ(inkAt(QPointF(0, i)), 0) << "nor left of it";
        }
        EXPECT_GT(inkAt(QPointF(17, 20)), 200) << "the file, at its lower right";
        d.moveOn(d.list.onRow(s.inner1), d.on("deleteButton"), false);
        EXPECT_EQ(viewport->cursor().pixmap().toImage(), image) << "over a button";
        if (several) {
            EXPECT_EQ(image, before);
        }
        before = image;
        EXPECT_TRUE(test::saveScreenshot(cursor.pixmap(), QStringLiteral("layer_drag_cursor")));
        d.release(QPoint(-test::px(200), 0), false);
    }
}

// The drop bar: a line where the layers land, its ring at the left of that level's rows, whether that is in a folder or outside it.
TEST(LayerPanel, DropBarStartsAtItsLevel) {
    ButtonDrag d;
    Sample& s = d.s;
    d.choose({s.bottom, s.top});
    struct Case {
        LayerId over;  // the bar goes above it
        const char* where;
    };
    for (const Case& c : {Case{s.inner1, "inside the folder"}, Case{s.folder, "outside it"}}) {
        SCOPED_TRACE(c.where);
        const QPoint at = d.list.topEdgeOf(c.over);
        d.hold(s.top, at, false);
        const QImage shot = d.shot();
        const QRect box = d.box(c.over);
        const int half = test::px(8) / 2;  // of the ring
        const QRect bar = ringColoured(shot, QRect(0, box.top() - half - 1, shot.width(), 2 * half + 2));
        ASSERT_FALSE(bar.isEmpty());
        EXPECT_NEAR(bar.right(), box.right() - test::px(4), 1);
        EXPECT_EQ(shot.pixelColor(box.right() - test::px(8), box.center().y()), Theme::color(Theme::Token::Surface))
            << "the row under the pointer isn't drawn as hovered";
        const QRect line = ringColoured(shot, QRect(box.center().x(), box.top() - half - 1, 1, 2 * half + 2));
        EXPECT_EQ(line.height(), test::px(2));
        EXPECT_EQ(line.top(), box.top() - test::px(2) / 2) << "between the two rows";
        int left = d.box(s.top).left();  // the first thing drawn between the rows: the ring, all smoothed edge at a small size
        while (left < shot.width() - 1 && nearly(shot.pixelColor(left, line.top()), Theme::color(Theme::Token::Surface), 2 * kRounding))
            ++left;
        EXPECT_NEAR(left, box.left() + test::px(3), 1);
        if (test::px(8) - 2 * test::px(2) >= 3) {  // smaller, the ring's middle is all smoothed edge
            EXPECT_TRUE(nearly(shot.pixelColor(box.left() + test::px(3) + half, line.center().y()), Theme::color(Theme::Token::Surface),
                               2 * kRounding))
                << "the ring is open";
        }
        if (c.over == s.inner1) {
            EXPECT_TRUE(d.save(at, QStringLiteral("layer_drag_between")));
        }
        d.release(QPoint(-test::px(200), 0), false);
    }
}

// Above the first row and below the last one, at the list's own edges, the ring and the line are as whole as between two rows.
TEST(LayerPanel, DropBarWholeAtTheEdges) {
    ButtonDrag d;
    Sample& s = d.s;
    for (int i = 0; i < 12; ++i)
        ASSERT_TRUE(s.doc.addLayer());
    QCoreApplication::processEvents();
    // The list as tall as whole rows, so its last row ends at its bottom edge.
    const int spare = d.list.view->viewport()->height() % d.list.view->visualRect(d.list.model->indexOf(s.doc.currentLayerId())).height();
    d.card->resize(d.card->width(), d.card->height() - spare);
    QCoreApplication::processEvents();
    QScrollBar* bar = d.list.view->verticalScrollBar();
    ASSERT_GT(bar->maximum(), 0) << "more rows than the list shows";
    const QRect view = d.list.view->viewport()->rect();
    const auto barAt = [&](int y) {
        const QModelIndex row = d.list.view->indexAt(QPoint(view.center().x(), view.center().y()));
        const QPoint from = d.list.onRow(d.list.model->layerAt(row));
        d.list.mouse(QEvent::MouseButtonPress, from);
        d.moveOn(from, QPoint(from.x(), y), false);
        const QRect found = ringColoured(d.shot(), d.inShot(view));
        d.release(QPoint(-test::px(200), y), false);
        return found;
    };
    bar->setValue(0);
    const QModelIndex second = d.list.view->indexAt(QPoint(view.center().x(), test::px(60)));
    const QRect between = barAt(d.list.view->visualRect(second).top() + 1);
    ASSERT_FALSE(between.isEmpty());
    for (const bool top : {true, false}) {
        SCOPED_TRACE(top ? "the top" : "the bottom");
        bar->setValue(top ? 0 : bar->maximum());
        const QRect found = barAt(top ? 1 : view.bottom());
        EXPECT_NEAR(found.height(), between.height(), 1);
        EXPECT_EQ(found.left(), between.left());
        EXPECT_EQ(found.right(), between.right());
        EXPECT_NEAR(top ? found.top() : found.bottom(), top ? d.inShot(view).top() : d.inShot(view).bottom(), 3);
    }
}

// Dropped on a folder, layers go into it: its row is outlined in the bar's colour with a faint fill, and there is no bar.
TEST(LayerPanel, DropFolderIsOutlined) {
    ButtonDrag d;
    Sample& s = d.s;
    d.choose({s.bottom, s.top});
    const QImage still = d.shot();
    const QPoint at = d.list.onRow(s.folder);
    d.hold(s.top, at, false);
    const QImage shot = d.shot();
    const QRect box = d.box(s.folder);
    const QColor ring = Theme::color(Theme::Token::FocusRing), surface = Theme::color(Theme::Token::Surface);
    const QRect outline = ringColoured(shot, box);
    EXPECT_NEAR(outline.left(), box.left() + 1, 1);
    EXPECT_NEAR(outline.right(), box.right() - 1, 1);
    EXPECT_NEAR(outline.top(), box.top() + 1, 1);
    EXPECT_NEAR(outline.bottom(), box.bottom() - 1, 1);
    const QPoint clear(box.right() - test::px(8), box.center().y());  // right of the names
    EXPECT_TRUE(nearly(still.pixelColor(clear), surface, 0));
    EXPECT_TRUE(nearly(shot.pixelColor(clear), mixed(ring, surface, 0.15), kRounding));
    EXPECT_EQ(differing(still, shot, d.box(s.inner1)), 0) << "the layers in it are as they were";
    EXPECT_TRUE(d.save(at, QStringLiteral("layer_drag_onto_folder")));
    d.release(at, false);
    EXPECT_EQ(s.children(s.folder), (Ids{s.inner1, s.inner2, s.bottom, s.top}));
}

// A layer dragged onto New Layer, Duplicate, Clear or Delete has that done to it, with the pen and the mouse alike, as one undo step.
TEST(LayerPanel, ButtonsTakeADraggedLayer) {
    for (const bool withPen : {false, true}) {
        SCOPED_TRACE(withPen ? "pen" : "mouse");
        ButtonDrag d;
        Sample& s = d.s;
        Sample::must(s.doc.fillLayer(s.bottom, Qt::red));
        d.choose({s.top});  // not the one dragged: the press chooses it

        d.list.drag(d.list.onRow(s.bottom), d.on("newLayerButton"), withPen);
        const LayerId added = s.doc.currentLayerId();
        EXPECT_EQ(s.children(kNoLayer), (Ids{s.bottom, added, s.folder, s.top})) << "a new layer above the one dragged";
        EXPECT_EQ(s.steps(), 1);

        d.list.drag(d.list.onRow(s.bottom), d.on("duplicateButton"), withPen);
        const LayerId copy = s.doc.currentLayerId();
        EXPECT_EQ(s.children(kNoLayer), (Ids{s.bottom, copy, added, s.folder, s.top}));
        EXPECT_FALSE(s.doc.layer(copy)->pixels.isEmpty());
        EXPECT_EQ(s.steps(), 2);

        d.list.drag(d.list.onRow(s.bottom), d.on("clearLayerButton"), withPen);
        EXPECT_TRUE(s.doc.layer(s.bottom)->pixels.isEmpty());
        EXPECT_FALSE(s.doc.layer(copy)->pixels.isEmpty());
        EXPECT_EQ(s.steps(), 3);

        d.list.drag(d.list.onRow(s.folder), d.on("deleteButton"), withPen);
        EXPECT_EQ(s.children(kNoLayer), (Ids{s.bottom, copy, added, s.top})) << "the folder went, with what it held";
        EXPECT_EQ(s.steps(), 4);
        EXPECT_TRUE(d.refused.isEmpty()) << d.refused.join(QLatin1Char(' ')).toStdString();

        // The next click is a click.
        d.list.drag(d.list.onRow(copy), d.list.onRow(copy), withPen);
        EXPECT_EQ(s.doc.currentLayerId(), copy);
        EXPECT_EQ(s.steps(), 4);
    }
}

TEST(LayerPanel, ButtonsTakeSeveralDragged) {
    for (const bool withPen : {false, true}) {
        SCOPED_TRACE(withPen ? "pen" : "mouse");
        ButtonDrag d;
        Sample& s = d.s;
        for (const LayerId id : {s.bottom, s.inner2})
            Sample::must(s.doc.fillLayer(id, Qt::red));

        // New Layer is greyed while several are chosen, but takes them: one new layer, above the topmost.
        d.choose({s.bottom, s.inner2});
        ASSERT_FALSE(d.button("newLayerButton")->isEnabled());
        d.list.drag(d.list.onRow(s.bottom), d.on("newLayerButton"), withPen);
        const LayerId added = s.doc.currentLayerId();
        EXPECT_EQ(s.children(s.folder), (Ids{s.inner1, s.inner2, added}));
        EXPECT_EQ(s.steps(), 1);
        Sample::must(s.doc.undo());

        d.choose({s.bottom, s.inner2});
        d.list.drag(d.list.onRow(s.bottom), d.on("clearLayerButton"), withPen);
        EXPECT_TRUE(s.doc.layer(s.bottom)->pixels.isEmpty());
        EXPECT_TRUE(s.doc.layer(s.inner2)->pixels.isEmpty());
        EXPECT_EQ(s.steps(), 1);

        d.choose({s.bottom, s.inner2});
        d.list.drag(d.list.onRow(s.inner2), d.on("duplicateButton"), withPen);
        EXPECT_EQ(s.children(kNoLayer).size(), 4u);
        EXPECT_EQ(s.children(s.folder).size(), 3u);
        EXPECT_EQ(s.steps(), 1);
        EXPECT_EQ(d.panel.selectedLayers().size(), 2u) << "the copies chosen, as the button leaves them";
        Sample::must(s.doc.undo());

        d.choose({s.top, s.bottom, s.inner2});
        d.list.drag(d.list.onRow(s.bottom), d.on("deleteButton"), withPen);
        EXPECT_EQ(s.children(kNoLayer), Ids{s.folder});
        EXPECT_EQ(s.children(s.folder), Ids{s.inner1});
        EXPECT_EQ(s.steps(), 1);
    }
}

// Let go anywhere else outside the list, or after Escape, a drag changes nothing: not over the other buttons, the settings or past the
// panel's edges. Before, a drop there put the layer at the bottom.
TEST(LayerPanel, DropElsewhereChangesNothing) {
    for (const bool withPen : {false, true}) {
        SCOPED_TRACE(withPen ? "pen" : "mouse");
        ButtonDrag d;
        Sample& s = d.s;
        d.choose({s.top});
        const Ids order = s.children(kNoLayer);
        const QRect view = d.list.view->viewport()->rect();
        for (const char* name : {"newFolderButton", "mergeDownButton", "mergeLayersButton", "newMaskButton", "applyMaskButton",
                                 "blendModeCombo", "opacityBar"}) {
            d.list.drag(d.list.onRow(s.top), d.on(name), withPen);
            EXPECT_EQ(s.steps(), 0) << name;
        }
        const int past = test::px(200);  // well outside the panel
        for (const QPoint& at : {QPoint(-past, view.center().y()), QPoint(view.right() + past, view.center().y()),
                                 QPoint(view.center().x(), view.bottom() + past), QPoint(view.center().x(), -4 * past)}) {
            d.list.drag(d.list.onRow(s.top), at, withPen);
            EXPECT_EQ(s.steps(), 0) << at.x() << ", " << at.y();
        }

        // Escape over Delete, the button still held and moved on over it before it is let go.
        const QPoint bin = d.on("deleteButton");
        d.hold(s.top, bin, withPen);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(d.list.view, &escape);
        d.moveOn(bin, d.list.onRow(s.top), withPen);
        d.moveOn(d.list.onRow(s.top), bin, withPen);
        d.release(bin, withPen);
        EXPECT_EQ(s.steps(), 0) << "after Escape";
        EXPECT_EQ(s.children(kNoLayer), order);
        EXPECT_TRUE(d.refused.isEmpty());
        EXPECT_TRUE(d.button("mergeDownButton")->isEnabled()) << "the buttons as they were";

        // And the next drag works.
        d.list.drag(d.list.onRow(s.top), bin, withPen);
        EXPECT_EQ(s.children(kNoLayer), (Ids{s.bottom, s.folder}));
    }
}

// Escape ends the drag even while something else in the window takes Escape first, as the open Composites popup does (a filter on the
// application): the layer held over Delete stays.
TEST(LayerPanel, EscapeEndsTheDragFirst) {
    struct TakesEscape : QObject {
        bool eventFilter(QObject*, QEvent* event) override {
            return event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape;
        }
    } other;
    for (const bool withPen : {false, true}) {
        SCOPED_TRACE(withPen ? "pen" : "mouse");
        ButtonDrag d;
        qApp->installEventFilter(&other);
        d.choose({d.s.top});
        const QPoint bin = d.on("deleteButton");
        d.hold(d.s.top, bin, withPen);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(&d.panel, &escape);  // wherever the keyboard is
        d.release(bin, withPen);
        EXPECT_EQ(d.s.steps(), 0);
    }
}

// A drop is refused as the button's click is, with its message; a greyed Delete takes none.
TEST(LayerPanel, DropsRefusedAsTheButtons) {
    ButtonDrag d;
    Sample& s = d.s;
    Sample::must(s.doc.fillLayer(s.bottom, Qt::red));
    setProps(s.doc, s.bottom, [](LayerProps& p) { p.locked = true; });
    d.choose({s.bottom});
    d.list.drag(d.list.onRow(s.bottom), d.on("clearLayerButton"), false);
    EXPECT_EQ(d.refused, QStringList{describe(EditError::LayerLocked)});
    EXPECT_EQ(s.steps(), 0);

    d.refused.clear();
    d.choose({s.bottom, s.folder, s.top});
    d.list.drag(d.list.onRow(s.top), d.on("deleteButton"), false);
    EXPECT_EQ(d.refused, QStringList{describe(EditError::LastLayer)});
    EXPECT_EQ(s.steps(), 0);

    d.refused.clear();
    Sample::must(s.doc.deleteLayers({s.folder, s.top}));
    d.choose({s.bottom});
    d.hold(s.bottom, d.on("deleteButton"), false);
    EXPECT_FALSE(d.button("deleteButton")->isEnabled()) << "the only layer: greyed while dragging too";
    EXPECT_NE(d.button("deleteButton")->property("drop").toString(), QStringLiteral("over"));
    d.release(d.on("deleteButton"), false);
    EXPECT_TRUE(d.refused.isEmpty());
    EXPECT_EQ(s.children(kNoLayer), Ids{s.bottom});
}

// With the layer's mask as the target, Clear hides all of the mask and Delete removes the mask, the layer staying: what the buttons do.
TEST(LayerPanel, DropsActOnTheMaskTarget) {
    ButtonDrag d;
    Sample& s = d.s;
    Sample::must(s.doc.fillLayer(s.top, Qt::red));
    Sample::must(s.doc.addLayerMask(s.top));
    d.choose({s.top});
    s.doc.setMaskTarget(true);
    // By its name, clear of both thumbnails, which choose the target.
    const auto dropOn = [&](const char* name) {
        const QRect row = d.list.view->visualRect(d.list.model->indexOf(s.top));
        d.list.drag(QPoint(row.right() - test::px(12), row.center().y()), d.on(name), false);
    };
    dropOn("clearLayerButton");
    EXPECT_TRUE(s.doc.layer(s.top)->mask->isEmpty());
    EXPECT_FALSE(s.doc.layer(s.top)->pixels.isEmpty());
    EXPECT_EQ(s.steps(), 1);
    dropOn("deleteButton");
    ASSERT_NE(s.doc.layer(s.top), nullptr);
    EXPECT_FALSE(s.doc.layer(s.top)->mask);
    EXPECT_EQ(s.steps(), 2);
    dropOn("deleteButton");
    EXPECT_EQ(s.doc.layer(s.top), nullptr) << "without a mask, the layer";
}

// While layers are dragged the four buttons that take them stay on, the others are greyed, and the one under the pointer is filled with
// the accent, until it is past the panel. Nothing else is drawn over the panel, for one layer or several.
TEST(LayerPanel, DragShowsOnTheButtons) {
    ButtonDrag d;
    Sample& s = d.s;
    const char* const takes[] = {"newLayerButton", "duplicateButton", "clearLayerButton", "deleteButton"};
    const char* const others[] = {"newFolderButton", "mergeDownButton", "mergeLayersButton", "newMaskButton", "applyMaskButton"};
    const QPoint bin = d.on("deleteButton");
    // Just inside the button's top-left corner, clear of its icon.
    const auto fillOf = [&](const char* name) {
        const QWidget* b = d.button(name);
        return d.panel.grab().toImage().pixelColor(b->mapTo(&d.panel, QPoint(test::px(4), test::px(4))) * d.panel.devicePixelRatioF());
    };
    for (const bool several : {false, true}) {
        SCOPED_TRACE(several ? "three layers" : "one layer");
        several ? d.choose({s.top, s.inner2, s.bottom}) : d.choose({s.bottom});
        const QImage still = d.shot();
        d.hold(s.bottom, bin, false);
        for (const char* name : takes)
            EXPECT_TRUE(d.button(name)->isEnabled()) << name;
        for (const char* name : others)
            EXPECT_FALSE(d.button(name)->isEnabled()) << name;
        EXPECT_EQ(fillOf("deleteButton"), Theme::color(Theme::Token::Accent));
        EXPECT_NE(fillOf("clearLayerButton"), Theme::color(Theme::Token::Accent));
        const QImage dragging = d.shot();
        const int buttonsTop = d.button("newLayerButton")->mapTo(d.card.get(), QPoint()).y();
        const int listTop = d.inShot(d.list.view->viewport()->rect()).top();
        const int buttonsEnd = d.button("deleteButton")->mapTo(d.card.get(), QPoint(0, d.button("deleteButton")->height())).y();
        EXPECT_EQ(differing(still, dragging, QRect(0, 0, still.width(), buttonsTop)), 0) << "the settings above the buttons";
        EXPECT_EQ(differing(still, dragging, QRect(0, buttonsEnd, still.width(), listTop - buttonsEnd)), 0) << "below them";
        EXPECT_EQ(differing(still, dragging, d.box(s.folder)), 0) << "a row not dragged";

        const QPoint away(-test::px(200), bin.y());
        d.moveOn(bin, away, false);
        EXPECT_NE(fillOf("deleteButton"), Theme::color(Theme::Token::Accent));
        d.release(away, false);
        EXPECT_EQ(s.steps(), 0);
        EXPECT_TRUE(d.button("newFolderButton")->isEnabled());
        EXPECT_EQ(d.button("newLayerButton")->isEnabled(), !several);
        EXPECT_EQ(d.button("clearLayerButton")->property("drop").toString(), QString());
    }
}

// The list stays where it is scrolled while its rows are held over the buttons just above it.
TEST(LayerPanel, HeldOverButtonsNoScroll) {
    ButtonDrag d;
    Sample& s = d.s;
    for (int i = 0; i < 12; ++i)
        ASSERT_TRUE(s.doc.addLayer());
    d.choose({s.bottom});
    QCoreApplication::processEvents();
    QScrollBar* bar = d.list.view->verticalScrollBar();
    bar->setValue(bar->maximum());
    ASSERT_GT(bar->value(), 0);
    const int before = bar->value();
    const QPoint bin = d.on("deleteButton");
    const QPoint from = d.list.onRow(s.bottom);
    d.list.mouse(QEvent::MouseButtonPress, from);
    d.list.mouse(QEvent::MouseMove, from - QPoint(0, test::px(20)));
    d.list.mouse(QEvent::MouseMove, from - QPoint(0, test::px(40)));
    d.list.mouse(QEvent::MouseMove, bin);
    wait(400);
    EXPECT_EQ(bar->value(), before);
    d.release(QPoint(-test::px(200), bin.y()), false);
}

// The pen through the window, its mouse events made by Qt or by the platform and late, a quick flick too: one layer deleted by each drop.
TEST(LayerPanel, PenDropDeletesOnlyItsLayer) {
    for (const int steps : {4, 16})
        for (const int lag : {WindowPen::kQtMakesMouse, 0, 1, 3, 8}) {
            SCOPED_TRACE(std::to_string(steps) + " steps, lag " + std::to_string(lag));
            ButtonDrag d;
            Sample& s = d.s;
            d.choose({s.top});
            WindowPen pen{d.list.view, lag};
            pen.steps = steps;
            pen.drag(d.list.onRow(s.top), d.on("deleteButton"));
            EXPECT_EQ(s.children(kNoLayer), (Ids{s.bottom, s.folder}));
            EXPECT_EQ(s.steps(), 1);
        }
}

// The mouse release made from the pen's may never reach the list (a message opened, the window lost the pen): the next tap is still a tap,
// after a drop on Delete and after Escape.
TEST(LayerPanel, PenTapsAfterALostRelease) {
    constexpr int kNeverSent = 1000;  // events behind: more than a drag has
    for (const bool escaped : {false, true}) {
        SCOPED_TRACE(escaped ? "after Escape" : "after a drop");
        ButtonDrag d;
        Sample& s = d.s;
        d.choose({s.top});
        WindowPen pen{d.list.view};
        const QPoint from = d.list.onRow(s.top), bin = d.on("deleteButton");
        pen.send(QEvent::TabletPress, from);
        for (int i = 1; i <= pen.steps; ++i)
            pen.send(QEvent::TabletMove, from + (bin - from) * i / pen.steps);
        if (escaped) {
            QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(d.list.view, &escape);
        }
        pen.lag = kNeverSent;
        pen.send(QEvent::TabletRelease, bin);
        pen.waiting.clear();
        pen.lag = WindowPen::kQtMakesMouse;
        QCoreApplication::processEvents();
        ASSERT_EQ(s.steps(), escaped ? 0 : 1);

        // The row not current now: a drop on Delete makes the folder's the current one.
        ASSERT_NE(s.doc.currentLayerId(), s.bottom);
        const QPoint tap = d.list.onRow(s.bottom);
        pen.send(QEvent::TabletPress, tap);
        pen.send(QEvent::TabletRelease, tap);
        QCoreApplication::processEvents();
        EXPECT_EQ(s.doc.currentLayerId(), s.bottom);
        EXPECT_EQ(d.panel.selectedLayers(), Ids{s.bottom});

        // And the next drag a drag.
        const int before = s.steps();
        pen.drag(d.list.onRow(s.bottom), d.on("newLayerButton"));
        EXPECT_EQ(s.steps(), before + 1);
    }
}

// "When theres more than 2 nested layers, no horizontal scrollbar at the bottom of the layer panel": the list shows its sideways scroll
// bar at its bottom while it has a sideways range, more than two folders deep, and none otherwise. Shift and the wheel still scroll it.
TEST(LayerPanel, SidewaysBarOnlyWhenDeep) {
    test::applyTheme();
    {
        Nested n(2);
        NestedPanel panel(n.doc);
        ASSERT_TRUE(panel.view && panel.model);
        EXPECT_FALSE(panel.view->horizontalScrollBar()->isVisible()) << "two folders deep";
    }
    Nested n(4);
    NestedPanel panel(n.doc);
    ASSERT_TRUE(panel.view && panel.model);
    QScrollBar* sideways = panel.view->horizontalScrollBar();
    ASSERT_TRUE(sideways->isVisible()) << "four folders deep";
    const QRect bar(sideways->mapTo(panel.view, QPoint()), sideways->size());
    EXPECT_GE(bar.top(), panel.viewport()->geometry().bottom()) << "under the rows";
    EXPECT_EQ(sideways->width(), panel.viewport()->width()) << "across the list";
    EXPECT_TRUE(test::saveScreenshot(panel.panel.grab(), QStringLiteral("layer_sideways_bar")));
    wheelDown(panel.viewport(), panel.viewport()->rect().center(), Qt::ShiftModifier);
    EXPECT_GT(sideways->value(), 0) << "Shift and the wheel";

    panel.view->collapse(panel.model->indexOf(n.rows[1]));
    QCoreApplication::processEvents();
    EXPECT_FALSE(sideways->isVisible()) << "folded to two deep";
}

namespace {

// The mask's thumbnail for a layer filled red whose mask is `mask`, on a canvas many times the thumbnail's size, as it was when
// "the mask layer seems to be anti-aliased" (2026-12-17).
QImage maskThumbnailOf(const std::function<SelectionMask(const QSize&)>& mask) {
    Document doc(QSize(1920, 1080), Qt::white);
    const LayerId id = doc.currentLayerId();
    EXPECT_TRUE(doc.fillLayer(id, Qt::red));
    EXPECT_TRUE(doc.addLayerMask(id));
    EXPECT_TRUE(doc.pasteLayerMask(id, mask(doc.size())));
    LayerTreeModel model;
    model.setDocument(&doc);
    return qvariant_cast<QImage>(model.data(model.indexOf(id), LayerTreeModel::MaskThumbRole));
}

}

// A hard square's edges fall part way across thumbnail pixels; they were averaged into a grey rim one pixel wide, which looked
// like a soft mask. Each thumbnail pixel shows the mask's own value where it lies.
TEST(LayerTreeModel, MaskThumbnailHasHardEdges) {
    const QImage thumb = maskThumbnailOf([](const QSize& canvas) {
        return selection::rectangle(canvas, QRectF(713, 176, 600, 400), false);  // edges off the thumbnail's grid
    });
    ASSERT_FALSE(thumb.isNull());
    int white = 0;
    for (int y = 0; y < thumb.height(); ++y)
        for (int x = 0; x < thumb.width(); ++x) {
            const int v = qGray(thumb.pixel(x, y));
            EXPECT_TRUE(v == 0 || v == 255) << "grey " << v << " at " << x << "," << y;
            white += v == 255;
        }
    EXPECT_GT(white, 0) << "the square shows";
}

// A mask that is itself part way, as a soft brush leaves it, still shows grey.
TEST(LayerTreeModel, MaskThumbnailKeepsItsGreys) {
    const QImage thumb = maskThumbnailOf([](const QSize& canvas) {
        SelectionMask half(canvas);
        half.fillRect(QRect(QPoint(0, 0), canvas), SelectionMask::kOne / 2);
        return half;
    });
    ASSERT_FALSE(thumb.isNull());
    const int v = qGray(thumb.pixel(thumb.width() / 2, thumb.height() / 2));
    EXPECT_NEAR(v, 255 / 2, 1);
}

// Feedback (2026-12-17): "Moving the layer seems to change the mask when moving the layer to the corners and back". A layer filled
// over the canvas, its linked square mask moved with it past the top left and back onto the canvas elsewhere: its thumbnail shows
// the square moved alone. What the mask kept where the painting left showed as a white L at the thumbnail's top left.
TEST(LayerTreeModel, MaskThumbnailFollowsLinkedMove) {
    const QRect square(300, 200, 900, 600);
    const QPoint past(-500, -400), back(560, 470);
    Document doc(QSize(1920, 1080), Qt::white);
    const LayerId id = doc.currentLayerId();
    ASSERT_TRUE(doc.fillLayer(id, Qt::red));
    ASSERT_TRUE(doc.setSelection(selection::rectangle(doc.size(), QRectF(square), false)));
    ASSERT_TRUE(doc.addLayerMask(id));
    doc.setMaskTarget(false);  // the layer moves, its linked mask with it
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::None, past));
    ASSERT_TRUE(doc.moveLayerExactly(id, transform::Turn::None, back));
    LayerTreeModel model;
    model.setDocument(&doc);
    const QImage thumb = qvariant_cast<QImage>(model.data(model.indexOf(id), LayerTreeModel::MaskThumbRole));
    const QImage squareAlone =
        maskThumbnailOf([&](const QSize& canvas) { return selection::rectangle(canvas, QRectF(square.translated(past + back)), false); });
    ASSERT_FALSE(thumb.isNull());
    EXPECT_EQ(thumb, squareAlone);
}

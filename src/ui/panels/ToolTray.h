#pragma once

#include "core/tools/ToolBox.h"

#include <QPointer>
#include <QWidget>

class QMenu;
class QScrollArea;

namespace doodlebold {

class ToolGrid;

class ToolTray : public QWidget {
    Q_OBJECT
public:
    explicit ToolTray(ToolBox* tools, QWidget* parent = nullptr);

    // The tool box's one group (the tray had a tab for each before 2026-12-16; ToolBox::setState merges a saved tray's groups).
    int group() const { return 0; }

    QRect cellRect(int index) const;
    int cellAt(const QPoint& pos) const;

    void moveSlotTo(SlotRef from, int cell);

    QMenu* createContextMenu(int cell);

    // How many rows of tools show at once; the rest scroll. The user sets it with the handle under the tray, and it is
    // remembered. A group with fewer rows shows them all.
    static constexpr int kVisibleRows = 3;
    int visibleRows() const { return m_visibleRows; }
    void setVisibleRows(int rows);
    int shownRows() const;
    int groupRows() const;  // the rows of the group shown
    int rowPitch() const;   // from one row's top to the next one's

signals:
    void refused(const QString& message);
    // The tool's right-click menu › Key Shortcut…: Options › Keys at this tool's row.
    void keyShortcutRequested(SlotRef ref);

private:
    void refreshGrid();
    void showCurrentCell();
    void report(const ToolResult<>& result);
    void rename(SlotRef ref);
    static QString keyShortcutText(const QString& key);

    QPointer<ToolBox> m_tools;
    ToolGrid* m_grid = nullptr;
    QScrollArea* m_scroll = nullptr;
    int m_visibleRows = kVisibleRows;

    friend class ToolGrid;
};

}

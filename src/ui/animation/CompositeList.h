#pragma once

#include "ui/Theme.h"
#include "ui/animation/CompositeThumbnails.h"

#include <QAbstractScrollArea>
#include <QPointer>
#include <QTimer>

#include <optional>
#include <set>
#include <vector>

namespace doodlebold {

class Document;

// The Composites popup's rows: every composite of the canvas whose name holds the search, alphabetically, each with its picture,
// what it holds and how often the timeline uses it.
// - Click, Ctrl+click, Shift+click, Ctrl+A and the arrows choose; a double-click opens.
// - Dragging a row drags everything chosen (dragged, dropped), as the Layers panel's list drags layers (row_drag). The pen comes as the
//   mouse events made from it.
// - A drag that starts between or below the rows, or anywhere with Ctrl, draws a selection box, adding to those chosen with Ctrl. It
//   scrolls at the list's edges; Esc brings back what was chosen before it.
// - Ctrl+C, Ctrl+V, Shift+D and Delete are its own while it has the keyboard, not the canvas's.
class CompositeList : public QAbstractScrollArea {
    Q_OBJECT
public:
    // The approved mock's sizes.
    static constexpr Theme::Px kRowHeight{46};   // component metric: a row
    static constexpr Theme::Px kRowGap = Theme::kSpace1;
    static constexpr Theme::Px kPictureWidth{48};   // component metric: a row's picture
    static constexpr Theme::Px kPictureHeight{36};  // component metric, described above

    explicit CompositeList(QWidget* parent = nullptr);

    void setDocument(Document* doc);
    void setSearch(const QString& text);
    // The ones shown, in their order, and of those the ones chosen: with a search on, nothing hidden by it is acted on.
    std::vector<int> shown() const;
    std::vector<int> chosen() const;
    void choose(const std::vector<int>& ids);
    int fullHeight() const;  // of every composite's row, found by the search or not; one row's at least
    QRect rowRect(int row) const;  // in the viewport
    bool isDragging() const { return m_drag != Drag::None; }
    bool dragsRows() const { return m_drag == Drag::Rows; }
    void endDrag();  // nothing is dropped
    void giveUp();   // Esc during a drag: what was chosen before a box is chosen again
    // True when `event`, wherever in the program it goes, shows that the drag under way was let go without the list being told, as when a
    // message opened over it: a new press, or a move with nothing pressed. The pen's drag goes by the pen's events alone, since some
    // desktops (COSMIC) move the mouse with the pen, its button up.
    bool letGoUnseen(const QEvent& event) const;
    // The composites in their alphabetical order, numbers in number order, upper and lower case alike.
    static std::vector<int> alphabetical(const Document& doc);
    static QString usesText(int uses);  // "Used 3 times"

signals:
    void chosenChanged();
    void openRequested(int id);
    void menuRequested(const QPoint& globalPos);
    void copyRequested();
    void pasteRequested();
    void duplicateRequested();
    void deleteRequested();
    void searchRequested();  // Ctrl+F
    void dragged(const QPoint& globalPos);
    void dropped(const QPoint& globalPos);
    void dragEnded();  // dropped, or given up

protected:
    bool viewportEvent(QEvent* event) override;
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    struct Row {
        int id = 0;
        QColor colour;
        QString name;
        QString about;
        bool open = false;
        QColor ink;  // on its colour, the open one's
    };
    enum class Drag {
        None,
        Pending,
        Rows,
        Box
    };

    void readRows();
    int rowAt(const QPoint& pos) const;
    int rowOf(int id) const;
    void clickRow(int row, Qt::KeyboardModifiers mods);
    void step(int by, bool extend);
    void showRow(int row);
    void paintRow(QPainter& p, const QRect& r, const Row& row);
    void startBox();
    void moveBox();
    QPoint inList(const QPoint& pos) const;
    void setChosen(std::set<int> ids);

    QPointer<Document> m_doc;
    CompositeThumbnails m_thumbs;
    QString m_search;
    std::vector<Row> m_rows;
    std::set<int> m_chosen;
    int m_anchor = 0;  // the composite Shift+click and Shift+arrows reach from, and
    int m_cursor = 0;  // the last one they reached

    Drag m_drag = Drag::None;
    bool m_byPen = false;  // what pressed
    bool m_penDown = false;  // on the tablet: the mouse events made from its last ones may still be on their way
    QPoint m_pressPos;    // in the viewport
    QPoint m_pointer;     // there too, wherever it went
    int m_pressedId = 0;  // the composite pressed, 0 for none: its row may move or go before the release
    bool m_adds = false;  // pressed with Ctrl, let go of since or not
    bool m_wasChosen = false;
    QPoint m_boxStart;    // in the list, scrolled or not
    std::set<int> m_boxBase;
    QTimer m_boxScroll;
};

}

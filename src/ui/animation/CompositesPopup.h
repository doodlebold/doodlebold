#pragma once

#include "ui/Theme.h"

#include <QFrame>
#include <QList>
#include <QPointer>

#include <vector>

class QLabel;
class QLineEdit;
class QToolButton;

namespace doodlebold {

class CompositeList;
class Document;

// The Composites popup, over the timeline: every composite of the canvas, to drag onto a track, open, copy, rename or delete. It is
// a plain child of the window, not a popup window of Qt's, so it stays open while the timeline under it is used; the Composites
// button, Esc and a press on a canvas close it. It asks for its commands by signal, as TimelinePanel does.
class CompositesPopup : public QFrame {
    Q_OBJECT
public:
    // The approved mock's sizes.
    static constexpr Theme::Px kWidth{320};       // component metric: the popup
    static constexpr Theme::Px kListHeight{252};  // component metric: its list at most, five rows; more scroll

    explicit CompositesPopup(QWidget* window);

    void setDocument(Document* doc);
    // Above `card`, its right edge on `button`'s.
    void placeOver(const QWidget* card, const QWidget* button);
    void setCanPaste(bool can);  // whether there are copied ones
    CompositeList* list() const { return m_list; }
    std::vector<int> chosen() const;
    // New ones made by Paste or Duplicate, or the one just made or added: the search is cleared so they show.
    void choose(const std::vector<int>& ids);

signals:
    void newRequested();
    void openRequested(int id);
    void renameRequested(int id);
    void colourRequested(const std::vector<int>& ids, int which);  // colour_menu's
    void copyRequested(const std::vector<int>& ids);
    void pasteRequested();
    void duplicateRequested(const std::vector<int>& ids);
    void deleteRequested(const std::vector<int>& ids);
    void dragged(const QPoint& globalPos);
    void dropped(const std::vector<int>& ids, const QPoint& globalPos);
    void dragEnded();
    void closed();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    QToolButton* tool(const char* name, const char* icon, const QString& tip, const QString& keys = {});
    void showMenu(const QPoint& globalPos);
    QToolButton* dropButtonAt(const QPoint& globalPos) const;  // of m_takeDrops, the one there, if it is on
    void showDrag(const QPoint& globalPos);
    void hideDrag();
    void drop(const QPoint& globalPos);
    void sync();
    void syncDrops();
    void fitList();
    void follow();  // its card, moved or of another size
    bool takesEsc(QWidget* w, QEvent* event);

    QPointer<Document> m_doc;
    CompositeList* m_list;
    QLineEdit* m_search;
    QLabel* m_count;
    QToolButton* m_new;
    QToolButton* m_open;
    QToolButton* m_copy;
    QToolButton* m_paste;
    QToolButton* m_duplicate;
    QToolButton* m_delete;
    QPointer<const QWidget> m_card;    // placeOver's, which it follows while it shows
    QPointer<const QWidget> m_button;
    QList<QToolButton*> m_takeDrops;  // the buttons that take composites dragged from the list: a drop is a click with those chosen
    bool m_canPaste = false;
    bool m_menuOpen = false;
};

}

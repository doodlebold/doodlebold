#pragma once

#include <QPixmap>
#include <QPointer>
#include <QString>
#include <QWidget>

class QAbstractButton;

namespace doodlebold {

class Document;
class CompositePillButton;

// The pill at the top of a canvas that says which composite its picture is from.
// - Inside a composite: filled with its colour, "Editing Walk · Frame 4 of 8", and the way back.
// - In the main timeline, on a block of the current track: a quiet one, "Walk · Frame 4 of 8 · Repeat 2 of 3", and Open.
// It lies over the canvas without being its child: a pen or mouse press on it never reaches the canvas, and what it draws again
// is itself alone. Its width stays while the playhead moves, so the numbers don't shift it about.
class CompositePill : public QWidget {
    Q_OBJECT
public:
    CompositePill(Document* doc, QWidget* parent);

    bool isWanted() const { return m_shown.composite != 0; }
    // The most it may be wide. With less than it needs the numbers go first, then the name is cut; the button always stays.
    void setRoom(int width);
    QString text() const;  // what it says before its button, as it shows
    QAbstractButton* button() const;

signals:
    void changed();  // wanted or not any more, or another width: to be placed again
    void openRequested(int composite, int beat);
    void closeRequested();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    struct Shown {
        int composite = 0;  // 0: none
        bool editing = false;
        QString name;
        QColor colour;
        int beats = 1;  // how long it plays once,
        int repeats = 1;  // and how often, begun ones counted
        int beat = 0;  // where the playhead is in it, from 0,
        int repeat = 0;  // and in which repeat

        bool operator==(const Shown&) const = default;
        bool onlyMovedFrom(const Shown& other) const;
    };

    static Shown shownIn(const Document& doc);
    void sync();
    void fit();
    QString title(const QString& name) const;
    QString place(const QString& beat, const QString& repeat) const;

    QPointer<Document> m_doc;
    Shown m_shown;
    CompositePillButton* m_button;
    int m_room = QWIDGETSIZE_MAX;
    QString m_cutTitle;  // the name as it fits, "Editing " before it inside a composite
    QColor m_ink;  // on the composite's colour, inside it
    QPixmap m_pencil;
    QRect m_mark;   // the pencil's or the dot's,
    QRect m_title;  // the name's,
    QRect m_place;  // and the numbers' places; empty without them
};

}

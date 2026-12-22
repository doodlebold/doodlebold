#pragma once

#include <QString>
#include <QWidget>

namespace doodlebold {

// A tip that points at a button of a dialog and says why it is greyed. It shows by itself while it has something to say and the
// dialog is the active window: under the button with its arrow touching it, or above it where the screen has no room below.
//
// A window of its own, of the tool tip kind: a child of the dialog would be cut off at the dialog's edge, and on Wayland only this
// kind can be placed beside another window. It never takes the keyboard, and lets clicks through to what is under it.
class PointingTip : public QWidget {
    Q_OBJECT
public:
    // `target`, already in its dialog, owns nothing: the tip belongs to the dialog.
    explicit PointingTip(QWidget* target);

    // What the tip says, and the target's accessible description; empty, there is no tip.
    void setText(const QString& text);
    QString text() const { return m_text; }
    // The text's box, in the tip's own coordinates: the rest is the arrow's, and the room for it on the other side.
    QRect bubble() const;
    // The arrow's point, in the tip's own coordinates.
    QPoint point() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void moveEvent(QMoveEvent* event) override;

private:
    void refresh();
    void place();
    // The target's rectangle on the screen.
    QRect targetArea() const;
    bool isUnder() const;

    QWidget* m_target;
    QString m_text;
};

}

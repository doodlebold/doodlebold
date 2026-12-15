#pragma once

#include "ui/Theme.h"

#include <QPointer>
#include <QWidget>

namespace doodlebold {

class Document;
class FrameStrip;

// The track headers folded, for a timeline too narrow for them beside the lanes: row for row with the lanes as they scroll, a
// chip for each track in its label's colour with its name's first letter, the current track's outlined with the accent.
// Clicking a chip makes that track the current one; its tip names the track.
class FoldedTrackHeaders : public QWidget {
    Q_OBJECT
public:
    // px: the chip and a margin either side of it, as the mock's strip.
    static constexpr Theme::Px kWidth{34};  // component metric: the folded track column's width

    FoldedTrackHeaders(FrameStrip* strip, QWidget* parent = nullptr);

    void setDocument(Document* doc);
    // The lanes' vertical scroll, so the chips stay beside their rows.
    void setOffset(int y);

    // A track's chip, in this widget's coordinates; empty when the track isn't there.
    QRect chipRect(int track) const;
    int trackAt(const QPoint& pos) const;

    QSize sizeHint() const override;

signals:
    void trackClicked(int track);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    bool event(QEvent* event) override;

private:
    int trackCount() const;
    QString trackName(int track) const;
    void paintChip(QPainter& p, int track);

    FrameStrip* m_strip;
    QPointer<Document> m_doc;
    int m_offset = 0;
};

}

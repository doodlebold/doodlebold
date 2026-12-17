#pragma once

#include "core/brush/BrushSettings.h"
#include "ui/Theme.h"

#include <QColor>
#include <QImage>
#include <QTimer>
#include <QWidget>

namespace doodlebold {

class BrushPreviewStrip : public QWidget {
    Q_OBJECT
public:
    // The strip's box, px at 100 % (component metrics, at the UI size): its height, and its width asked for and at the least. The
    // engine paints the stroke for the box it has.
    static constexpr Theme::Px kHeight{64};          // component metric, described above
    static constexpr Theme::Px kPreferredWidth{240};  // component metric, described above
    static constexpr Theme::Px kLeastWidth{60};       // component metric, described above
    static constexpr int kRedrawDelayMs = 30;
    // The largest a tip shows, as a share of the strip's height, on a strip too low for the largest tip (a 50 px brush on the
    // strip at a small UI size).
    static constexpr double kLargestShare = 0.8;

    explicit BrushPreviewStrip(QWidget* parent = nullptr);

    // `hue` is the colour wheel's, in degrees, which black, white and grey keep; below 0 it's the colour's own, or red.
    void setBrush(const BrushSettings& settings, const QColor& color, double hue = -1.0);

    const QImage& image();
    int renderCount() const { return m_renderCount; }
    bool redrawPending() const { return m_dirty; }

    QSize sizeHint() const override { return QSize(kPreferredWidth, kHeight); }
    QSize minimumSizeHint() const override { return QSize(kLeastWidth, kHeight); }

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;

private:
    void scheduleRedraw();
    void render();
    QSize pixelSize() const;

    BrushSettings m_settings;
    QColor m_color = Qt::black;
    double m_hue = -1.0;
    QImage m_image;
    ToolType m_shownTool = ToolType::Pencil;  // the tool m_image was made for
    QTimer m_timer;
    bool m_dirty = true;
    int m_renderCount = 0;
};

}

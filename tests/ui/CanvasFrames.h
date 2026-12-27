#pragma once

#include "core/document/Document.h"
#include "core/layers/Compositor.h"
#include "ui/CanvasView.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QTransform>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string_view>
#include <vector>

// The linux-ui-gl preset runs the tests whose names end in OnGl, so one that needs OpenGL under another name fails everywhere: it would
// never run. Where it can't run it skips on the offscreen platform, and fails on a display.
#define DOODLEBOLD_RUNS_ON_GL(canRun)                                                                                                      \
    do {                                                                                                                                   \
        ASSERT_TRUE(std::string_view(testing::UnitTest::GetInstance()->current_test_info()->name()).ends_with("OnGl"))                     \
            << "a test that needs OpenGL ends in OnGl, or no preset runs it";                                                              \
        if (!(canRun)) {                                                                                                                   \
            ASSERT_TRUE(doodlebold::test::isOffscreen()) << "no OpenGL on a display";                                                      \
            GTEST_SKIP() << "needs OpenGL, or a display";                                                                                  \
        }                                                                                                                                  \
    } while (false)
// Begins a test that draws with OpenGL, or has the canvas draw a frame for it (grabFramebuffer).
#define DOODLEBOLD_NEEDS_OPENGL() DOODLEBOLD_RUNS_ON_GL(doodlebold::test::hasOpenGl())
// Begins a test of the frames the canvas shows by itself. The offscreen platform shows none, even where it has OpenGL: Qt's borrows it
// from an X display it can reach, as it does when the tests are started from a desktop's terminal.
#define DOODLEBOLD_NEEDS_SHOWN_FRAMES() DOODLEBOLD_RUNS_ON_GL(!doodlebold::test::isOffscreen() && doodlebold::test::hasOpenGl())

namespace doodlebold::test {

inline bool isOffscreen() {
    return QGuiApplication::platformName() == QLatin1String("offscreen");
}

inline bool hasOpenGl() {
    QOpenGLContext context;
    return context.create();
}

// How long a test waits for something the canvas does within a few frames, before it fails.
constexpr int kFrameWaitMs = 5000;

inline bool waitUntil(const std::function<bool()>& done, int ms = kFrameWaitMs) {
    QElapsedTimer waited;
    waited.start();
    while (!done()) {
        if (waited.elapsed() > ms)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    }
    return true;
}

// The frames a canvas has put on the screen, read as each is shown. grabFramebuffer() draws a frame of its own, so it can't tell whether
// the canvas drew one when it should have.
class ShownFrames {
public:
    explicit ShownFrames(CanvasView& canvas) : m_canvas(canvas) {
        m_connection = QObject::connect(&canvas, &QOpenGLWidget::frameSwapped, &canvas, [this] { read(); });
    }
    ~ShownFrames() { QObject::disconnect(m_connection); }
    ShownFrames(const ShownFrames&) = delete;
    ShownFrames& operator=(const ShownFrames&) = delete;

    // Null before the first.
    const QImage& last() const { return m_last; }
    int count() const { return m_count; }
    // Waits for a frame after those shown so far.
    bool next() {
        const int seen = m_count;
        return waitUntil([&] { return m_count > seen; });
    }
    // Hears of every frame as it's shown.
    std::function<void(const QImage&)> onFrame;

private:
    void read() {
        m_canvas.makeCurrent();
        QImage frame(m_canvas.size() * m_canvas.devicePixelRatio(), QImage::Format_RGBA8888);
        QOpenGLFunctions* gl = m_canvas.context()->functions();
        gl->glBindFramebuffer(GL_FRAMEBUFFER, m_canvas.defaultFramebufferObject());
        gl->glReadPixels(0, 0, frame.width(), frame.height(), GL_RGBA, GL_UNSIGNED_BYTE, frame.bits());
        m_canvas.doneCurrent();
        m_last = QImage(frame.size(), frame.format());
        for (int y = 0; y < frame.height(); ++y)  // OpenGL's rows go up
            std::copy_n(frame.constScanLine(frame.height() - 1 - y), frame.bytesPerLine(), m_last.scanLine(y));
        ++m_count;
        if (onFrame)
            onFrame(m_last);
    }

    CanvasView& m_canvas;
    QMetaObject::Connection m_connection;
    QImage m_last;
    int m_count = 0;
};

// The canvas's layers composited afresh, apart from the picture the document keeps and brings up to date where it was told of a change.
inline QImage layersOf(Document& doc) {
    QImage out(doc.size(), QImage::Format_RGBA8888_Premultiplied);
    Compositor::renderDisplay(doc.displayLayers(), doc.rect(), doc.background(), &out);
    return out;
}

// The same for a view zoomed out by 2^level.
inline QImage reducedLayersOf(Document& doc, int level) {
    const int block = 1 << level;
    QImage out((doc.size().width() + block - 1) / block, (doc.size().height() + block - 1) / block, QImage::Format_RGBA8888_Premultiplied);
    std::vector<QPoint> tiles;
    for (int y = 0; y * Tile::kSize < doc.size().height(); ++y)
        for (int x = 0; x * Tile::kSize < doc.size().width(); ++x)
            tiles.emplace_back(x, y);
    Compositor::renderDisplayTilesReduced(doc.displayLayers(), tiles, doc.background(), level, &out);
    return out;
}

// From the canvas widget's pixels to the document's.
inline QTransform widgetToDocument(const CanvasView& canvas) {
    const QRectF widget(canvas.rect());
    QPolygonF seen = canvas.visibleDocumentArea();
    seen.resize(4);  // without the first corner again at its end: Qt 6.5 maps no quad of five points
    QTransform out;
    EXPECT_TRUE(QTransform::quadToQuad(QPolygonF({widget.topLeft(), widget.topRight(), widget.bottomRight(), widget.bottomLeft()}), seen,
                                       out));
    return out;
}

inline int differenceOf(QRgb a, QRgb b) {
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
}

// How a frame compares with the picture it should show: the pixels compared, those further off than the tolerance, and the most any is
// off, in 8-bit levels of a channel.
struct Match {
    int compared = 0;
    int off = 0;
    int most = 0;
    QPoint firstOff;
};
inline std::ostream& operator<<(std::ostream& out, const Match& m) {
    return out << m.off << " of " << m.compared << " pixels off, by up to " << m.most << ", the first at " << m.firstOff.x() << ", "
               << m.firstOff.y();
}

// `frame` against `picture`, the canvas at 1 / 2^level of its size, pixel for pixel: for a view at a whole zoom (or 1 / 2^level), not
// turned, whose pixels lie on the screen's.
inline Match compareUpright(const CanvasView& canvas, const QImage& frame, const QImage& picture, int level, int tolerance,
                            const std::function<bool(const QPoint&)>& leaveOut = {}) {
    Match m;
    const QTransform toDoc = widgetToDocument(canvas);
    for (int y = 0; y < frame.height(); ++y)
        for (int x = 0; x < frame.width(); ++x) {
            const QPointF at = toDoc.map(QPointF(x + 0.5, y + 0.5));
            const QPoint pixel(int(std::floor(at.x() / (1 << level))), int(std::floor(at.y() / (1 << level))));
            if (!picture.rect().contains(pixel) || (leaveOut && leaveOut(QPoint(x, y))))
                continue;
            const int by = differenceOf(frame.pixel(x, y), picture.pixel(pixel));
            if (by > tolerance && m.off++ == 0)
                m.firstOff = QPoint(x, y);
            m.most = std::max(m.most, by);
            ++m.compared;
        }
    return m;
}

}

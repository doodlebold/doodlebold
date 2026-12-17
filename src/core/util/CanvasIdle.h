#pragma once

#include <QObject>

#include <chrono>
#include <functional>

// Whether the canvas is idle: the one rule every preview waits for (the timeline's thumbnails and with them the track headers',
// the Navigator, and the frame store's packing and previews of frames made by edits). It is idle when no stroke paints, nothing
// holds it busy (a value bar dragged, a transform in progress), and no change has come for kQuietTime; each change starts that
// wait again. One for the whole program, as strokes_painting is: the work it holds back is shared by every canvas.
// A drag of a layer's opacity on a 1080p frame took 1.8 cores while the previews followed it (opacity_drag_bench): the frame
// store packed and previewed every step, the timeline and Navigator refreshed every 250 and 120 ms.
namespace doodlebold::canvas_idle {

// How long after a change the canvas counts as idle. Shorter than the pauses between strokes in three recordings of the pen made
// for the speed work (2026-12-09 to 11: the shortest 420 ms, the medians 500 to 1900 ms), so the previews still follow each stroke
// while drawing; longer than the steps of a value held on a key (about 33 ms apart once repeating) or turned by the wheel, and than
// the 120 and 250 ms the Navigator and the timeline waited before, so a burst of changes makes one preview at its end.
constexpr std::chrono::milliseconds kQuietTime{300};

// A change to a canvas's content (an edit, an undo or redo): the wait for quiet starts again. On the main thread.
void changed();
// Something that keeps the canvas busy while it lasts, however long it goes without a change: a stroke painting
// (Document::setPainting), a value bar dragged, a transform in progress. Counted, each hold() ended by one release(), on the main
// thread. The release is a change: the wait for quiet starts then.
void hold();
void release();
// An RAII hold.
class Hold {
public:
    Hold() { hold(); }
    ~Hold() { release(); }
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
};

// On any thread.
bool idle();
// Returns once the canvas is idle, or `stop` is true. `stop` is asked whenever a hold ends and whenever wakeWaiting() is called.
// Not on the main thread, which alone can end what it waits for.
void waitUntilIdle(const std::function<bool()>& stop);
// Has every waiter ask its `stop` again.
void wakeWaiting();

// Says when the canvas has become idle, on the main thread: preview work waiting for it starts then.
class Notifier : public QObject {
    Q_OBJECT
signals:
    void becameIdle();
};
Notifier& notifier();

}

#pragma once

#include "core/document/Document.h"

#include <QString>

#include <functional>

class QWidget;

namespace doodlebold {

// How long an edit on every frame runs before its progress shows, ms: Export Video's (AnimationController), so a short edit, or
// one on a picture, never flashes a dialog.
inline constexpr int kProgressShowsAfterMs = 300;
// While a worker thread does the work under such a progress bar (runUnderProgress): how long the window handles its events each turn,
// and how long it then waits before looking at the worker again, ms. Export Video's: the bar and Cancel stay responsive while the worker
// keeps the cores.
inline constexpr int kProgressEventsMs = 30;
inline constexpr int kProgressPollMs = 15;

// Every frame of every drawn track: what an edit on every frame changes.
int everyFrameCount(const Animation& animation);

// Runs `edit`, one of Document's edits on every frame (Flip, Rotate, Trim, Canvas Size, Image Size), with a window-modal progress
// bar and Cancel, shown once it has run kProgressShowsAfterMs: on a long animation it goes through the frames one at a time,
// some read back from disk (frames-off-memory research, design part 4). Cancel leaves the canvas as it was.
// The dialog says what runs on how many: `doing` with `frames` for its %1 ("Flipping all 1,440 frames"), then how far it got
// ("312 of 1,440 frames. Cancel leaves the canvas as it was."). An edit that can't be undone partway (an older file's video put
// in as it opens) is `Uncancellable`: no Cancel, and no word of one.
enum class FrameCancel {
    LeavesCanvas,
    Uncancellable
};
EditResult<> withFrameProgress(QWidget* parent, const QString& title, const QString& doing, int frames,
                               const std::function<EditResult<>(const Document::FrameProgress&)>& edit,
                               FrameCancel cancel = FrameCancel::LeavesCanvas);

// Told how far work on a thread is, `done` of `total`; answers false once it must stop.
using WorkProgress = std::function<bool(int done, int total)>;
// Runs `work` on a thread of its own and waits for it, the window handling its events meanwhile (Export Video, GIF and Timelapse, reading a
// video's pictures): under a window-modal progress bar saying `doing`, with Cancel, shown once it has run kProgressShowsAfterMs. The bar
// counts to `total` (0: not known yet) until the work tells another. Returns whether Cancel was pressed.
bool runUnderProgress(QWidget* parent, const QString& title, const QString& doing, int total,
                      const std::function<void(const WorkProgress&)>& work);
}

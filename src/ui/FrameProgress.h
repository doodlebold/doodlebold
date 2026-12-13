#pragma once

#include "core/document/Document.h"

#include <QString>

#include <functional>

class QWidget;

namespace doodlebold {

// How long an edit on every frame runs before its progress shows, ms: Export Video's (AnimationController), so a short edit, or
// one on a picture, never flashes a dialog.
inline constexpr int kProgressShowsAfterMs = 300;
// While a worker thread does the work under such a progress bar (Export Video, reading a video's pictures): how long the window
// handles its events each turn, and how long it then waits before looking at the worker again, ms. Export Video's: the bar and
// Cancel stay responsive while the worker keeps the cores.
inline constexpr int kProgressEventsMs = 30;
inline constexpr int kProgressPollMs = 15;

// Runs `edit`, one of Document's edits on every frame (Flip, Rotate, Trim, Canvas Size, Image Size), with a window-modal progress
// bar and Cancel, shown once it has run kProgressShowsAfterMs: on a long animation it goes through the frames one at a time,
// some read back from disk (frames-off-memory research, design part 4). Cancel leaves the canvas as it was.
EditResult<> withFrameProgress(QWidget* parent, const QString& title,
                               const std::function<EditResult<>(const Document::FrameProgress&)>& edit);

}

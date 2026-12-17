#pragma once

#include "core/document/DocumentState.h"
#include "core/timelapse/Timelapse.h"
#include "core/view/ViewState.h"

#include <QColor>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace doodlebold {

// Everything a file stores about a canvas apart from the undo history; a value type whose pixels are shared tiles, so taking it
// is cheap and a writer can run on it in another thread.
inline constexpr double kDefaultResolution = 72.0;  // what New Canvas starts from, and files without one mean

// A file from before a video's pictures were frames of their own (0.1.4 and earlier): its video, and which of its pictures each
// frame of the track that showed it (a drawn track now) had under it, for the program to put in as raster layers at the bottom of
// those frames, at the video's opacity, once the file is open (AnimationController, through FFmpeg).
struct OlderVideo {
    VideoReference video;
    int track = 0;                               // the track's id
    std::vector<std::pair<int, int>> pictures;   // frame id, picture index
};

struct DocumentContent {
    DocumentState state;
    double resolution = kDefaultResolution;  // pixels per inch
    std::optional<ViewState> view;
    // The timelapse recording, shared with the document that made it; null: none. Only .doodle files keep it.
    std::shared_ptr<const Timelapse> timelapse;
    // Only as a file from before a video's pictures were frames is read: what is left to put in (the reader can't read video).
    std::optional<OlderVideo> olderVideo;

    QSize size() const { return state.layers.size(); }
    const CanvasBackground& background() const { return state.background; }
};

}

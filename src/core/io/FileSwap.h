#pragma once

namespace doodlebold::io {

// Keeps this program's own readers out of saved .doodle files while a save puts the new file in the old one's place. Windows replaces
// no file that is open, not even one opened with leave to delete it (measured on Windows 11, 2026-12-19: MoveFileExW fails with
// error 5), and a frame of a large canvas can take longer to read than the half second the rename is tried for (ReplacingFile). Frames
// are read from the canvas's file on other threads: ahead of the playhead (FrameReadAhead), by the recovery copies' writer and by exports.
// - One gate for every file: a save holds it for a moment, and a reader for one frame.
// - A save that waits goes before readers that come after it, so reading without a pause can't keep it waiting.
// - The same on every system, though only Windows needs it, so the tests everywhere go through it.

// While one lives, no file is put in another's place. Made around opening and reading a saved file; a thread may make one inside
// another, or inside a FileSwap of its own. Nothing that waits for another thread's reading may be waited for meanwhile.
class FileReading {
public:
    FileReading();
    ~FileReading();
    FileReading(const FileReading&) = delete;
    FileReading& operator=(const FileReading&) = delete;
};

// Waits until no other thread reads a saved file, and while it lives the others wait to: made just before the file is replaced, and
// kept until the frames read from it know the new one (DoodleFormat::saveKeepingFrames), or a frame read in between would find its file
// changed and be told unreadable. Never made inside a FileReading of the same thread, which it would wait for.
class FileSwap {
public:
    FileSwap();
    ~FileSwap();
    FileSwap(const FileSwap&) = delete;
    FileSwap& operator=(const FileSwap&) = delete;
};

}

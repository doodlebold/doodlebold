#pragma once

namespace doodlebold {

// Makes the calling thread give way to the app's other threads, such as the one running the interface, except on Windows. There a
// lower priority waits for every other program too, so one that keeps all the cores busy stops a stroke or an effect for as long as
// it runs, and the window with it while that waits for the thread to end. docs/brush-engine/stroke-worker.md has the timings. Where
// a system offers no way to do this, it does nothing either.
void lowerThisThreadsPriority();

}

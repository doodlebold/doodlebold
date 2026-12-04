#pragma once

namespace doodlebold {

// Makes the calling thread give way to the app's other threads, such as the one running the interface. Where a system offers no way
// to do this, it does nothing.
void lowerThisThreadsPriority();

// The same for a thread that paints a stroke, except on Windows. There a lower priority waits for every other program too, so one
// that keeps all the cores busy stops a stroke for as long as it runs. docs/brush-engine/stroke-worker.md has the timings.
void lowerThisStrokeThreadsPriority();

}

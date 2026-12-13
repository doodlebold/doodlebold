#pragma once

#include <functional>

// How many strokes are painting now, on any canvas, so work in the background can leave them the cores. A recovery copy written on
// every thread while a stroke painted left the stroke 0.6 s behind, whatever the copy's priority (parallelForGivingWay, in
// ParallelFor.h, has the timings).
namespace doodlebold::strokes_painting {

// A canvas began or ended painting a stroke (Document::setPainting), both on the same thread.
void began();
void ended();
bool any();
// Whether a stroke this thread began still paints: only this thread can end it, so nothing here may wait for its end.
bool anyHere();
// Returns once no stroke paints, or `stop` is true. `stop` is asked whenever a stroke ends and whenever wakeWaiting() is called.
void waitWhileAny(const std::function<bool()>& stop);
// Has every waiter ask its `stop` again.
void wakeWaiting();

}

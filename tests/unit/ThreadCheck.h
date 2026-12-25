#pragma once

// The thread check (the linux-thread-sanitizer preset) runs the painting 10 to 20 times slower. A test that repeats itself for the sake
// of what it compares, or spreads over many settings, does less of it there: the check looks at which threads meet, which the first
// rounds show, and the everyday tests compare the rest. Every other build does everything, the other sanitizers' too.
//
// Not for a test about threads themselves (races, stopping, waiting, the pool, writing in the background): there each round is another
// chance for two threads to meet badly. And never fewer threads, smaller tips than are shared out, or a tool or a mode left out.

#ifdef __SANITIZE_THREAD__
#define DOODLEBOLD_THREAD_CHECK 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define DOODLEBOLD_THREAD_CHECK 1
#endif
#endif

namespace doodlebold::thread_check {

#ifdef DOODLEBOLD_THREAD_CHECK
inline constexpr bool kRunning = true;
#else
inline constexpr bool kRunning = false;
#endif

// One case in this many of a long spread is run in the thread check. It brings the longest of them, 124 s, to about 10. A prime, and not
// a count that any of the spreads has of a setting, so that stepping by it through settings nested in one another goes through the
// values of each of them, not over and over the same one.
inline constexpr int kStep = 11;

// Whether the thread check leaves out this case, counted from 0.
constexpr bool leftOut(int number, int step = kStep) {
    return kRunning && number % step != 0;
}

// How often to do something: `full`, and in the thread check `fewer`: what brings the test to about 10 s there, or, where the line says
// so, the fewest at which what it compares still holds.
constexpr int rounds(int full, int fewer) {
    return kRunning ? fewer : full;
}

}

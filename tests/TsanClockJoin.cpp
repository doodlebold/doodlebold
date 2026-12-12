// Built into the unit tests in a Linux thread-sanitizer build only (tests/CMakeLists.txt).
//
// Qt 6 joins its threads (QThread::wait, so every QThreadPool) with glibc's pthread_clockjoin_np, which libtsan doesn't intercept.
// The sanitizer never learns that a joined thread is gone, and when glibc gives a new thread the same id it stops on its own
// check ("live_.try_emplace(user_id, tid)" in sanitizer_thread_registry.cpp). Defined in the executable, the call comes here
// first and goes on to pthread_join or pthread_timedjoin_np, which the sanitizer does intercept.
// This file can go once libtsan intercepts pthread_clockjoin_np itself.

#include <pthread.h>

#include <cerrno>
#include <ctime>

namespace {

// Nanoseconds in a second, to carry between a timespec's two fields.
constexpr long long kNanosecondsPerSecond = 1'000'000'000LL;

long long nanoseconds(const timespec& t) {
    return static_cast<long long>(t.tv_sec) * kNanosecondsPerSecond + t.tv_nsec;
}

// The same moment as `deadline` on `clock`, on the real-time clock that pthread_timedjoin_np waits by.
timespec onTheRealTimeClock(clockid_t clock, const timespec& deadline) {
    timespec now{}, realNow{};
    clock_gettime(clock, &now);
    clock_gettime(CLOCK_REALTIME, &realNow);
    const long long real = nanoseconds(realNow) + (nanoseconds(deadline) - nanoseconds(now));
    return {static_cast<time_t>(real / kNanosecondsPerSecond), static_cast<long>(real % kNanosecondsPerSecond)};
}

}

extern "C" int pthread_clockjoin_np(pthread_t thread, void** result, clockid_t clock, const timespec* deadline) {
    if (!deadline)
        return pthread_join(thread, result);
    if (clock == CLOCK_REALTIME)
        return pthread_timedjoin_np(thread, result, deadline);
    if (clock != CLOCK_MONOTONIC)
        return EINVAL;  // the only two clocks glibc's own pthread_clockjoin_np takes
    const timespec real = onTheRealTimeClock(clock, *deadline);
    return pthread_timedjoin_np(thread, result, &real);
}

// Built into the unit tests (tests/CMakeLists.txt).
//
// With no terminal on stderr, as under ctest, Qt sends its messages to journald. libsystemd opens the journal's socket lazily, on
// the first message, without a lock, so two threads' first warnings at once race on it: the thread sanitizer saw a frame read on
// the read-ahead thread and one on the test's thread warn together. The tests' messages go to stderr instead, where ctest keeps
// them with the test's output. Set before main, before any message is written.

#include <QByteArray>
#include <QtGlobal>

namespace {

[[maybe_unused]] const bool kStderrLogging = qputenv("QT_FORCE_STDERR_LOGGING", "1");

}

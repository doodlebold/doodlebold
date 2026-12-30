#include "core/io/FileSwap.h"

#include <atomic>
#include <chrono>
#include <future>
#include <optional>
#include <thread>

#include <gtest/gtest.h>

// The gate between reading saved files and replacing one (FileSwap.h). What a thread does past the gate is told by a future, so a test
// waits for what must happen; only for what must not does it look a moment.
using namespace doodlebold;
using namespace std::chrono_literals;

namespace {

constexpr auto kMoment = 50ms;   // long enough for a thread let through by mistake to show it
constexpr auto kHangsAfter = 20s;

bool happened(const std::future<void>& what) {
    return what.wait_for(kHangsAfter) == std::future_status::ready;
}
bool happenedInAMoment(const std::future<void>& what) {
    return what.wait_for(kMoment) == std::future_status::ready;
}

}

TEST(FileSwap, WaitsForReaders) {
    std::optional<io::FileReading> reading(std::in_place);
    const std::future<void> swapped = std::async(std::launch::async, [] { const io::FileSwap swap; });
    EXPECT_FALSE(happenedInAMoment(swapped));
    reading.reset();
    EXPECT_TRUE(happened(swapped));
}

TEST(FileSwap, KeepsReadersOut) {
    std::optional<io::FileSwap> swap(std::in_place);
    const std::future<void> read = std::async(std::launch::async, [] { const io::FileReading reading; });
    EXPECT_FALSE(happenedInAMoment(read));
    swap.reset();
    EXPECT_TRUE(happened(read));
}

// Readers take turns without a pause between them: a save that waits goes before those that come after it.
TEST(FileSwap, WaitingSwapGoesFirst) {
    std::optional<io::FileReading> first(std::in_place);
    std::atomic<bool> swapped{false};
    const std::future<void> swap = std::async(std::launch::async, [&] {
        const io::FileSwap here;
        swapped = true;
    });
    ASSERT_FALSE(happenedInAMoment(swap));
    std::atomic<bool> readTooSoon{false};
    const std::future<void> second = std::async(std::launch::async, [&] {
        const io::FileReading reading;
        readTooSoon = !swapped;
    });
    EXPECT_FALSE(happenedInAMoment(second));
    first.reset();
    EXPECT_TRUE(happened(swap));
    EXPECT_TRUE(happened(second));
    EXPECT_FALSE(readTooSoon);
}

// A frame's read opens and reads its file inside one of its own, while a save waits; and the save reads the new file inside its swap.
TEST(FileSwap, InsideItselfNeverWaits) {
    std::promise<void> outside, waiting;
    const std::future<void> read = std::async(std::launch::async, [&] {
        const io::FileReading reading;
        outside.set_value();
        waiting.get_future().wait();
        const io::FileReading inside;
    });
    outside.get_future().wait();
    const std::future<void> swapped = std::async(std::launch::async, [] {
        const io::FileSwap swap;
        const io::FileReading inside;
    });
    EXPECT_FALSE(happenedInAMoment(swapped));
    waiting.set_value();
    EXPECT_TRUE(happened(read));
    EXPECT_TRUE(happened(swapped));
}

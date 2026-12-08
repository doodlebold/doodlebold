#include "core/document/Document.h"
#include "core/util/CpuCores.h"
#include "core/util/ParallelFor.h"
#include "core/util/StrokesPainting.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

using namespace doodlebold;

namespace {

// A stroke painting for as long as it is held, however the test ends.
struct PaintingStroke {
    PaintingStroke() { strokes_painting::began(); }
    ~PaintingStroke() { end(); }
    PaintingStroke(const PaintingStroke&) = delete;
    PaintingStroke& operator=(const PaintingStroke&) = delete;
    void end() {
        if (std::exchange(m_painting, false))
            strokes_painting::ended();
    }

private:
    bool m_painting = true;
};

// Items enough, each long enough, for helper threads to start and take some while the caller works.
constexpr int kItems = 400;
constexpr std::chrono::microseconds kItemTakes{500};

struct Ran {
    std::vector<std::atomic<int>> times = std::vector<std::atomic<int>>(kItems);
    std::atomic<int> offTheCaller{0};

    // Runs the items, giving way to strokes, from the calling thread; `during` is called from the first item.
    void run(const std::function<void()>& during = {}) {
        const std::thread::id caller = std::this_thread::get_id();
        parallelForGivingWay(kItems, [&](int i) {
            if (i == 0 && during)
                during();
            ++times[static_cast<std::size_t>(i)];
            if (std::this_thread::get_id() != caller)
                ++offTheCaller;
            std::this_thread::sleep_for(kItemTakes);
        });
    }
    bool eachOnce() const {
        return std::ranges::all_of(times, [](const std::atomic<int>& t) { return t.load() == 1; });
    }
};

}

TEST(StrokesPainting, WhileAStrokePaintsBackgroundWorkRunsOnItsCallerAloneAndEnds) {
    const PaintingStroke stroke;
    Ran ran;
    ran.run();
    EXPECT_TRUE(ran.eachOnce());
    EXPECT_EQ(ran.offTheCaller.load(), 0);
}

TEST(StrokesPainting, WithNoStrokeBackgroundWorkTakesEveryCore) {
    if (cpu_cores::used() < 2)
        GTEST_SKIP() << "one core";
    Ran ran;
    ran.run();
    EXPECT_TRUE(ran.eachOnce());
    EXPECT_GT(ran.offTheCaller.load(), 0);
}

TEST(StrokesPainting, TheHelpersTakeUpTheWorkWhenTheStrokeEnds) {
    if (cpu_cores::used() < 2)
        GTEST_SKIP() << "one core";
    PaintingStroke stroke;
    Ran ran;
    ran.run([&] { stroke.end(); });
    EXPECT_TRUE(ran.eachOnce());
    EXPECT_GT(ran.offTheCaller.load(), 0);
}

TEST(StrokesPainting, ACanvasCountsItsStrokeUntilItEndsOrTheCanvasGoes) {
    ASSERT_FALSE(strokes_painting::any());
    {
        Document doc(QSize(64, 48), Qt::white);
        doc.setPainting(true);
        doc.setPainting(true);
        EXPECT_TRUE(strokes_painting::any());
        doc.setPainting(false);
        EXPECT_FALSE(strokes_painting::any()) << "counted once, however often it's said";
        doc.setPainting(true);
    }
    EXPECT_FALSE(strokes_painting::any()) << "a canvas closed while painting";
}

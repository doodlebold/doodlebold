// The canvas is idle once nothing holds it busy and nothing has changed for the quiet time (canvas_idle). Real time: each test
// waits a little past kQuietTime.
#include "core/document/Document.h"
#include "core/util/CanvasIdle.h"

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

using canvas_idle::kQuietTime;

// A little past the quiet time, so a check after it doesn't race the clock.
constexpr auto kPastQuiet = kQuietTime + std::chrono::milliseconds(100);
// Long enough for a waiting thread to have returned, if it is going to.
constexpr auto kWaiterReturnsWithin = std::chrono::seconds(5);

void waitPastQuiet() {
    std::this_thread::sleep_for(kPastQuiet);
}

}

TEST(CanvasIdle, IsIdleOnceNothingHasChangedForTheQuietTime) {
    canvas_idle::changed();
    EXPECT_FALSE(canvas_idle::idle());
    waitPastQuiet();
    EXPECT_TRUE(canvas_idle::idle());
}

TEST(CanvasIdle, AHoldKeepsItBusyAndItsEndStartsTheWaitForQuiet) {
    {
        const canvas_idle::Hold dragging;
        waitPastQuiet();
        EXPECT_FALSE(canvas_idle::idle());
    }
    EXPECT_FALSE(canvas_idle::idle());
    waitPastQuiet();
    EXPECT_TRUE(canvas_idle::idle());
}

TEST(CanvasIdle, AStrokeKeepsItBusyAndItsEndStartsTheWaitForQuiet) {
    Document doc(QSize(64, 64), Qt::white);
    waitPastQuiet();
    doc.setPainting(true);
    waitPastQuiet();
    EXPECT_FALSE(canvas_idle::idle());
    doc.setPainting(false);
    EXPECT_FALSE(canvas_idle::idle());
    waitPastQuiet();
    EXPECT_TRUE(canvas_idle::idle());
}

// An edit, as an opacity dragged by keys or the wheel is: each one starts the wait again.
TEST(CanvasIdle, AnEditStartsTheWaitAgain) {
    Document doc(QSize(64, 64), Qt::white);
    waitPastQuiet();
    ASSERT_TRUE(canvas_idle::idle());
    LayerProps props = doc.state().layers.find(doc.currentLayerId())->props;
    props.opacity = 40;
    ASSERT_TRUE(doc.setLayerProps(doc.currentLayerId(), props));
    EXPECT_FALSE(canvas_idle::idle());
    waitPastQuiet();
    EXPECT_TRUE(canvas_idle::idle());
    ASSERT_TRUE(doc.undo());
    EXPECT_FALSE(canvas_idle::idle());
}

TEST(CanvasIdle, AWaiterReturnsOnceTheCanvasIsIdleOrItIsStopped) {
    std::atomic<bool> stop{false};
    auto hold = std::make_unique<canvas_idle::Hold>();
    auto waiter = std::async(std::launch::async, [] {
        canvas_idle::waitUntilIdle([] { return false; });
        return canvas_idle::idle();
    });
    EXPECT_EQ(waiter.wait_for(kPastQuiet), std::future_status::timeout);
    hold.reset();
    ASSERT_EQ(waiter.wait_for(kWaiterReturnsWithin), std::future_status::ready);
    EXPECT_TRUE(waiter.get());

    hold = std::make_unique<canvas_idle::Hold>();
    auto stopped = std::async(std::launch::async, [&] { canvas_idle::waitUntilIdle([&] { return stop.load(); }); });
    EXPECT_EQ(stopped.wait_for(kPastQuiet), std::future_status::timeout);
    stop = true;
    canvas_idle::wakeWaiting();
    EXPECT_EQ(stopped.wait_for(kWaiterReturnsWithin), std::future_status::ready);
    EXPECT_FALSE(canvas_idle::idle());
}

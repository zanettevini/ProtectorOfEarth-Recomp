// How much of the GPU the pictures between frames may take (src/gs/native/gpu_share.h, findings/83).
#include "../../src/gs/native/gpu_share.h"

#include <gtest/gtest.h>

using ben10::native::GpuShare;

namespace
{
    constexpr double kVBlank = 1.0 / 60.0;

    // `seconds` of VBlanks at `ms` of the GPU each; how many had no pictures between frames.
    int run(GpuShare &share, double &now, double seconds, double ms)
    {
        int held = 0;
        for (const double end = now + seconds; now < end; now += kVBlank)
            held += share.update(ms, now) ? 1 : 0;
        return held;
    }
}

TEST(GpuShare, OneLongPictureOrTwoShortOnesWait)
{
    EXPECT_TRUE(GpuShare::mayQueue(0u, 9.0));
    EXPECT_FALSE(GpuShare::mayQueue(1u, 9.0));
    EXPECT_TRUE(GpuShare::mayQueue(1u, 1.0));
    EXPECT_FALSE(GpuShare::mayQueue(2u, 1.0));
    // Not measured yet: as if it were long.
    EXPECT_TRUE(GpuShare::mayQueue(0u, 0.0));
    EXPECT_FALSE(GpuShare::mayQueue(1u, 0.0));
}

TEST(GpuShare, AGameThatLeavesTimeIsNeverHeld)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    EXPECT_EQ(run(share, now, 60.0, 0.0), 0); // not known
    EXPECT_EQ(run(share, now, 60.0, 1.5), 0);
    EXPECT_EQ(run(share, now, 60.0, GpuShare::kHoldAbove), 0);
}

TEST(GpuShare, AGameThatTakesTheGpuIsHeldLongerEachTime)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    // The time between two tries doubles, up to the longest.
    double expected = GpuShare::kFirstHold;
    for (int i = 0; i < 7; ++i)
    {
        while (!share.update(12.0, now))
            now += kVBlank;
        const double from = now;
        while (share.update(12.0, now))
            now += kVBlank;
        EXPECT_NEAR(now - from, expected, 2.0 * kVBlank) << "hold " << i;
        expected = std::min(GpuShare::kLongestHold, expected * 2.0);
    }
}

TEST(GpuShare, ALittleLessIsNotEnoughToGoOnButALightSceneIs)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    // Held a few times already: this hold is a long one.
    run(share, now, 40.0, 12.0);
    while (share.held())
        share.update(12.0, now += kVBlank);
    while (!share.held())
        share.update(12.0, now += kVBlank);
    // Without the pictures the measure falls a little; one short dip is not a light scene.
    const double from = now;
    run(share, now, 2.0, GpuShare::kHoldAbove - 1.0);
    run(share, now, 1.0, 1.0);
    run(share, now, 2.0, GpuShare::kHoldAbove - 1.0);
    EXPECT_TRUE(share.held());
    // A light scene: after some seconds, long before the hold's end.
    while (share.update(5.0, now))
        now += kVBlank;
    EXPECT_NEAR(now - from, 5.0 + GpuShare::kGoAfter, 0.1);
}

TEST(GpuShare, AfterALongTimeWithoutAHoldTheNextIsShort)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    run(share, now, 120.0, 12.0);
    while (share.update(1.0, now))
        now += kVBlank;
    run(share, now, GpuShare::kWentWell + 1.0, 1.0);
    ASSERT_TRUE(share.update(12.0, now));
    const double from = now;
    while (share.update(12.0, now))
        now += kVBlank;
    EXPECT_NEAR(now - from, GpuShare::kFirstHold, 2.0 * kVBlank);
}

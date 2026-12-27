// How much of the GPU the pictures between frames may take (src/gs/native/gpu_share.h, findings/83).
#include "../../src/gs/native/gpu_share.h"

#include <gtest/gtest.h>

using ben10::native::GpuShare;

namespace
{
    constexpr double kVBlank = 1.0 / 60.0;

    // `seconds` of VBlanks, one of every `period` late (0: none); how many had no pictures between frames.
    int run(GpuShare &share, double &now, double seconds, int period)
    {
        int held = 0, n = 0;
        for (const double end = now + seconds; now < end; now += kVBlank, ++n)
            held += share.update(period != 0 && n % period == 0, now) ? 1 : 0;
        return held;
    }

    // Every VBlank late while pictures are drawn: how long the next hold is.
    double nextHold(GpuShare &share, double &now)
    {
        while (!share.update(true, now))
            now += kVBlank;
        const double from = now;
        while (share.update(true, now))
            now += kVBlank;
        return now - from;
    }
}

TEST(GpuShare, TwoPicturesMayWait)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    EXPECT_TRUE(share.mayQueue(0u));
    EXPECT_TRUE(share.mayQueue(1u));
    EXPECT_FALSE(share.mayQueue(2u));
}

TEST(GpuShare, AFewLateVBlanksChangeNothing)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    EXPECT_EQ(run(share, now, 60.0, 0), 0);
    EXPECT_EQ(run(share, now, 60.0, 10), 0);
    EXPECT_TRUE(share.mayQueue(1u));
}

TEST(GpuShare, FirstOnePictureLessThenNone)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    for (uint32_t i = 0; i < GpuShare::kOften; ++i)
        EXPECT_FALSE(share.update(true, now += kVBlank));
    EXPECT_TRUE(share.mayQueue(0u));
    EXPECT_FALSE(share.mayQueue(1u));
    for (uint32_t i = 1; i < GpuShare::kOften; ++i)
        EXPECT_FALSE(share.update(true, now += kVBlank));
    EXPECT_TRUE(share.update(true, now += kVBlank));
}

TEST(GpuShare, OnePictureIsEnoughThenTwoAgainAfterACalmTime)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    run(share, now, 0.12, 1);
    ASSERT_FALSE(share.mayQueue(1u));
    EXPECT_EQ(run(share, now, GpuShare::kCalm - 1.0, 0), 0);
    EXPECT_FALSE(share.mayQueue(1u));
    EXPECT_EQ(run(share, now, 2.0, 0), 0);
    EXPECT_TRUE(share.mayQueue(1u));
}

TEST(GpuShare, AGpuThatNeverKeepsUpIsHeldLongerEachTime)
{
    GpuShare share;
    double now = 100.0;
    share.reset(now);
    double expected = GpuShare::kFirstHold;
    for (int i = 0; i < 6; ++i)
    {
        EXPECT_NEAR(nextHold(share, now), expected, 2.0 * kVBlank) << "hold " << i;
        expected = std::min(GpuShare::kLongestHold, expected * 2.0);
    }
    // It kept up for a long time: the next one is short again.
    run(share, now, GpuShare::kWentWell + 1.0, 0);
    EXPECT_NEAR(nextHold(share, now), GpuShare::kFirstHold, 2.0 * kVBlank);
}

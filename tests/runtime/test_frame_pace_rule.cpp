// test_frame_pace_rule.cpp: when the 60 fps option falls back to 30 fps and
// when it tries 60 again (src/overrides/frame_pace_rule.h, findings/61, 64,
// 73).
//
// Where the expected values come from: the rule's own description in
// frame_pace_rule.h (3 slow windows of the last 4 fall back; a hold ends
// early after 2 s of at most 42% busy, not before 2 s at 30 fps; otherwise
// after 4 s, doubled each fallback up to 30 s, back to 4 s after 30 s good;
// a try at 60 that fell back within 10 s lowers the 42% to the busy share it
// was tried from x the VBlanks/s it reached (the slow windows' average) / 60,
// until 30 s good).
// Windows here are 0.25 s long, as 15 VBlanks are at full speed.

#include "../../src/overrides/frame_pace_rule.h"

#include <gtest/gtest.h>

namespace
{
    using ben10::frame_rate_60::PaceRule;
    using Action = PaceRule::Action;

    constexpr double kWindow = 0.25;

    // Feeds windows of `rate` VBlanks/s and `busy` share from `t` for
    // `seconds`; returns the first action other than None (t moves on).
    Action feed(PaceRule &rule, double &t, double seconds, double rate, double busy)
    {
        const double end = t + seconds;
        while (t + kWindow <= end + 1e-9)
        {
            t += kWindow;
            const Action action = rule.onWindow(t, kWindow, rate, busy);
            if (action != Action::None)
                return action;
        }
        return Action::None;
    }

    TEST(FramePaceRule, OneSlowWindowDoesNotFallBack)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        EXPECT_EQ(feed(rule, t, 2.0, 60.0, 0.5), Action::None);
        EXPECT_EQ(feed(rule, t, kWindow, 30.0, 1.0), Action::None); // a hitch
        EXPECT_EQ(feed(rule, t, 2.0, 60.0, 0.5), Action::None);
        EXPECT_FALSE(rule.holding(t));
    }

    TEST(FramePaceRule, ThreeSlowWindowsFallBack)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        EXPECT_EQ(feed(rule, t, 1.0, 60.0, 0.5), Action::None);
        EXPECT_EQ(feed(rule, t, kWindow, 45.0, 1.0), Action::None);
        EXPECT_EQ(feed(rule, t, kWindow, 45.0, 1.0), Action::None);
        EXPECT_EQ(feed(rule, t, kWindow, 45.0, 1.0), Action::FallBack);
        EXPECT_TRUE(rule.holding(t));
        EXPECT_DOUBLE_EQ(rule.holdSeconds(), 4.0);
    }

    TEST(FramePaceRule, RoomAtThirtyResumesAfterTwoSeconds)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        const double fell = t;
        // 35% busy at 30 fps: 60 fits. Not before 2 s at 30, then 2 s of room.
        EXPECT_EQ(feed(rule, t, 10.0, 60.0, 0.35), Action::Resume);
        EXPECT_NEAR(t - fell, 2.0, 1e-9);
        EXPECT_FALSE(rule.holding(t));
    }

    TEST(FramePaceRule, NoRoomWaitsForTheWholeHold)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        const double fell = t;
        // 70% busy at 30 fps: 60 would not fit, the hold runs its 4 s.
        EXPECT_EQ(feed(rule, t, 3.75, 60.0, 0.70), Action::None);
        EXPECT_TRUE(rule.holding(t));
        t += kWindow;
        EXPECT_FALSE(rule.holding(t));
        EXPECT_NEAR(t - fell, 4.0, 1e-9);
    }

    TEST(FramePaceRule, BusyWindowRestartsTheRoomyRun)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        const double fell = t;
        EXPECT_EQ(feed(rule, t, 3.0, 60.0, 0.30), Action::Resume); // at 2 s
        EXPECT_NEAR(t - fell, 2.0, 1e-9);
        // Falls again, more than 10 s after the resume (a fallback sooner
        // would mark the early resume as failed, findings/64): the next hold
        // is 8 s; a busy window in the middle of the room restarts the 2 s.
        EXPECT_EQ(feed(rule, t, 11.0, 60.0, 0.5), Action::None);
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        EXPECT_DOUBLE_EQ(rule.holdSeconds(), 8.0);
        const double fell2 = t;
        EXPECT_EQ(feed(rule, t, 3.0, 60.0, 0.30), Action::Resume);
        EXPECT_NEAR(t - fell2, 2.0, 1e-9);
        EXPECT_EQ(feed(rule, t, 11.0, 60.0, 0.5), Action::None);
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        const double fell3 = t;
        EXPECT_EQ(feed(rule, t, 1.5, 60.0, 0.30), Action::None);
        EXPECT_EQ(feed(rule, t, kWindow, 60.0, 0.60), Action::None);
        EXPECT_EQ(feed(rule, t, 5.0, 60.0, 0.30), Action::Resume);
        EXPECT_NEAR(t - fell3, 1.75 + 2.0, 1e-9);
    }

    TEST(FramePaceRule, UnknownBusyShareUsesTheHoldLength)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, -1.0), Action::FallBack);
        EXPECT_EQ(feed(rule, t, 3.75, 60.0, -1.0), Action::None);
        t += kWindow;
        EXPECT_FALSE(rule.holding(t));
    }

    TEST(FramePaceRule, HoldDoublesUpToThirtyAndResetsAfterGoodTime)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        const double expected[] = {4.0, 8.0, 16.0, 30.0, 30.0};
        for (double hold : expected)
        {
            ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
            EXPECT_DOUBLE_EQ(rule.holdSeconds(), hold);
            t += hold; // the hold runs out (no windows fed)
        }
        // 30 s at 60 fps after the hold: the next hold is 4 s again.
        EXPECT_EQ(feed(rule, t, 30.0, 60.0, 0.5), Action::None);
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        EXPECT_DOUBLE_EQ(rule.holdSeconds(), 4.0);
    }

    // findings/64: room at 30 fps (33% busy) but 60 fps still slow. After
    // the first early resume fails, the same load waits for the hold's time.
    TEST(FramePaceRule, FailedEarlyResumeWaitsForTheHold)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        EXPECT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack); // hold 4 s
        EXPECT_EQ(feed(rule, t, 3.0, 30.0, 0.33), Action::Resume);  // early, after 2 s
        EXPECT_FALSE(rule.earlyResumeFailed());
        EXPECT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack); // failed: hold 8 s
        EXPECT_TRUE(rule.earlyResumeFailed());
        EXPECT_DOUBLE_EQ(rule.holdSeconds(), 8.0);
        const double holdStart = t;
        EXPECT_EQ(feed(rule, t, 7.5, 30.0, 0.33), Action::None);   // roomy, but no early end
        EXPECT_TRUE(rule.holding(t));
        t = holdStart + 8.0;
        EXPECT_FALSE(rule.holding(t));
        // 30 s at 60 fps clear it.
        EXPECT_EQ(feed(rule, t, 31.0, 60.0, 0.6), Action::None);
        EXPECT_FALSE(rule.earlyResumeFailed());
    }

    // findings/73: the failed try says how much lighter the scene must get
    // for an early end: 40% busy that reached 45 VBlanks/s needs 30%.
    TEST(FramePaceRule, LighterSceneEndsTheHoldAfterAFailedTry)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        EXPECT_LT(rule.triedFromBusy(), 0.0); // no hold before it
        EXPECT_DOUBLE_EQ(rule.retryBusyShare(), 0.42);
        ASSERT_EQ(feed(rule, t, 3.0, 60.0, 0.40), Action::Resume);
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        EXPECT_NEAR(rule.triedFromBusy(), 0.40, 1e-9);
        EXPECT_NEAR(rule.retryBusyShare(), 0.30, 1e-9);
        const double fell = t;
        // A little lighter is not enough; 29% busy is, after 2 s of it.
        EXPECT_EQ(feed(rule, t, 3.0, 60.0, 0.32), Action::None);
        EXPECT_EQ(feed(rule, t, 4.0, 60.0, 0.29), Action::Resume);
        EXPECT_NEAR(t - fell, 5.0, 1e-9);
    }

    // A hold that ended on time teaches the same as one that ended early.
    TEST(FramePaceRule, FailedTryOnTimeAlsoLowersTheShare)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        ASSERT_EQ(feed(rule, t, 4.0, 60.0, 0.50), Action::None); // no room: 4 s
        ASSERT_FALSE(rule.holding(t));
        ASSERT_EQ(feed(rule, t, 1.0, 36.0, 1.0), Action::FallBack);
        EXPECT_NEAR(rule.retryBusyShare(), 0.30, 1e-9); // 50% x 36 / 60
        // A try that ran more than 10 s did not fail: the load changed.
        ASSERT_EQ(feed(rule, t, 3.0, 60.0, 0.25), Action::Resume);
        ASSERT_EQ(feed(rule, t, 11.0, 60.0, 0.5), Action::None);
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        EXPECT_NEAR(rule.retryBusyShare(), 0.30, 1e-9);
    }

    struct Counts
    {
        uint32_t resumes = 0;
        uint32_t fallbacks = 0;
    };

    // 3 minutes of a load that never fits: `busy` at 30 fps, `rate` VBlanks/s
    // at 60. The first window of every hold still has 60 fps work in it and
    // is `firstBusy` busy.
    Counts constantLoad(double busy, double rate, double firstBusy)
    {
        PaceRule rule;
        rule.start(0.0);
        Counts counts;
        bool firstOfHold = false;
        double share = rule.retryBusyShare();
        for (double t = kWindow; t < 180.0; t += kWindow)
        {
            const bool holding = rule.holding(t - kWindow);
            const Action action = holding ? rule.onWindow(t, kWindow, 60.0, firstOfHold ? firstBusy : busy)
                                          : rule.onWindow(t, kWindow, rate, 1.0);
            firstOfHold = action == Action::FallBack;
            counts.resumes += action == Action::Resume ? 1u : 0u;
            counts.fallbacks += action == Action::FallBack ? 1u : 0u;
            EXPECT_LE(rule.retryBusyShare(), share); // a failure only lowers it
            share = rule.retryBusyShare();
        }
        return counts;
    }

    // The same load must not end a second hold early, whatever the hold began
    // with (a review found 2 early ends at 33% and 4 at 25%, when the busy
    // first window stayed in the average).
    TEST(FramePaceRule, SameLoadEndsOnlyOneHoldEarly)
    {
        EXPECT_EQ(constantLoad(0.33, 53.0, 1.0).resumes, 1u);
        EXPECT_EQ(constantLoad(0.25, 53.0, 1.0).resumes, 1u);
        for (int busy = 10; busy <= 40; ++busy)
            for (int rate = 40; rate <= 53; ++rate)
                for (double first : {1.0, 0.7, 0.42, 0.41})
                {
                    const Counts counts = constantLoad(busy / 100.0, rate, first);
                    EXPECT_EQ(counts.resumes, 1u) << busy << "% busy, " << rate << " VBlanks/s, first window " << first;
                    // 4 s (ended early), then 8, 16, 30, 30, 30, 30 s on time.
                    EXPECT_LE(counts.fallbacks, 8u) << busy << "% busy, " << rate << " VBlanks/s, first window " << first;
                }
    }

    // The speed a try reached is the slow windows' average: a hitch in one of
    // them (15 VBlanks/s) does not stand for the whole try.
    TEST(FramePaceRule, HitchInAFailedTryIsAveraged)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        ASSERT_EQ(feed(rule, t, 3.0, 60.0, 0.40), Action::Resume);
        EXPECT_EQ(feed(rule, t, kWindow, 60.0, 1.0), Action::None); // not slow: not counted
        EXPECT_EQ(feed(rule, t, kWindow, 52.0, 1.0), Action::None);
        EXPECT_EQ(feed(rule, t, kWindow, 52.0, 1.0), Action::None);
        EXPECT_EQ(feed(rule, t, kWindow, 15.0, 1.0), Action::FallBack);
        EXPECT_NEAR(rule.retryBusyShare(), 0.40 * (52.0 + 52.0 + 15.0) / 3.0 / 60.0, 1e-9);
    }

    TEST(FramePaceRule, GoodTimeAtSixtyPutsTheShareBack)
    {
        PaceRule rule;
        rule.start(0.0);
        double t = 0.0;
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        ASSERT_EQ(feed(rule, t, 3.0, 60.0, 0.40), Action::Resume);
        ASSERT_EQ(feed(rule, t, 1.0, 45.0, 1.0), Action::FallBack);
        ASSERT_EQ(feed(rule, t, 3.0, 60.0, 0.25), Action::Resume);
        EXPECT_EQ(feed(rule, t, 29.0, 60.0, 0.5), Action::None);
        EXPECT_LT(rule.retryBusyShare(), 0.42);
        EXPECT_EQ(feed(rule, t, 1.5, 60.0, 0.5), Action::None);
        EXPECT_DOUBLE_EQ(rule.retryBusyShare(), 0.42);
    }
}

// test_frame_pace_rule.cpp: when the 60 fps option falls back to 30 fps and
// when it tries 60 again (src/overrides/frame_pace_rule.h, findings/61).
//
// Where the expected values come from: the rule's own description in
// frame_pace_rule.h (3 slow windows of the last 4 fall back; a hold ends
// early after 2 s of at most 42% busy, not before 2 s at 30 fps; otherwise
// after 4 s, doubled each fallback up to 30 s, back to 4 s after 30 s good;
// no early end after an early resume that fell back within 10 s, until 30 s
// good).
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
    // the first early resume fails, the holds end only on time.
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
}

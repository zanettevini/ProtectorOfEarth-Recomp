// test_hitch_rule.cpp: which frames get a [hitch] line in the log and what
// the line says (src/diagnostics/hitch_rule.h, findings/77), and the timers
// that feed it (hitch_log.h).
//
// Where the expected values come from: the rule's own description in
// hitch_rule.h (longer than 45 ms, than 1.75 times the aimed-at frame time
// and than 1.75 times the recent frames; parts in a fixed order, each at most
// what is left of the frame; whole milliseconds that add up).

#include "../../src/diagnostics/hitch_log.h"

#include <gtest/gtest.h>

#include <chrono>
#include <numeric>
#include <random>
#include <string>
#include <thread>

namespace
{
    using namespace ben10::hitch_rule;
    namespace hitch_log = ben10::hitch_log;

    constexpr double kSixty = kVBlankMs;
    constexpr double kThirty = 2.0 * kVBlankMs;

    double &of(std::array<double, kCauseCount> &times, Cause cause) { return times[static_cast<size_t>(cause)]; }

    std::string text(const Frame &frame)
    {
        char out[400];
        describe(frame, out, sizeof(out));
        return out;
    }

    int sum(const Parts &p) { return p.idle + p.work + p.blocked + std::accumulate(p.causes.begin(), p.causes.end(), 0); }

    // ---- which frames ----

    TEST(HitchRule, FramesOnTimeAreNotHitches)
    {
        Rule sixty, thirty;
        for (int i = 0; i < 600; ++i)
        {
            EXPECT_FALSE(sixty.isHitch(kSixty, kSixty));
            EXPECT_FALSE(thirty.isHitch(kThirty, kThirty));
        }
    }

    TEST(HitchRule, AtSixtyThreeVBlanksAreAHitchAndTwoAreNot)
    {
        Rule rule;
        EXPECT_FALSE(rule.isHitch(2.0 * kVBlankMs, kSixty));
        EXPECT_TRUE(rule.isHitch(3.0 * kVBlankMs - 1.0, kSixty)); // the edges of three VBlanks move a little
        EXPECT_TRUE(rule.isHitch(3.0 * kVBlankMs + 1.0, kSixty));
    }

    TEST(HitchRule, AtThirtyFourVBlanksAreAHitchAndThreeAreNot)
    {
        Rule rule;
        EXPECT_FALSE(rule.isHitch(3.0 * kVBlankMs + 1.0, kThirty));
        EXPECT_TRUE(rule.isHitch(4.0 * kVBlankMs - 1.0, kThirty));
    }

    TEST(HitchRule, OneHitchDoesNotHideTheNext)
    {
        Rule rule;
        for (int i = 0; i < 10; ++i)
            rule.isHitch(kSixty, kSixty);
        EXPECT_TRUE(rule.isHitch(500.0, kSixty));
        EXPECT_TRUE(rule.isHitch(60.0, kSixty));
        EXPECT_TRUE(rule.isHitch(120.0, kSixty));
    }

    TEST(HitchRule, ASceneThatStaysSlowIsNotAHitchForEveryFrame)
    {
        Rule rule;
        int hitches = 0;
        for (int i = 0; i < 300; ++i)
            hitches += rule.isHitch(100.0, kThirty) ? 1 : 0;
        EXPECT_GT(hitches, 0); // when it starts
        EXPECT_LE(hitches, 12);
        EXPECT_TRUE(rule.isHitch(200.0, kThirty)); // still seen on top of the slow frames
        // Back at full speed, the bar comes down again.
        for (int i = 0; i < 60; ++i)
            rule.isHitch(kThirty, kThirty);
        EXPECT_TRUE(rule.isHitch(70.0, kThirty));
    }

    TEST(HitchRule, APcThatSleptIsNotAHitch)
    {
        Rule rule;
        EXPECT_TRUE(rule.isHitch(5000.0, kSixty));
        EXPECT_FALSE(rule.isHitch(3600000.0, kSixty));
    }

    TEST(HitchRule, TwentyLinesALevelThenOnlyACount)
    {
        Tally tally;
        int lines = 0, last = 0;
        for (int i = 1; i <= 50; ++i)
        {
            const Tally::Log log = tally.add(i == 7 ? 300.0 : 60.0);
            lines += log != Tally::Log::Nothing ? 1 : 0;
            if (log == Tally::Log::LastLine)
                last = i;
        }
        EXPECT_EQ(lines, 20);
        EXPECT_EQ(last, 20);
        EXPECT_EQ(tally.count, 50u);
        EXPECT_DOUBLE_EQ(tally.longestMs, 300.0);
    }

    // ---- what the line says ----

    TEST(HitchText, TheRenderersWorkIsInsideTheWaitForIt)
    {
        Frame f;
        f.ms = 123.2;
        f.cpuMs = 13.0;
        of(f.gameThread, Cause::Renderer) = 98.4;
        of(f.gameThread, Cause::DiscRead) = 12.3;
        of(f.otherThreads, Cause::ShaderCompile) = 88.1;
        EXPECT_EQ(text(f), "a frame took 123 ms: 98 ms waiting for the renderer (shader compile 88 ms), 12 ms disc read, "
                           "13 ms other work");
    }

    TEST(HitchText, TheRenderersWorkIsNeverLongerThanTheWait)
    {
        Frame f;
        f.ms = 60.0;
        f.cpuMs = 20.0;
        of(f.gameThread, Cause::Renderer) = 40.0;
        of(f.otherThreads, Cause::ShaderCompile) = 30.0;
        of(f.otherThreads, Cause::GpuWait) = 50.0;
        EXPECT_EQ(text(f), "a frame took 60 ms: 40 ms waiting for the renderer (shader compile 30 ms, waiting for the GPU 10 ms), "
                           "20 ms other work");
    }

    TEST(HitchText, WorkOfOtherThreadsStandsBesideTheFrame)
    {
        Frame f;
        f.ms = 80.0;
        f.cpuMs = 10.0;
        f.idleMs = 70.0;
        of(f.otherThreads, Cause::DiscRead) = 200.0;    // began before the frame
        of(f.otherThreads, Cause::ShaderCompile) = 4.9; // too short to mention
        of(f.otherThreads, Cause::GsFrontEnd) = 60.0;   // another thread's wait says nothing about the game's
        EXPECT_EQ(text(f), "a frame took 80 ms: 10 ms other work, 70 ms waiting for the next VBlank; "
                           "meanwhile on other threads: disc read 80 ms");
    }

    TEST(HitchText, TheRestIsWorkUpToTheCpuTimeThenBlocked)
    {
        Frame f;
        f.ms = 100.0;
        f.cpuMs = 20.0;
        EXPECT_EQ(text(f), "a frame took 100 ms: 80 ms blocked in the system, 20 ms other work");
        f.cpuMs = 70.0;
        EXPECT_EQ(text(f), "a frame took 100 ms: 70 ms other work, 30 ms blocked in the system");
        f.cpuMs = 100.0;
        EXPECT_EQ(text(f), "a frame took 100 ms: 100 ms other work");
        f.cpuMs = -1.0; // not known
        EXPECT_EQ(text(f), "a frame took 100 ms: 100 ms other");
    }

    TEST(HitchText, CausesTheLongestFirst)
    {
        Frame f;
        f.ms = 100.0;
        of(f.gameThread, Cause::Vif1Worker) = 10.0;
        of(f.gameThread, Cause::GsFrontEnd) = 20.0;
        of(f.gameThread, Cause::MemoryCard) = 70.0;
        EXPECT_EQ(text(f), "a frame took 100 ms: 70 ms memory card file, 20 ms waiting for the GS front end, "
                           "10 ms waiting for the VIF1 worker");
    }

    TEST(HitchText, ASmallBufferIsCutNotOverrun)
    {
        Frame f;
        f.ms = 123.0;
        of(f.gameThread, Cause::Renderer) = 98.0;
        char out[24];
        std::fill(std::begin(out), std::end(out), 'x');
        describe(f, out, 16);
        EXPECT_EQ(std::string(out), "a frame took 12");
        EXPECT_EQ(out[16], 'x');
        describe(f, out, 0);
    }

    TEST(HitchParts, OverlappingTimesNeverAddUpToMoreThanTheFrame)
    {
        Frame f;
        f.ms = 50.0;
        f.idleMs = 20.0;
        f.cpuMs = 50.0;
        f.gameThread.fill(45.0);
        const Parts p = divide(f);
        EXPECT_EQ(p.idle, 20);
        EXPECT_EQ(p.causes[static_cast<size_t>(Cause::Vif1Worker)], 30);
        EXPECT_EQ(p.work, 0);
        EXPECT_EQ(sum(p), 50);
    }

    TEST(HitchParts, AlwaysAddUpToTheFrame)
    {
        std::mt19937 random(77);
        std::uniform_real_distribution<double> part(-5.0, 80.0);
        for (int i = 0; i < 20000; ++i)
        {
            Frame f;
            f.ms = std::abs(part(random)) * 3.0;
            f.idleMs = part(random);
            f.cpuMs = part(random);
            for (size_t k = 0; k < kCauseCount; ++k)
            {
                f.gameThread[k] = part(random) * 0.3;
                f.otherThreads[k] = part(random);
            }
            const Parts p = divide(f);
            ASSERT_EQ(sum(p), p.total);
            ASSERT_GE(p.idle, 0);
            ASSERT_GE(p.work, 0);
            ASSERT_GE(p.blocked, 0);
            int behind = 0;
            for (size_t k = 0; k < kCauseCount; ++k)
            {
                ASSERT_GE(p.causes[k], 0);
                ASSERT_LE(p.elsewhere[k], p.total);
                behind += p.behindRenderer[k];
            }
            ASSERT_LE(behind, p.causes[static_cast<size_t>(Cause::Renderer)]);
        }
    }

    // ---- the timers ----

    double counted(const std::atomic<uint64_t> (&counters)[kCauseCount], Cause cause)
    {
        return static_cast<double>(counters[static_cast<size_t>(cause)].load()) * 1.0e-6;
    }

    void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

    TEST(HitchTimers, NestedScopesCountNoTimeTwice)
    {
        // A thread of its own that plays the game thread: the counters are
        // the process's, so differences are compared.
        std::thread([] {
            hitch_log::detail::t_isGameThread = true;
            const auto &counters = hitch_log::detail::g_gameThreadNs;
            const double discBefore = counted(counters, Cause::DiscRead);
            const double gsBefore = counted(counters, Cause::GsFrontEnd);
            const double vif1Before = counted(counters, Cause::Vif1Worker);
            const auto start = std::chrono::steady_clock::now();
            {
                hitch_log::Scope outer(Cause::DiscRead);
                sleepMs(10);
                {
                    hitch_log::Scope inner(Cause::GsFrontEnd);
                    sleepMs(20);
                }
                const auto waited = std::chrono::steady_clock::now();
                sleepMs(5);
                hitch_log::add(Cause::Vif1Worker, static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                      std::chrono::steady_clock::now() - waited)
                                                                            .count()));
            }
            const double all = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            const double disc = counted(counters, Cause::DiscRead) - discBefore;
            const double gs = counted(counters, Cause::GsFrontEnd) - gsBefore;
            const double vif1 = counted(counters, Cause::Vif1Worker) - vif1Before;
            EXPECT_GE(disc, 9.9);
            EXPECT_GE(gs, 19.9);
            EXPECT_GE(vif1, 4.9);
            EXPECT_LE(disc + gs + vif1, all + 0.01);
            EXPECT_EQ(hitch_log::detail::t_innerNs, nullptr);
        }).join();
    }

    TEST(HitchTimers, AnotherThreadsTimeIsKeptApart)
    {
        std::thread([] {
            const double before = counted(hitch_log::detail::g_gameThreadNs, Cause::ShaderCompile);
            const double beside = counted(hitch_log::detail::g_otherThreadsNs, Cause::ShaderCompile);
            {
                hitch_log::Scope timed(Cause::ShaderCompile);
                sleepMs(3);
            }
            EXPECT_EQ(counted(hitch_log::detail::g_gameThreadNs, Cause::ShaderCompile), before);
            EXPECT_GE(counted(hitch_log::detail::g_otherThreadsNs, Cause::ShaderCompile) - beside, 2.9);
        }).join();
    }

    TEST(HitchTimers, AnExcuseIsNeverShortened)
    {
        hitch_log::excuse(5.0);
        const int64_t until = hitch_log::detail::g_excusedUntilNs.load();
        hitch_log::excuse();
        EXPECT_EQ(hitch_log::detail::g_excusedUntilNs.load(), until);
    }
}

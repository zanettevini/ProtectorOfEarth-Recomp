// frame_pace_rule.h: when the 60 fps option falls back to 30 fps and when it
// tries 60 again (frame_rate_60.cpp, findings/35 s.7, s.16, findings/61, 64,
// 73).
//
// Kept apart from the game hooks, with times in seconds, so the decision can
// be unit-tested (tests/runtime/test_frame_pace_rule.cpp).
//
// Input: one call per measuring window (15 VBlanks, about a quarter of a
// second at full speed) with
//   now      host seconds at the window's end,
//   rate     VBlanks per second in the window (the game's speed: 60 when the
//            port keeps up, fewer in slow motion),
//   busy     share of the window the EE thread was working, 0 to 1: one
//            minus the time it waited in the scheduler for the next VBlank
//            (patch 0116); below 0 when not known.
//
// Falling back: when 3 of the last 4 windows were slow (under 54 VBlanks a
// second), about 0.75 s of slow motion. One slow window (a hitch while a
// level streams) is not enough; one window of 20 VBlanks was (s.16), and
// 3 of 4 windows of 30 VBlanks took 2 s (findings/61).
//
// Trying 60 again on time: a hold ends after its length, 4 s, doubled after
// each fallback up to 30 s, back to 4 s after 30 s at 60 fps. This bounds the
// tries (each failed one is about a second of slow motion and a break in the
// sound): about two a minute when 60 never fits.
//
// Trying 60 again early: at 30 fps the game does the same logic work (two
// 1/60 s ticks a frame) and draws half the frames, so its work at 60 is at
// most twice its work at 30. After at least 2 s at 30, when the EE thread has
// been busy at most 42% of the time for 2 s in a row, 60 fps would fit (at
// most 84%) and the hold ends.
//
// After a failed try: the busy share is not the whole story (the Oil Derrick
// boss, findings/64: the EE thread was 33% busy at 30 fps, yet 60 fps ran at
// 40-53 VBlanks a second, the EE waiting on the VIF1 worker). A try, early or
// on time, that falls back within 10 s shows by how much 60 missed: at B
// busy at the end of the hold before it, 60 reached R VBlanks a second (the
// average of the slow windows), so the load was 60 / R times too heavy. From then on an early end needs the busy share at
// or under B x R / 60 (40% and 46.5 give 31%): the scene has become lighter
// by at least what was missing. A further failure can only lower that share;
// 30 s at 60 fps put it back to 42%. R is always under 54, so the share is at
// least 10% under B: the same scene still waits for the hold's time, and a
// lighter one does not (findings/73). Before
// findings/64 the fight switched 14 times in 2 min 42 s; between 64 and 73 a
// failed early try turned early ends off until 60 had run 30 s, whatever the
// load became.
//
// frame_rate_60.cpp starts a new rule when the game sets up a level: a hold
// earned in one level says nothing about the next.

#pragma once

#include <algorithm>
#include <cstdint>

namespace ben10::frame_rate_60
{
    class PaceRule
    {
    public:
        static constexpr double kSlowRate = 54.0;          // VBlanks per second under which a window is slow
        static constexpr double kFullRate = 60.0;
        static constexpr uint32_t kWindowsKept = 4u;
        static constexpr uint32_t kSlowWindowsToFall = 3u;
        static constexpr double kFirstHoldSeconds = 4.0;
        static constexpr double kLongestHoldSeconds = 30.0;
        static constexpr double kGoodSecondsToReset = 30.0;
        static constexpr double kShortestHoldSeconds = 2.0;
        static constexpr double kRetryBusyShare = 0.42;    // busy at 30 fps under which 60 fits
        static constexpr double kRoomySeconds = 2.0;       // ... for this long
        static constexpr double kFailedResumeSeconds = 10.0; // a fallback this soon after 60 was tried: the try failed
        static constexpr double kHoldBusyWeight = 0.5;     // a new window's weight in the hold's busy share

        enum class Action
        {
            None,
            FallBack, // hold 30 fps from now (holdSeconds() long at most)
            Resume,   // the hold ended early: there is room for 60 again
        };

        void start(double now)
        {
            m_goodSince = now;
            m_started = true;
        }

        bool started() const { return m_started; }

        bool holding(double now) const { return now < m_holdUntil; }

        // The length of the hold the last FallBack started.
        double holdSeconds() const { return m_lastHold; }

        Action onWindow(double now, double windowSeconds, double rate, double busy)
        {
            if (holding(now))
            {
                m_recent = 0;
                if (busy < 0.0)
                    return Action::None;
                // The load the hold ends with: an average that forgets, mostly
                // the last three windows (kHoldBusyWeight a window). It starts
                // again with each run of roomy windows: a hold's first window
                // still has 60 fps work in it (busy near 100%), and an early
                // end must be judged by the load it saw, or the same load
                // would pass again after the try failed.
                const bool roomyRunStarts = m_roomySince < 0.0 && busy <= m_retryBusyShare;
                m_holdBusy = m_holdBusy < 0.0 || roomyRunStarts ? busy : m_holdBusy + (busy - m_holdBusy) * kHoldBusyWeight;
                if (busy > m_retryBusyShare)
                {
                    m_roomySince = -1.0;
                    return Action::None;
                }
                // The run of roomy windows may start with the hold; the hold
                // lasts at least kShortestHoldSeconds either way.
                if (m_roomySince < 0.0)
                    m_roomySince = std::max(m_holdStart, now - windowSeconds);
                if (now - m_holdStart < kShortestHoldSeconds || now - m_roomySince < kRoomySeconds)
                    return Action::None;
                m_holdUntil = now;
                m_goodSince = now;
                m_roomySince = -1.0;
                return Action::Resume;
            }
            const bool slow = rate < kSlowRate;
            for (uint32_t i = kWindowsKept - 1u; i > 0u; --i)
                m_rates[i] = m_rates[i - 1u];
            m_rates[0] = rate;
            m_recent = ((m_recent << 1) | (slow ? 1u : 0u)) & ((1u << kWindowsKept) - 1u);
            uint32_t slowWindows = 0;
            double slowRates = 0.0;
            for (uint32_t i = 0; i < kWindowsKept; ++i)
            {
                if ((m_recent >> i & 1u) == 0u)
                    continue;
                ++slowWindows;
                slowRates += m_rates[i];
            }
            if (slowWindows >= kSlowWindowsToFall)
            {
                // m_goodSince is when 60 was tried (the hold's end). The busy
                // share is known only after a hold with one, so the first
                // fallback of a level teaches nothing. The speed reached is the
                // slow windows' average: one of them can be a hitch.
                m_triedFromBusy = m_holdBusy;
                if (m_holdBusy >= 0.0 && now - m_goodSince < kFailedResumeSeconds)
                    m_retryBusyShare = std::min(m_retryBusyShare, m_holdBusy * (slowRates / slowWindows) / kFullRate);
                m_holdBusy = -1.0;
                m_recent = 0;
                m_holdStart = now;
                m_lastHold = m_nextHold;
                m_holdUntil = now + m_nextHold;
                m_nextHold = std::min(m_nextHold * 2.0, kLongestHoldSeconds);
                m_goodSince = m_holdUntil;
                m_roomySince = -1.0;
                return Action::FallBack;
            }
            if (!slow && now - m_goodSince >= kGoodSecondsToReset)
            {
                m_nextHold = kFirstHoldSeconds;
                m_retryBusyShare = kRetryBusyShare;
            }
            return Action::None;
        }

        // The busy share at 30 fps at or under which a hold ends early now.
        double retryBusyShare() const { return m_retryBusyShare; }

        // The busy share at 30 fps in the hold before the last fallback, below
        // 0 when there was none or it is not known (for the log: with the
        // speed 60 reached, it shows how the two go together).
        double triedFromBusy() const { return m_triedFromBusy; }

        // A try at 60 fps failed since 60 last ran 30 s well: an early end
        // needs a lighter scene than the one that failed.
        bool earlyResumeFailed() const { return m_retryBusyShare < kRetryBusyShare; }

    private:
        bool m_started = false;
        uint32_t m_recent = 0;          // one bit per window, 1 = slow, newest in bit 0
        double m_rates[kWindowsKept] = {}; // VBlanks per second of the same windows, newest first
        double m_holdStart = 0.0;
        double m_holdUntil = -1.0;
        double m_goodSince = 0.0;       // when 60 fps started: the level's start or the hold's end
        double m_roomySince = -1.0;     // start of the run of roomy windows in a hold
        double m_nextHold = kFirstHoldSeconds;
        double m_lastHold = kFirstHoldSeconds;
        double m_retryBusyShare = kRetryBusyShare; // lowered by failed tries
        double m_holdBusy = -1.0;       // busy share the current (or last) hold ended with, -1: not known
        double m_triedFromBusy = -1.0;  // m_holdBusy at the last fallback
    };
}

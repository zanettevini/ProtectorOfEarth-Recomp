// frame_pace_rule.h: when the 60 fps option falls back to 30 fps and when it
// tries 60 again (frame_rate_60.cpp, findings/35 s.7, s.16, findings/61).
//
// Kept apart from the game hooks, with times in seconds, so the decision can
// be unit-tested (tests/runtime/frame_pace_rule_test.cpp).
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
// Trying 60 again: at 30 fps the game does the same logic work (two 1/60 s
// ticks a frame) and draws half the frames, so its work at 60 is at most
// twice its work at 30. After at least 2 s at 30, when the EE thread has
// been busy at most 42% of the time for 2 s in a row, 60 fps would fit
// (at most 84%) and the hold ends. Otherwise the hold ends after its length
// anyway: 4 s, doubled after each fallback up to 30 s, back to 4 s after
// 30 s at 60 fps (in case the busy share is not known, or is not the whole
// story).
//
// A failed early resume: when 60 fps falls back again within 10 s of an
// early resume, the busy share was not the whole story (the Oil Derrick boss,
// findings/64: the EE thread was 33% busy at 30 fps, yet 60 fps ran at
// 40-53 VBlanks a second, the EE waiting on the VIF1 worker). From then on
// the holds end only when their time is up (4, 8, 16, 30 s), until 60 fps
// has run 30 s without slowing down. Before this, that fight switched 14
// times in 2 min 42 s, each switch about a second of slow motion and a
// break in the sound.

#pragma once

#include <algorithm>
#include <cstdint>

namespace ben10::frame_rate_60
{
    class PaceRule
    {
    public:
        static constexpr double kSlowRate = 54.0;          // VBlanks per second under which a window is slow
        static constexpr uint32_t kWindowsKept = 4u;
        static constexpr uint32_t kSlowWindowsToFall = 3u;
        static constexpr double kFirstHoldSeconds = 4.0;
        static constexpr double kLongestHoldSeconds = 30.0;
        static constexpr double kGoodSecondsToReset = 30.0;
        static constexpr double kShortestHoldSeconds = 2.0;
        static constexpr double kRetryBusyShare = 0.42;    // busy at 30 fps under which 60 fits
        static constexpr double kRoomySeconds = 2.0;       // ... for this long
        static constexpr double kFailedResumeSeconds = 10.0; // a fallback this soon after an early resume: it failed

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
                if (busy < 0.0 || m_earlyResumeFailed)
                    return Action::None;
                if (busy > kRetryBusyShare)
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
                m_lastEarlyResume = now;
                return Action::Resume;
            }
            const bool slow = rate < kSlowRate;
            m_recent = ((m_recent << 1) | (slow ? 1u : 0u)) & ((1u << kWindowsKept) - 1u);
            uint32_t slowWindows = 0;
            for (uint32_t bits = m_recent; bits != 0u; bits &= bits - 1u)
                ++slowWindows;
            if (slowWindows >= kSlowWindowsToFall)
            {
                if (m_lastEarlyResume >= 0.0 && now - m_lastEarlyResume < kFailedResumeSeconds)
                    m_earlyResumeFailed = true;
                m_lastEarlyResume = -1.0;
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
                m_earlyResumeFailed = false;
            }
            return Action::None;
        }

        // An early resume failed since 60 fps last ran 30 s well: holds end
        // only on time.
        bool earlyResumeFailed() const { return m_earlyResumeFailed; }

    private:
        bool m_started = false;
        uint32_t m_recent = 0;          // one bit per window, 1 = slow, newest in bit 0
        double m_holdStart = 0.0;
        double m_holdUntil = -1.0;
        double m_goodSince = 0.0;
        double m_roomySince = -1.0;     // start of the run of roomy windows in a hold
        double m_nextHold = kFirstHoldSeconds;
        double m_lastHold = kFirstHoldSeconds;
        double m_lastEarlyResume = -1.0; // when the hold last ended early (-1: not since the last fallback)
        bool m_earlyResumeFailed = false;
    };
}

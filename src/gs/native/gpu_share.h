// gpu_share.h: how much of the GPU Smooth Motion may take (findings/83).
//
// The game's own frames come first: when the pictures between them fill the
// GPU's queue, the renderer waits for them with the game's next frame, the
// game waits for the renderer, and a level falls from 60 to 30 frames.
//   - mayQueue(): only as many pictures ahead of the game's next frame as
//     delay it by a few milliseconds.
//   - update(): a picture costs about what the game's frame does (the same
//     draws). When that alone takes the GPU about half of the time, there is
//     none left for a picture: the game's own frames are shown for a while,
//     longer each time, or until the measure stays well below that for some
//     seconds (just below is not enough: without the pictures it always falls
//     a little, and a GPU that slows down when idle measures long).
// No Vulkan here: tests/runtime/test_gpu_share.cpp.

#pragma once

#include <algorithm>
#include <cstdint>

namespace ben10::native
{
    class GpuShare
    {
    public:
        static constexpr double kShort = 3.0;      // ms: two such pictures may wait in the queue
        static constexpr double kHoldAbove = 8.0;  // ms of the game's draws in a VBlank's 16.7
        static constexpr double kGoBelow = 6.0;
        static constexpr double kGoAfter = 3.0;    // seconds below it
        static constexpr double kFirstHold = 4.0;  // seconds
        static constexpr double kLongestHold = 20.0;
        static constexpr double kWentWell = 20.0;  // seconds without a hold: the next one is short again

        // `queued`: pictures the GPU has not finished; `ms`: what one takes.
        static bool mayQueue(uint32_t queued, double ms) { return queued < (ms > 0.0 && ms < kShort ? 2u : 1u); }

        // At every VBlank. `ms`: the GPU's time for the game's draws of a
        // VBlank (0: not known yet). Whether pictures between frames stop.
        bool update(double ms, double now)
        {
            if (m_held)
            {
                if (!(ms > 0.0 && ms < kGoBelow))
                    m_above = now;
                if (now - m_above >= kGoAfter || now >= m_until)
                {
                    m_held = false;
                    m_since = now;
                }
            }
            else if (ms > kHoldAbove && now - m_since >= kSettle)
            {
                m_length = now - m_since > kWentWell ? kFirstHold : std::min(kLongestHold, m_length * 2.0);
                m_held = true;
                m_until = now + m_length;
                m_above = now;
            }
            return m_held;
        }

        bool held() const { return m_held; }

        // Another scale, or the option just came on.
        void reset(double now)
        {
            m_held = false;
            m_since = now - kSettle;
            m_length = kFirstHold / 2.0;
        }

    private:
        static constexpr double kSettle = 1.0; // seconds after a hold before the measure counts

        bool m_held = false;
        double m_until = 0.0;
        double m_above = 0.0; // the last time the measure was not below kGoBelow
        double m_since = -1e9;
        double m_length = kFirstHold / 2.0;
    };
}

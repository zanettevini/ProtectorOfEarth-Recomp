// gpu_share.h: how much of the GPU Smooth Motion may take (findings/83 s.3, s.6).
//
// The game's own frames come first: when the pictures between them fill the
// GPU's queue, the renderer waits for them with the game's next frame, the
// game waits for the renderer, and a level falls from 60 to 30 frames.
//
// The sign is a VBlank that comes while the GPU still has the draws of the one
// before to finish, or whose draws the renderer could only hand over (waiting
// for the GPU to take them) when the next one was nearly due. (Not the
// time the draws take: a GPU may slow its clock down when it has little to do,
// so that says little about how much more it could.) When that happens often:
//   - first only one picture may wait in the queue instead of two;
//   - then none is drawn: the game's own frames are shown for a while, longer
//     each time, and it tries again.
// No Vulkan here: tests/runtime/test_gpu_share.cpp.

#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>

namespace ben10::native
{
    class GpuShare
    {
    public:
        static constexpr uint32_t kRoom = 2u;      // pictures in the queue at most
        static constexpr uint32_t kWindow = 30u;   // VBlanks looked at
        static constexpr uint32_t kOften = 6u;     // late ones among them
        static constexpr double kCalm = 10.0;      // seconds without a late one: two may wait again
        static constexpr double kFirstHold = 4.0;  // seconds
        static constexpr double kLongestHold = 20.0;
        static constexpr double kWentWell = 20.0;  // seconds without a hold: the next one is short again

        // At every VBlank. `late`: as said above. Whether pictures between frames stop.
        bool update(bool late, double now)
        {
            if (m_held)
            {
                if (now < m_until)
                    return true;
                m_held = false;
                m_room = 1u;
                m_since = m_lastLate = now;
                m_recent = 0u;
                return false;
            }
            m_recent = ((m_recent << 1) | (late ? 1u : 0u)) & ((1u << kWindow) - 1u);
            if (late)
                m_lastLate = now;
            if (uint32_t(std::popcount(m_recent)) >= kOften)
            {
                m_recent = 0u;
                if (m_room > 1u)
                {
                    m_room = 1u;
                    return false;
                }
                m_length = now - m_since > kWentWell ? kFirstHold : std::min(kLongestHold, m_length * 2.0);
                m_held = true;
                m_until = now + m_length;
                return true;
            }
            if (m_room < kRoom && now - m_lastLate >= kCalm)
                m_room = kRoom;
            return false;
        }

        bool held() const { return m_held; }

        // Whether one more picture may be drawn while the GPU has `queued` to
        // finish.
        bool mayQueue(uint32_t queued) const { return queued < m_room; }

        // Another scale, or the option just came on.
        void reset(double now)
        {
            *this = GpuShare();
            m_since = m_lastLate = now;
        }

    private:
        bool m_held = false;
        uint32_t m_room = kRoom;
        uint32_t m_recent = 0;      // one bit a VBlank, 1 = late, newest in bit 0
        double m_lastLate = 0.0;
        double m_until = 0.0;
        double m_since = 0.0;       // the last hold's end
        double m_length = kFirstHold / 2.0;
    };
}

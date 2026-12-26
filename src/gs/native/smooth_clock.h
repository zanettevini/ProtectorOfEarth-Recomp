// smooth_clock.h: which moment of the game a picture shows (Smooth Motion, findings/82).
//
// WHAT IT IS FOR
//   The game makes a frame every 1/60 s (or 1/30 s); Smooth Motion shows
//   pictures at any rate. A picture at host time t shows the game at
//   t - delay: between the last frame that was already due and the one
//   before it. This turns the frames' times into that place.
//
//   - A frame's time is the host time of the VBlank that ended it. VBlanks
//     follow the host's clock but wake up a little late now and then, so
//     the times are smoothed: each is expected a whole number of VBlanks
//     after the one before and only pulled a tenth of the way to the
//     measured one.
//   - A frame can be shown only once it is drawn and compared with the one
//     before, some milliseconds after its time. The delay beyond the one
//     frame that is always needed (`margin`) follows the slowest of the
//     last frames.
//
// Seconds everywhere; no threads, no clock of its own (tests/runtime/
// test_smooth_clock.cpp).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ben10::native
{
    class SmoothClock
    {
    public:
        static constexpr double kVBlank = 1001.0 / 60000.0; // NTSC
        static constexpr uint64_t kMostVBlanks = 4;          // a longer gap is a pause, not motion
        static constexpr double kLeastMargin = 0.001;
        static constexpr double kMostMargin = 0.025;

        struct Times
        {
            double due = 0.0;    // the frame's smoothed time
            double length = 0.0; // the time since the frame before; 0: no motion from it
        };

        // The frame that ended at VBlank `vblank`, measured at `now`.
        Times frame(uint64_t vblank, double now)
        {
            Times times;
            const uint64_t passed = m_have && vblank > m_vblank ? vblank - m_vblank : 0u;
            const double expected = m_due + double(passed) * kVBlank;
            if (!m_have || passed == 0u || std::fabs(now - expected) > 2.5 * kVBlank)
                times.due = now; // start, or the game stood still
            else
            {
                times.due = expected + 0.1 * (now - expected);
                if (passed <= kMostVBlanks)
                    times.length = times.due - m_due;
            }
            m_have = true;
            m_vblank = vblank;
            m_due = times.due;
            return times;
        }

        // The frame due at `due` can be shown from `now` on.
        void ready(double due, double now)
        {
            const double late = std::clamp(now - due + 0.0005, kLeastMargin, kMostMargin);
            if (late > m_margin)
                m_margin = late;                         // at once: the next one may be as late
            else
                m_margin += 0.01 * (late - m_margin);    // back in a couple of seconds
        }

        double margin() const { return m_margin; }

        // How far the picture of time `t` is into the motion towards the
        // frame `times`: below 0 it is not due yet, 1 and above it is there.
        double share(const Times &times, double t) const
        {
            const double since = t - times.due - m_margin;
            if (times.length <= 0.0)
                return since < 0.0 ? -1.0 : 1.0;
            return since / times.length;
        }

    private:
        bool m_have = false;
        uint64_t m_vblank = 0;
        double m_due = 0.0;
        double m_margin = 0.004;
    };
}

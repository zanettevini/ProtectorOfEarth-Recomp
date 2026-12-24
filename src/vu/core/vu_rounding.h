// vu_rounding.h: the host's float mode for a VU run.

#pragma once

#include "vu/vu1_lean.h"

#include <cfenv>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace ben10::vu
{
    // The VU rounds toward zero; host float math rounds to nearest, so each
    // run switches the rounding mode and puts it back. std::fesetround and
    // std::fegetround are library calls that also set the x87 unit (in
    // ucrtbase about 6% of the game thread with many VU0 calls a frame,
    // findings/61); the port's float math is SSE only (x86-64), so on x86-64
    // the run sets the SSE control register (MXCSR rounding bits 13-14,
    // 11 = toward zero) directly, and only when it is not set already.
    struct VuRoundingScope
    {
#if defined(__x86_64__) || defined(_M_X64)
        // Round toward zero; with fast VU math also FTZ (0x8000) and DAZ
        // (0x0040), which put the lean bodies' results in the PS2's range
        // without instructions for it (findings/67).
        const unsigned kRoundingBits = NativeLean::fastMath() ? 0xE040u : 0x6000u;
        unsigned saved = _mm_getcsr();
        bool changed = (saved & kRoundingBits) != kRoundingBits;
        VuRoundingScope()
        {
            if (changed)
                _mm_setcsr(saved | kRoundingBits);
        }
        ~VuRoundingScope()
        {
            if (changed)
                _mm_setcsr(saved);
        }
#else
        int saved = std::fegetround();
        bool changed = std::fesetround(FE_TOWARDZERO) == 0;
        VuRoundingScope() = default;
        ~VuRoundingScope()
        {
            if (changed && saved != -1)
                std::fesetround(saved);
        }
#endif
        VuRoundingScope(const VuRoundingScope &) = delete;
        VuRoundingScope &operator=(const VuRoundingScope &) = delete;
    };
}

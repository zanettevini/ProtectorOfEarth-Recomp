// display_trace.cpp: optional log of the GS display registers at each VBlank.
//
// Why
//   What the PS2 shows is chosen by the privileged GS registers the game
//   writes between frames (PMODE, SMODE2, DISPFB1/2, DISPLAY1/2), not by
//   the frame buffer it draws into. Problems in how the port presents the
//   picture (which buffer, which lines, interlace) start with knowing what
//   the game puts there at each VBlank (findings/28).
//
// What this file does
//   Only with BEN10_TRACE_DISPLAY=<first>:<last> (VBlank numbers counted
//   from boot, for example 600:640): it wraps the game's VBlank handler
//   (0x0012E5F8, also wrapped by frame_rate.cpp; findings/15 s.12) and, for
//   each VBlank in that range, prints after the handler ran:
//     [display] vblank 612 field 1 pmode 0x... smode1 0x... smode2 0x3
//               dispfb1 fbp 0 fbw 10 psm 0x0A dbx 0 dby 0 display1 dx 636 dy 50 magh 3 magv 0 dw 2559 dh 447
//               dispfb2 ... display2 ...
//   field is CSR.FIELD (bit 13), the field the GS is about to show.
//   Without the variable nothing is installed.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ben10::display_trace
{
    constexpr uint32_t kVBlankHandler = 0x0012E5F8u;

    PS2Runtime::RecompiledFunction g_original = nullptr;
    uint64_t g_first = 0;
    uint64_t g_last = 0;
    uint64_t g_count = 0; // game thread only

    // DISPFB: FBP bits 0-8 (2048-word pages), FBW 9-14 (64 pixels), PSM
    // 15-19, DBX 32-42, DBY 43-53. DISPLAY: DX 0-11, DY 12-22, MAGH 23-26,
    // MAGV 27-28, DW 32-43, DH 44-54 (GS manual, privileged registers).
    void printCircuit(const char *name, uint64_t dispfb, uint64_t display)
    {
        std::fprintf(stderr,
                     " %s fbp %u fbw %u psm 0x%02X dbx %u dby %u dx %u dy %u magh %u magv %u dw %u dh %u",
                     name, unsigned(dispfb & 0x1FFu), unsigned((dispfb >> 9) & 0x3Fu), unsigned((dispfb >> 15) & 0x1Fu),
                     unsigned((dispfb >> 32) & 0x7FFu), unsigned((dispfb >> 43) & 0x7FFu), unsigned(display & 0xFFFu),
                     unsigned((display >> 12) & 0x7FFu), unsigned((display >> 23) & 0xFu), unsigned((display >> 27) & 0x3u),
                     unsigned((display >> 32) & 0xFFFu), unsigned((display >> 44) & 0x7FFu));
    }

    void vblank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_original(rdram, ctx, runtime);
        const uint64_t number = ++g_count;
        if (number < g_first || number > g_last)
            return;
        const GSRegisters &gs = runtime->memory().gs();
        std::fprintf(stderr, "[display] vblank %llu field %u pmode 0x%llX smode1 0x%llX smode2 0x%llX",
                     static_cast<unsigned long long>(number),
                     unsigned((gs.csr.load(std::memory_order_relaxed) >> 13) & 1u),
                     static_cast<unsigned long long>(gs.pmode), static_cast<unsigned long long>(gs.smode1),
                     static_cast<unsigned long long>(gs.smode2));
        if (gs.pmode & 1u)
            printCircuit("circuit1", gs.dispfb1, gs.display1);
        if (gs.pmode & 2u)
            printCircuit("circuit2", gs.dispfb2, gs.display2);
        std::fprintf(stderr, "\n");
    }

    void apply(PS2Runtime &runtime)
    {
        const char *range = std::getenv("BEN10_TRACE_DISPLAY");
        if (!range || !*range)
            return;
        char *end = nullptr;
        g_first = std::strtoull(range, &end, 10);
        g_last = (end && *end == ':') ? std::strtoull(end + 1, nullptr, 10) : g_first + 60u;
        g_original = runtime.lookupFunction(kVBlankHandler);
        if (!g_original)
            return;
        runtime.replaceFunction(kVBlankHandler, &vblank);
        std::fprintf(stderr, "[display] display registers logged for VBlanks %llu-%llu (BEN10_TRACE_DISPLAY)\n",
                     static_cast<unsigned long long>(g_first), static_cast<unsigned long long>(g_last));
    }
}

PS2_REGISTER_GAME_OVERRIDE("Display register trace (BEN10_TRACE_DISPLAY)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::display_trace::apply);

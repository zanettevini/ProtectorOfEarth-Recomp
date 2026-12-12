// gs_sync_path.cpp: libgraph's sceGsSyncPath wait loops, with a longer time step (findings/47).
//
// WHAT IT IS FOR
//   FUN_001BF478 is libgraph's sceGsSyncPath(mode, timeout) (its messages
//   "sceGsSyncPath: DMA Ch.1 does not terminate", ..., findings/09). With
//   mode 0 it waits, by spinning, until five things are idle, one after
//   the other, each loop giving up after 0x1000000 turns:
//     1. DMA channel 1 (VIF1):  D1_CHCR 0x10009000 bit 0x100 (STR)
//     2. DMA channel 2 (GIF):   D2_CHCR 0x1000A000 bit 0x100 (STR)
//     3. VIF1:                  VIF1_STAT 0x10003C00 & 0x1F000003 (FIFO count, VPS)
//     4. VU1:                   VPU-STAT (cfc2 vi29) bit 0x100 (VBS1)
//     5. the GIF:               GIF_STAT 0x10003020 & 0xC00 (APATH)
//   The game calls it when it resets its graphics state, from its main loop
//   (FUN_0014FB70, via FUN_00143660) and when the frame wait times out
//   (FUN_0012E580, draw_wait.cpp).
//
//   In the generated code every turn of these 4-instruction loops counts 32
//   EE cycles at a checkpoint, and each checkpoint steps the IOP too. What
//   ends the wait (an async VIF1/VU1 transfer delivered, a GIF transfer
//   done) happens at EE-time points, so while the game spins the PS2's
//   clock advances in 32-cycle steps, each paying the checkpoint's fixed
//   cost: the same crawl as the frame wait (findings/20 s.8) and the Bink
//   wait (findings/25 s.4 item 9). On Windows a game thread in this function
//   ran the VBlank handler 7 times in 10 s at the start of a movie, and the
//   game looked frozen (findings/47 s.2).
//
// WHAT IT DOES
//   Each loop, natively, from its head, with one change: each turn counts
//   kStepCycles (1024) EE cycles, and the turn counter (a1) advances by
//   kStepCycles / 32 so that a loop still gives up after the same PS2 time
//   as before (0x1000000 turns of 32 cycles). The registers are read the
//   same way (READ32, which also completes an async VIF1 transfer for a
//   VIF1/DMA register, ps2_memory.cpp syncVif1ForAccess), so a busy bit
//   clears at the same EE-time point as before, reached with far fewer
//   checkpoints.
//
// HOW IT HOOKS IN
//   The generated function loops inside itself; at a checkpoint it returns
//   to the scheduler with ctx->pc at the loop's head, and the scheduler then
//   calls the function registered at that address (the generated
//   entry_001bf4b0 and so on). Those five heads are replaced. The register
//   results are the generated code's: v0 (= the turn counter, from the
//   branch's delay slot), a1, a2 (loop 4) and ctx->pc at the loop's exit or
//   its "does not terminate" message, where the generated entries go on.
//   The first turns of each loop, before the first checkpoint, still run in
//   the generated function.
//   A wait longer than 100 ms of host time is logged ([gs-sync], at most
//   20 times) with the path that was busy. BEN10_GS_SYNC_STEP=32 restores
//   the original step.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace ben10::gs_sync_path
{
    uint32_t g_stepCycles = 1024u;
    constexpr uint32_t kGeneratedStep = 32u; // the generated code's cycles per turn

    struct Loop
    {
        uint32_t head;      // the loop's first instruction (sltu ...)
        int limitReg;       // the register holding 0x1000000
        int addressReg;     // the register holding the status register's address; -1 = VPU-STAT
        int maskReg;        // the register holding the mask; -1 = kMask
        uint32_t mask;
        uint32_t timeoutPc; // where the loop goes when it gives up (the message)
        uint32_t exitPc;    // where it goes when the path is idle
        const char *what;
    };

    // Addresses from the generated FUN_001bf478 (the branch targets of each
    // loop, findings/47 s.3).
    constexpr Loop kLoops[] = {
        {0x001BF4B0u, 4, 3, -1, 0x100u, 0x001BF5D4u, 0x001BF4CCu, "DMA channel 1 (VIF1)"},
        {0x001BF4F0u, 4, 3, -1, 0x100u, 0x001BF5E0u, 0x001BF50Cu, "DMA channel 2 (GIF)"},
        {0x001BF540u, 6, 4, 3, 0u, 0x001BF5ECu, 0x001BF55Cu, "VIF1 (FIFO/VPS)"},
        {0x001BF570u, 3, -1, -1, 0x100u, 0x001BF5F8u, 0x001BF58Cu, "VU1 (VBS1)"},
        {0x001BF5B0u, 4, 3, -1, 0xC00u, 0x001BF604u, 0x001BF5CCu, "GIF (APATH)"},
    };

    // Host time when a wait started at a loop (0 = no wait in progress).
    std::chrono::steady_clock::time_point g_waitStart[5];
    bool g_waiting[5] = {};
    unsigned g_logged = 0;

    void note(size_t index, bool done)
    {
        if (!g_waiting[index])
            return;
        g_waiting[index] = false;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_waitStart[index]).count();
        if (ms >= 100.0 && g_logged < 20u)
        {
            ++g_logged;
            std::fprintf(stderr, "[gs-sync] sceGsSyncPath waited %.0f ms of host time for %s%s\n", ms, kLoops[index].what,
                         done ? "" : " and gave up (\"does not terminate\")");
        }
    }

    template <size_t Index>
    void loopHead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const Loop &loop = kLoops[Index];
        if (!g_waiting[Index])
        {
            g_waiting[Index] = true;
            g_waitStart[Index] = std::chrono::steady_clock::now();
        }
        const uint32_t turns = g_stepCycles / kGeneratedStep;
        for (;;)
        {
            // v0 = turn counter (set by the previous turn's delay slot);
            // sltu v0, limit, v0: past the limit -> "does not terminate".
            if (GPR_U32(ctx, loop.limitReg) < GPR_U32(ctx, 2))
            {
                SET_GPR_U64(ctx, 2, 1u);
                ctx->pc = loop.timeoutPc;
                note(Index, false);
                return;
            }
            SET_GPR_U64(ctx, 5, GPR_U64(ctx, 5) + turns); // addiu a1, a1, 1 (x turns per step)
            uint32_t value;
            if (loop.addressReg < 0)
            {
                value = ctx->vu0_vpu_stat; // cfc2 a2, vi29
                SET_GPR_U32(ctx, 6, value);
            }
            else
            {
                value = static_cast<uint32_t>(READ32(GPR_U32(ctx, loop.addressReg)));
            }
            const uint32_t mask = loop.maskReg < 0 ? loop.mask : GPR_U32(ctx, loop.maskReg);
            SET_GPR_U64(ctx, 2, GPR_U64(ctx, 5)); // the branch's delay slot: daddu v0, a1, zero
            if ((value & mask) == 0u)
            {
                ctx->pc = loop.exitPc;
                note(Index, true);
                return;
            }
            ctx->pc = loop.head;
            if (runtime->eeCheckpointDue(g_stepCycles))
                return; // the scheduler resumes here at loop.head
        }
    }

    void apply(PS2Runtime &runtime)
    {
        if (const char *step = std::getenv("BEN10_GS_SYNC_STEP"); step && *step)
        {
            const int value = std::atoi(step);
            if (value >= 32 && value <= 65536)
                g_stepCycles = static_cast<uint32_t>(value) / kGeneratedStep * kGeneratedStep;
        }
        for (const Loop &loop : kLoops)
        {
            if (!runtime.lookupFunction(loop.head) || !runtime.lookupFunction(loop.timeoutPc) ||
                !runtime.lookupFunction(loop.exitPc))
            {
                std::fprintf(stderr, "[gs-sync] the loop entries were not found, override not installed\n");
                return;
            }
        }
        runtime.replaceFunction(kLoops[0].head, &loopHead<0>);
        runtime.replaceFunction(kLoops[1].head, &loopHead<1>);
        runtime.replaceFunction(kLoops[2].head, &loopHead<2>);
        runtime.replaceFunction(kLoops[3].head, &loopHead<3>);
        runtime.replaceFunction(kLoops[4].head, &loopHead<4>);
        std::fprintf(stderr, "[gs-sync] sceGsSyncPath wait loops native, %u EE cycles per turn (BEN10_GS_SYNC_STEP)\n",
                     g_stepCycles);
    }
}

// The registration's names are made from its line number and the port is
// built as unity batches: keep this line unique among the port's sources.
PS2_REGISTER_GAME_OVERRIDE("sceGsSyncPath wait loops with a longer time step", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::gs_sync_path::apply);

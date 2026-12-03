// bink_wait.cpp: the movie player's "is the next frame due yet?" loop counts PS2 time (findings/25 s.6).
//
// WHAT IT IS FOR
//   The Bink movie player's frame loop (game function FUN_00117960, from
//   0x001179D0) asks FUN_001aa828 (the Bink library's wait function, name
//   TBD: it returns 1 while the next frame is not due yet) up to 50,000
//   times in a row without yielding (counter in $s2, limit 0xC34F at
//   0x00117B1C). On the PS2 each turn costs a few hundred EE cycles, so
//   the loop simply burns time until the frame is due. The frame clock is
//   the Bink timer at 0x001B3790 (COP0 Count / 294,912 = milliseconds,
//   patch 0084) and the movie's audio, which the IOP plays on the EE's
//   clock.
//
//   In the generated code a turn counts only the scheduler's fixed charge
//   per call (8 EE cycles per inter-function branch), about a hundred
//   cycles for a turn that costs the host a microsecond or more. The PS2's
//   clock (Count, VBlank, the IOP and its sound) then advanced several
//   times slower than real time while a movie waited for its next frame:
//   the movies played at a few frames per second with choppy sound, and
//   the player dropped frames.
//
// WHAT IT DOES
//   Calls the generated function unchanged. When it returns 1 (still
//   waiting), it charges kWaitStepCycles (73,728 EE cycles, 0.25 ms of PS2
//   time) to the scheduler: the time the turns spent waiting on the PS2.
//   Nothing the wait function reads can change except through that time
//   passing (the timer, the IOP's audio requests, interrupts), and the
//   events due in it are taken at the next checkpoint, at most 0.25 ms
//   late. The scheduler still holds each VBlank until its real-time
//   deadline, so the PS2 clock cannot run ahead of real time by more than
//   a frame. BEN10_BINK_WAIT_STEP=<cycles> changes the step (0 = off).
//
// HOW IT HOOKS IN
//   PS2Runtime::replaceFunction on 0x001AA828, entered at its start (the
//   generated function has no loop, so the scheduler never resumes it in
//   the middle; if it ever does, the generated code runs without the
//   charge). A normal return leaves ctx->pc = the caller's $ra.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace ben10::bink_wait
{
    constexpr uint32_t kWaitFunction = 0x001AA828u; // FUN_001aa828, Bink wait (name TBD)

    uint32_t g_stepCycles = 73728u; // 0.25 ms at 294.912 MHz
    PS2Runtime::RecompiledFunction g_original = nullptr;

    void waitFunction(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const bool atStart = ctx->pc == kWaitFunction || ctx->pc == 0u;
        const uint32_t returnAddress = GPR_U32(ctx, 31);
        g_original(rdram, ctx, runtime);
        // Only a whole call that ended in "not yet" (v0 = 1) is charged; a
        // call the scheduler interrupted resumes elsewhere.
        if (atStart && g_stepCycles != 0u && ctx->pc == returnAddress && GPR_U32(ctx, 2) != 0u)
            (void)runtime->eeCheckpointDue(g_stepCycles); // the next branch yields if events are due
    }

    void apply(PS2Runtime &runtime)
    {
        if (const char *step = std::getenv("BEN10_BINK_WAIT_STEP"); step && *step)
        {
            const long value = std::strtol(step, nullptr, 10);
            if (value >= 0 && value <= 2949120) // up to 10 ms
                g_stepCycles = static_cast<uint32_t>(value);
        }
        g_original = runtime.lookupFunction(kWaitFunction);
        if (!g_original)
        {
            std::fprintf(stderr, "[bink-wait] function not found, override not installed\n");
            return;
        }
        runtime.replaceFunction(kWaitFunction, &waitFunction);
        std::fprintf(stderr, "[bink-wait] movie frame wait charges %u EE cycles per turn (BEN10_BINK_WAIT_STEP)\n",
                     g_stepCycles);
    }
}

PS2_REGISTER_GAME_OVERRIDE("Movie frame wait counts PS2 time", "SLUS_216.61", 0x00100008u, 0u, &ben10::bink_wait::apply);

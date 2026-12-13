// async_vu1_install.cpp: runs VIF1 and VU1 on a thread of their own (on by default).
//
// What it is for (findings/21 s.21-22)
//   Every game frame the game kicks two VIF1 DMA transfers from its VBlank
//   handler (FUN_0012E5F8). Each one runs the VU1 programs that transform
//   the frame's models, about 24 ms of game-thread CPU on the Linux test
//   machine, and the EE then works about 17 ms more before it next looks
//   at that transfer. With the runtime's default model the transfer is
//   done at once, inside the kick, so the EE waits for all of it.
//
// What it does
//   Unless the environment variable BEN10_ASYNC_VU1=0 is set: before the
//   game runs, PS2Memory::setAsyncVif1 (patch 0034) is turned on. It was
//   opt-in (BEN10_ASYNC_VU1=1) until the Windows measurement of
//   findings/20 s.41 (the first level at the game's own 30 fps, a fight
//   included); it became the default by the maintainer's decision (D15). A VIF1
//   kick then hands the transfer to a worker thread and the EE goes on.
//   The transfer ends for the EE (D_STAT, CHCR, the game's DMAC handler
//   FUN_0012E670) at a fixed point of the EE's own execution: an access to
//   VIF1/GIF/DMA/VU1/GS-control state, the EE going idle, the next VBlank
//   start (so the handler still runs before the VBlank handler that kicks
//   the next transfer), or, if BEN10_ASYNC_VU1_CYCLES is set, that many EE
//   cycles after the kick (checked at every EE time-slice end, patch 0097;
//   300,000 by default with BEN10_60FPS, findings/35 s.7). That is later
//   in EE time than the default model (as on the console), but it does not
//   depend on which thread is faster.
//   With BEN10_ASYNC_VU1=0 the runtime's default model runs: each transfer
//   is done inside its kick, on the game thread.

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "vu/async_vu1.h"
#include "vu/vblank_slack.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ben10::async_vu1
{
    // No EE-cycle limit by default: the next VBlank start ends a transfer
    // in flight. In the first level the EE runs about 47 million cycles
    // between a kick and its next look at the transfer (its idle thread
    // included), and a limit of 1 million made it wait for the worker
    // almost every time (findings/21 s.22).
    constexpr uint64_t kDefaultDeliveryCycles = 0u;

    // With the 60 fps option (BEN10_60FPS, findings/35 s.7) a frame has to
    // fit in one VBlank: the flip's transfer and the frame's transfer must
    // both end within it, while the game spins on its own flags (the EE is
    // never idle). Delivered only at the next VBlank, each transfer costs a
    // VBlank and the game stays at 30 fps. 300,000 EE cycles is about 1 ms
    // of the console's time.
    constexpr uint64_t kSixtyFpsDeliveryCycles = 300000u;

    bool sixtyFpsOn()
    {
        const char *setting = std::getenv("BEN10_60FPS");
        return setting != nullptr && setting[0] != '\0' && std::strcmp(setting, "0") != 0;
    }

    // The 60 fps option changed in the PC Settings menu (frame_rate_60.cpp,
    // findings/49): the delivery limit, decoupled completion and the slack
    // follow it, as at start. Game thread; the transfers in flight end first.
    void applyFrameRate(PS2Runtime &runtime)
    {
        PS2Memory &memory = runtime.memory();
        if (!memory.asyncVif1Enabled())
            return; // BEN10_ASYNC_VU1=0: nothing to change
        memory.syncVif1(PS2Memory::Vif1SyncReason::Register);
        uint64_t cycles = sixtyFpsOn() ? kSixtyFpsDeliveryCycles : kDefaultDeliveryCycles;
        if (const char *c = std::getenv("BEN10_ASYNC_VU1_CYCLES"); c != nullptr && c[0] != '\0')
            cycles = std::strtoull(c, nullptr, 10);
        bool decoupled = sixtyFpsOn();
        if (const char *d = std::getenv("BEN10_ASYNC_VU1_DECOUPLED"); d != nullptr && d[0] != '\0')
            decoupled = d[0] != '0';
        memory.setAsyncVif1(true, cycles);
        memory.setAsyncVif1Decoupled(decoupled);
        memory.setAsyncVif1VBlankSlack(decoupled && vblankSlackOn());
        std::fprintf(stderr, "[vif1-async] 60 fps %s: delivery limit %llu EE cycles, %s, %s\n", sixtyFpsOn() ? "on" : "off",
                     static_cast<unsigned long long>(cycles), decoupled ? "decoupled completion" : "completion with the transfer",
                     memory.asyncVif1VBlankSlack() ? "one frame of slack" : "no slack");
    }

    void apply(PS2Runtime &runtime)
    {
        // On unless BEN10_ASYNC_VU1 starts with '0' (D15).
        const char *on = std::getenv("BEN10_ASYNC_VU1");
        if (on != nullptr && on[0] == '0')
        {
            std::fprintf(stderr, "[vif1-async] off (BEN10_ASYNC_VU1=0): VIF1/VU1 run inside each kick on the game thread\n");
            return;
        }
        uint64_t cycles = sixtyFpsOn() ? kSixtyFpsDeliveryCycles : kDefaultDeliveryCycles;
        if (const char *c = std::getenv("BEN10_ASYNC_VU1_CYCLES"); c != nullptr && c[0] != '\0')
            cycles = std::strtoull(c, nullptr, 10);
        runtime.memory().setAsyncVif1(true, cycles);
        // Decoupled completion (patch 0098, findings/35 s.10): the DMA end
        // reaches the game while the worker still runs the transfer; the
        // game waits for the worker only at the next VBlank or when it
        // touches what the transfer works on. On with BEN10_60FPS (the
        // game's work and the VU1 work of a frame then overlap fully);
        // BEN10_ASYNC_VU1_DECOUPLED=0 or 1 overrides.
        bool decoupled = sixtyFpsOn();
        if (const char *d = std::getenv("BEN10_ASYNC_VU1_DECOUPLED"); d != nullptr && d[0] != '\0')
            decoupled = d[0] != '0';
        runtime.memory().setAsyncVif1Decoupled(decoupled);
        // One frame of slack at the VBlank (patch 0101, vblank_slack.h).
        const bool slack = decoupled && vblankSlackOn();
        runtime.memory().setAsyncVif1VBlankSlack(slack);
        if (slack)
            std::fprintf(stderr, "[vif1-async] one frame of slack at the VBlank: the picture is shown one VBlank late "
                                 "(BEN10_VBLANK_SLACK=0 turns it off)\n");
        if (decoupled)
            std::fprintf(stderr, "[vif1-async] decoupled completion: the game waits for the worker only at the next "
                                 "VBlank or when it touches VIF1/VU1/GS state (BEN10_ASYNC_VU1_DECOUPLED)\n");
        if (cycles != 0u)
            std::fprintf(stderr, "[vif1-async] VIF1/VU1 on a worker thread (default; BEN10_ASYNC_VU1=0 turns it off), "
                                 "completion by the next VBlank or %llu EE cycles after a kick\n",
                         static_cast<unsigned long long>(cycles));
        else
            std::fprintf(stderr, "[vif1-async] VIF1/VU1 on a worker thread (default; BEN10_ASYNC_VU1=0 turns it off), "
                                 "completion by the next VBlank\n");
    }
}

// (The registration's name comes from its line number: in a unity build this
// file and src/gs/gs_async_install.cpp share a translation unit, so the two
// registrations must not sit on the same line; nor may it share a line with
// another file's registration in general.)
PS2_REGISTER_GAME_OVERRIDE("Async VIF1/VU1 (BEN10_ASYNC_VU1)", "SLUS_216.61", 0x00100008u, 0u, &ben10::async_vu1::apply);

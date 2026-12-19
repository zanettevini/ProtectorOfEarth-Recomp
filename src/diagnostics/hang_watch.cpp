// hang_watch.cpp: notices when the game stops and writes what is needed to
// find out why, without anyone having to catch the moment.
//
// WHY
//   A freeze (the picture stops, no crash) cannot be studied from the log
//   alone, and taking a RAM copy by hand at the right moment means playing
//   to that point again (findings/45, 46). This file does it by itself.
//
// HOW IT KNOWS THE GAME HAS STOPPED
//   Two signs, each with its own clock (host time, stored by wrappers that
//   then call the original):
//   - the game's VBlank handler FUN_0012E5F8 (findings/15 s.12): it runs 60
//     times a second while the game thread runs, also during loading
//     screens, movies and menus; when the thread is caught in a loop it
//     stops (findings/46 s.1);
//   - the game's frames: the VIF1 DMA-end handler FUN_0012E670 with the
//     "frame kicked" bit (game state +0x08 bit 0x08, as frame_rate.cpp
//     counts them). The game draws 30-60 frames a second in levels, menus,
//     loading screens and movies. When the main thread dies (a jump to a
//     missing address, `[guest-branch:missing-target]`) the interrupt
//     thread can still run VBlank handlers, so only this clock stops
//     (findings/46 s.4).
//   A watcher thread looks every half second; either clock older than
//   BEN10_HANG_SECONDS seconds (default 8) is a hang.
//
// WHAT IT WRITES THEN (once per hang)
//   - to the log: "[hang] ..." lines: how long, the game's heap (the newlib
//     sbrk break at 0x00229248 against EndOfHeap) and the allocations the
//     heap refused, if any;
//   - a copy of the 32 MB of EE RAM: <BEN10_HANG_DIR>/hang_<n>.bin, or in
//     the current folder without that variable; a second copy 10 s later,
//     so that what still changes can be seen (tools/analyzer).
//   The files are the game's memory: never commit them (AGENTS.md s.2).
//
// THE HEAP'S REFUSALS (always, cheap)
//   The game's sbrk FUN_001C54B0 is wrapped: when it returns -1 (the heap
//   cannot grow) the log says how much was asked, the break and the limit:
//     [heap] sbrk refused 31744 bytes: break 0x01FDB000, limit 0x01FE0000
//   That was the cause of the Area 51 freeze (findings/45). The game does
//   not always check a failed allocation, so this line, written at the
//   moment, is the most direct evidence there is.
//
// BEN10_HANG_WATCH=0 turns both off.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_memory.h"

#include "diagnostics/frame_counters.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>

// Named namespace: the port sources are compiled as one unity batch.
namespace ben10::hang_watch
{
    constexpr uint32_t kVBlankHandler = 0x0012E5F8u; // the game's VBlank handler (findings/15 s.12)
    constexpr uint32_t kSbrk = 0x001C54B0u;          // the game's newlib sbrk (findings/45 s.2)
    constexpr uint32_t kSbrkBreak = 0x00229248u;     // its current break
    constexpr uint32_t kDmaEndHandler = 0x0012E670u; // VIF1 DMA end: a frame's DMA finished (frame_rate.cpp)
    constexpr uint32_t kGameState = 0x00268540u;     // the game's state struct (findings/15 s.12)
    constexpr uint32_t kFrameKickedBit = 0x08u;      // state +0x08: a frame's DMA was kicked

    PS2Runtime::RecompiledFunction g_originalVBlank = nullptr;
    PS2Runtime::RecompiledFunction g_originalSbrk = nullptr;
    PS2Runtime::RecompiledFunction g_originalDmaEnd = nullptr;

    // Host time of the latest VBlank handler, in steady-clock milliseconds
    // (0 = none yet).
    std::atomic<int64_t> g_lastVBlankMs{0};
    std::atomic<int64_t> g_lastFrameMs{0}; // the latest game frame, the same way
    std::atomic<uint32_t> g_refusals{0};
    std::atomic<uint32_t> g_lastRefusedBytes{0};

    int64_t nowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    void watchedVBlank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_lastVBlankMs.store(nowMs(), std::memory_order_relaxed);
        frame_counters::vblanks.fetch_add(1, std::memory_order_relaxed);
        g_originalVBlank(rdram, ctx, runtime);
    }

    void watchedDmaEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Read the flag before the original handler clears it.
        const uint32_t *state = reinterpret_cast<const uint32_t *>(getConstMemPtr(rdram, kGameState + 0x08u));
        if (state && (*state & kFrameKickedBit) != 0u)
        {
            g_lastFrameMs.store(nowMs(), std::memory_order_relaxed);
            frame_counters::frames.fetch_add(1, std::memory_order_relaxed);
        }
        g_originalDmaEnd(rdram, ctx, runtime);
    }

    void watchedSbrk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const int32_t asked = static_cast<int32_t>(getRegU32(ctx, 4)); // a0 = increment
        g_originalSbrk(rdram, ctx, runtime);
        if (getRegU32(ctx, 2) != 0xFFFFFFFFu) // v0 = old break, or -1
            return;
        const uint32_t count = g_refusals.fetch_add(1, std::memory_order_relaxed) + 1u;
        g_lastRefusedBytes.store(static_cast<uint32_t>(asked), std::memory_order_relaxed);
        if (count <= 20u)
        {
            const uint32_t *brk = reinterpret_cast<const uint32_t *>(getConstMemPtr(rdram, kSbrkBreak));
            std::fprintf(stderr, "[heap] sbrk refused %d bytes: break 0x%08X, limit 0x%08X\n", asked, brk ? *brk : 0u,
                         runtime ? runtime->guestHeapLimit() : 0u);
            std::fflush(stderr);
        }
    }

    bool writeRam(PS2Runtime *runtime, const std::filesystem::path &file)
    {
        std::FILE *f = std::fopen(file.string().c_str(), "wb");
        if (!f)
            return false;
        const size_t written = std::fwrite(runtime->memory().getRDRAM(), 1, PS2_RAM_SIZE, f);
        std::fclose(f);
        return written == PS2_RAM_SIZE;
    }

    // The EE threads as the scheduler last published them (its snapshot,
    // taken every few dispatches): where each one is and what it waits for.
    void logThreads(PS2Runtime *runtime, const char *when)
    {
        static const char *const kStatus[] = {"running", "ready", "waiting", "waiting+suspended", "suspended",
                                              "dormant"};
        static const char *const kWait[] = {"", "sleep", "semaphore", "event flag", "vsync", "external", "mpeg"};
        const EeKernelSnapshot snap = runtime->eeScheduler().snapshot();
        std::fprintf(stderr, "[hang] EE threads (%s): cycle %llu, running thread %d\n", when,
                     static_cast<unsigned long long>(snap.eeCycle), snap.runningThreadId);
        for (const EeThreadSnapshot &t : snap.threads)
        {
            const unsigned status = static_cast<unsigned>(t.status);
            const unsigned wait = static_cast<unsigned>(t.waitReason);
            std::fprintf(stderr, "[hang]   thread %d %s%s%s (id %d) pc 0x%08X ra 0x%08X sp 0x%08X prio %d\n", t.id,
                         status < 6u ? kStatus[status] : "?", wait != 0u ? " on " : "",
                         wait < 7u ? kWait[wait] : "?", t.waitId, t.pc, t.ra, t.sp, t.currentPriority);
        }
        std::fflush(stderr);
    }

    void report(PS2Runtime *runtime, const std::filesystem::path &dir, unsigned hang, double seconds, const char *what)
    {
        uint8_t *rdram = runtime->memory().getRDRAM();
        const uint32_t *brk = reinterpret_cast<const uint32_t *>(getConstMemPtr(rdram, kSbrkBreak));
        const uint32_t breakNow = brk ? *brk : 0u;
        const uint32_t limit = runtime->guestHeapLimit();
        std::fprintf(stderr, "[hang] the game has stopped: no %s for %.0f s (hang %u)\n", what, seconds, hang);
        const long long freeKb = (static_cast<long long>(limit) - static_cast<long long>(breakNow)) / 1024;
        std::fprintf(stderr, "[hang] heap: break 0x%08X, limit 0x%08X (%lld KB free); sbrk refusals: %u (last %u bytes)\n",
                     breakNow, limit, freeKb, g_refusals.load(), g_lastRefusedBytes.load());
        logThreads(runtime, "now");
        for (int copy = 0; copy < 2; ++copy)
        {
            if (copy == 1)
                std::this_thread::sleep_for(std::chrono::seconds(10));
            const std::filesystem::path file =
                dir / ("hang_" + std::to_string(hang) + (copy == 0 ? "" : "_later") + ".bin");
            if (copy == 1)
                logThreads(runtime, "10 s later");
            if (writeRam(runtime, file))
                std::fprintf(stderr, "[hang] RAM copy: %s\n", file.string().c_str());
            else
                std::fprintf(stderr, "[hang] could not write %s\n", file.string().c_str());
            std::fflush(stderr);
        }
    }

    void apply(PS2Runtime &runtime)
    {
        if (const char *off = std::getenv("BEN10_HANG_WATCH"); off && off[0] == '0')
            return;
        g_originalVBlank = runtime.lookupFunction(kVBlankHandler);
        g_originalSbrk = runtime.lookupFunction(kSbrk);
        g_originalDmaEnd = runtime.lookupFunction(kDmaEndHandler);
        if (!g_originalVBlank || !g_originalSbrk || !g_originalDmaEnd)
        {
            std::fprintf(stderr, "[hang] watch off: the VBlank handler, the DMA-end handler or sbrk was not found\n");
            return;
        }
        runtime.replaceFunction(kVBlankHandler, &watchedVBlank);
        runtime.replaceFunction(kDmaEndHandler, &watchedDmaEnd);
        runtime.replaceFunction(kSbrk, &watchedSbrk);

        double limitSeconds = 8.0;
        if (const char *s = std::getenv("BEN10_HANG_SECONDS"); s && std::atof(s) >= 2.0)
            limitSeconds = std::atof(s);
        std::filesystem::path dir = ".";
        if (const char *d = std::getenv("BEN10_HANG_DIR"); d && *d)
            dir = d;
        std::error_code error;
        std::filesystem::create_directories(dir, error);
        std::fprintf(stderr, "[hang] watch on: after %.0f s without a VBlank or a game frame, RAM copies go to %s\n", limitSeconds,
                     std::filesystem::absolute(dir, error).string().c_str());

        PS2Runtime *rt = &runtime;
        std::thread([rt, dir, limitSeconds] {
            unsigned hangs = 0;
            bool reported = false;
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                const int64_t lastVBlank = g_lastVBlankMs.load(std::memory_order_relaxed);
                const int64_t lastFrame = g_lastFrameMs.load(std::memory_order_relaxed);
                if (lastVBlank == 0 || lastFrame == 0)
                    continue; // the game has not started yet
                const int64_t now = nowMs();
                const double vblankSeconds = static_cast<double>(now - lastVBlank) / 1000.0;
                const double frameSeconds = static_cast<double>(now - lastFrame) / 1000.0;
                const bool noVBlank = vblankSeconds >= limitSeconds;
                const double seconds = noVBlank ? vblankSeconds : frameSeconds;
                if (seconds < limitSeconds)
                {
                    if (reported)
                        std::fprintf(stderr, "[hang] the game runs again\n");
                    reported = false;
                    continue;
                }
                if (reported || hangs >= 3)
                    continue;
                reported = true;
                report(rt, dir, ++hangs, seconds, noVBlank ? "VBlank handler" : "game frame");
            }
        }).detach();
    }
}

// The registration's names are made from its line number, and the port's
// sources are built as unity batches: this line must not match another
// source's registration line (vibration.cpp's is 184).
PS2_REGISTER_GAME_OVERRIDE("Hang watch and heap refusals (BEN10_HANG_WATCH)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::hang_watch::apply);

// hitch_log.cpp: one log line for every frame of a level that takes much
// longer than it should, saying where its time went (findings/77).
//
//   [hitch] CANYON 0:35: a frame took 123 ms: 98 ms waiting for the renderer
//   (shader compile 88 ms), 12 ms disc read, 13 ms other work
//
// Always on, so that a player's log is enough to see why the game stuttered;
// BEN10_HITCH_LOG=0 turns it off. The time after the name is counted from
// the level's first log line ("level 11 starts"), as the summary's is.
// hitch_rule.h has the rule and the wording, hitch_log.h the timers.
//
// HOW IT HOOKS IN
//   - FUN_0012E670, the VIF1 DMA-end handler, called with bit 0x08 of the
//     game state's flags set, is a finished frame (findings/15 s.12, as
//     frame_rate.cpp and hang_watch.cpp count them). The wrapper compares
//     the counters with those of the frame before.
//   - FUN_0012E808 sets up a mode (findings/35 s.3): the game calls it after
//     it has opened a level's files. Frames count from the one after it, so
//     the loading before it does not. It also runs when the game sets the
//     same level up again. Should it not come within kSetUpSeconds, the
//     frames count from then on.
//   - Not looked at: the frames of the title screen, the map, the extras and
//     the attract demo (level_log.cpp says which section it is), those with
//     a movie playing (the player's word at 0x0021E058 is 1, findings/36
//     s.3), and those of two seconds after a PC Settings change
//     (live_settings.cpp calls excuse()).
//   - The frame time the game aims at: its flip interval in VBlanks, state
//     +0x18 (base) or +0x1C (in use, twice the base while the 60 fps option
//     holds 30; findings/35 s.3), the larger of this frame's and the last
//     one's, so the switch between 60 and 30 is not a hitch.
//
// WHERE THE TIMES COME FROM
//   - hitch_log::Scope in the port's code;
//   - ps2_stall::Timer in PS2Recomp's runtime (patch 0124): the wait for the
//     VIF1 worker and the memory card's files;
//   - ps2_pacing::waitedNanoseconds() (patch 0116): the scheduler's wait for
//     the next VBlank or an event, which is not a cause;
//   - the game thread's CPU time, to tell work from being blocked: on Linux
//     its CPU clock, on Windows QueryThreadCycleTime. GetThreadTimes moves
//     in steps of a clock interrupt (up to 15.6 ms), too coarse for a frame
//     of 50 ms. The thread's cycles are compared with the time stamp
//     counter's over the same frame: only their ratio is used, since
//     Windows does not promise what a cycle is in seconds.

#include "diagnostics/hitch_log.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"
#include "runtime/ps2_pacing.h"
#include "runtime/ps2_stall.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
// Declared here, as ThreadNaming.h does: <windows.h> clashes with the
// runtime's headers.
extern "C"
{
    __declspec(dllimport) void *__stdcall GetCurrentThread(void);
    __declspec(dllimport) int __stdcall QueryThreadCycleTime(void *thread, unsigned long long *cycles);
}
#else
#include <time.h>
#endif

// Named namespace: the port sources are compiled as unity batches.
namespace ben10::hitch_log
{
    constexpr uint32_t kFrameEndHandler = 0x0012E670u; // VIF1 DMA end (findings/15 s.12)
    constexpr uint32_t kModeSetUp = 0x0012E808u;       // a mode starts (findings/35 s.3)
    constexpr uint32_t kFrameState = 0x00268540u;      // the game's state struct (findings/15 s.12)
    constexpr uint32_t kKickedBit = 0x08u;             // state +0x08: a frame's DMA was kicked
    constexpr uint32_t kMovieWord = 0x0021E058u;       // 1: a movie plays (findings/36 s.3)
    constexpr int64_t kSetUpSeconds = 20;              // a level counts as running after this at the latest

    PS2Runtime::RecompiledFunction g_originalFrameEnd = nullptr;
    PS2Runtime::RecompiledFunction g_originalModeSetUp = nullptr;

    // The thread's CPU time and the clock it is compared with, in units of
    // the platform's own: only (cpu now - cpu before) / (clock now - clock
    // before) is used.
    struct CpuClock
    {
        uint64_t cpu = 0;
        uint64_t clock = 0;
        bool known = false;
    };

    CpuClock readCpuClock()
    {
        CpuClock c;
#if defined(_WIN32)
        unsigned long long cycles = 0;
        c.known = QueryThreadCycleTime(GetCurrentThread(), &cycles) != 0;
        c.cpu = cycles;
        c.clock = __rdtsc();
#else
        timespec t{};
        c.known = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0;
        c.cpu = static_cast<uint64_t>(t.tv_sec) * 1000000000u + static_cast<uint64_t>(t.tv_nsec);
        c.clock = static_cast<uint64_t>(detail::nowNs());
#endif
        return c;
    }

    // Everything as it was at the end of a frame.
    struct Counters
    {
        int64_t ns = 0; // steady clock
        CpuClock cpu;
        uint64_t idleNs = 0;
        uint64_t gameThreadNs[hitch_rule::kCauseCount] = {};
        uint64_t otherThreadsNs[hitch_rule::kCauseCount] = {};
        uint32_t targetVBlanks = 1;
        bool movie = false;
    };

    // Game thread only, but for the two atomics of the summary.
    bool g_installed = false;
    bool g_inLevel = false;       // the section is a level
    bool g_setUp = false;         // ... and the game has set it up
    int64_t g_sectionStartNs = 0;
    char g_sectionName[40] = "";
    Counters g_before;            // ns 0: no frame yet
    hitch_rule::Rule g_rule;
    hitch_rule::Tally g_tally;
    std::atomic<uint32_t> g_count{0};
    std::atomic<double> g_longestMs{0.0};

    void sectionStarts(const char *name, bool inLevel)
    {
        std::snprintf(g_sectionName, sizeof(g_sectionName), "%s", name);
        g_inLevel = inLevel;
        g_setUp = false;
        g_sectionStartNs = detail::nowNs();
        g_rule = hitch_rule::Rule{};
        g_tally = hitch_rule::Tally{};
        g_count.store(0u, std::memory_order_relaxed);
        g_longestMs.store(0.0, std::memory_order_relaxed);
    }

    void sectionHitches(uint32_t &count, double &longestMs)
    {
        count = g_count.load(std::memory_order_relaxed);
        longestMs = g_longestMs.load(std::memory_order_relaxed);
    }

    void frameFinished(uint8_t *rdram)
    {
        detail::t_isGameThread = true;
        Counters now;
        now.ns = detail::nowNs();
        now.cpu = readCpuClock();
        now.idleNs = ps2_pacing::waitedNanoseconds();
        for (size_t i = 0; i < hitch_rule::kCauseCount; ++i)
        {
            now.gameThreadNs[i] = detail::g_gameThreadNs[i].load(std::memory_order_relaxed);
            now.otherThreadsNs[i] = detail::g_otherThreadsNs[i].load(std::memory_order_relaxed);
        }
        // +0x18 the base flip interval, +0x1C the one in use; 1, 2 or 4.
        now.targetVBlanks = std::clamp(std::max(FAST_READ32(kFrameState + 0x18u), FAST_READ32(kFrameState + 0x1Cu)), 1u, 4u);
        now.movie = FAST_READ32(kMovieWord) == 1u;
        const Counters before = g_before;
        g_before = now;

        if (!g_inLevel || before.ns == 0)
            return;
        if (!g_setUp && now.ns - g_sectionStartNs < kSetUpSeconds * 1000000000)
            return;
        if (now.movie || before.movie || before.ns <= detail::g_excusedUntilNs.load(std::memory_order_relaxed))
            return;

        const auto ms = [](uint64_t from, uint64_t to) { return to > from ? static_cast<double>(to - from) * 1.0e-6 : 0.0; };
        hitch_rule::Frame frame;
        frame.ms = ms(static_cast<uint64_t>(before.ns), static_cast<uint64_t>(now.ns));
        const double targetMs = hitch_rule::kVBlankMs * std::max(now.targetVBlanks, before.targetVBlanks);
        if (!g_rule.isHitch(frame.ms, targetMs))
            return;

        frame.idleMs = ms(before.idleNs, now.idleNs);
        for (size_t i = 0; i < hitch_rule::kCauseCount; ++i)
        {
            frame.gameThread[i] = ms(before.gameThreadNs[i], now.gameThreadNs[i]);
            frame.otherThreads[i] = ms(before.otherThreadsNs[i], now.otherThreadsNs[i]);
        }
        if (before.cpu.known && now.cpu.known && now.cpu.clock > before.cpu.clock && now.cpu.cpu >= before.cpu.cpu)
            frame.cpuMs = frame.ms * std::min(1.0, static_cast<double>(now.cpu.cpu - before.cpu.cpu) /
                                                       static_cast<double>(now.cpu.clock - before.cpu.clock));

        const hitch_rule::Tally::Log log = g_tally.add(frame.ms);
        g_count.store(g_tally.count, std::memory_order_relaxed);
        g_longestMs.store(g_tally.longestMs, std::memory_order_relaxed);
        if (log == hitch_rule::Tally::Log::Nothing)
            return;
        char text[400];
        hitch_rule::describe(frame, text, sizeof(text));
        const int seconds = static_cast<int>((now.ns - g_sectionStartNs) / 1000000000);
        std::fprintf(stderr, "[hitch] %s %d:%02d: %s%s\n", g_sectionName, seconds / 60, seconds % 60, text,
                     log == hitch_rule::Tally::Log::LastLine ? " (this level's next hitches are only counted)" : "");
        std::fflush(stderr);
    }

    void hookedFrameEnd(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Read the flag before the original handler clears it.
        if ((FAST_READ32(kFrameState + 0x08u) & kKickedBit) != 0u)
            frameFinished(rdram);
        g_originalFrameEnd(rdram, ctx, runtime);
    }

    void hookedModeSetUp(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_setUp = true;
        excuse(); // the frame being made has the loading in it
        g_originalModeSetUp(rdram, ctx, runtime);
    }

    // PS2Recomp's timers (patch 0124), on the thread that was timed.
    void fromRuntime(ps2_stall::Cause cause, uint64_t ns)
    {
        switch (cause)
        {
        case ps2_stall::Cause::Vif1Worker: add(Cause::Vif1Worker, ns); break;
        case ps2_stall::Cause::DiscRead: add(Cause::DiscRead, ns); break;
        case ps2_stall::Cause::MemoryCard: add(Cause::MemoryCard, ns); break;
        }
    }

    void apply(PS2Runtime &runtime)
    {
        if (const char *off = std::getenv("BEN10_HITCH_LOG"); off && std::strcmp(off, "0") == 0)
            return;
        if (g_installed)
            return;
        g_originalFrameEnd = runtime.lookupFunction(kFrameEndHandler);
        g_originalModeSetUp = runtime.lookupFunction(kModeSetUp);
        if (!g_originalFrameEnd)
        {
            std::fprintf(stderr, "[hitch] off: the DMA-end handler was not found\n");
            return;
        }
        g_installed = true;
        runtime.replaceFunction(kFrameEndHandler, &hookedFrameEnd);
        if (g_originalModeSetUp)
            runtime.replaceFunction(kModeSetUp, &hookedModeSetUp);
        ps2_stall::setSink(&fromRuntime);
    }
}

PS2_REGISTER_GAME_OVERRIDE("Log line for every hitch (BEN10_HITCH_LOG)", "SLUS_216.61", 0x00100008u, 0u, &ben10::hitch_log::apply);

// frame_rate_60.cpp: an option to run the game at 60 frames per second, BEN10_60FPS=1 (findings/35).
//
// WHAT THE GAME DOES (findings/35)
//   The game's frame state is the global 0x00268540 (findings/15 s.12):
//     +0x0C VBlank counter (the VBlank handler FUN_0012e5f8 adds 1)
//     +0x10 the VBlank of the last buffer flip
//     +0x14 frames in a row that were on time
//     +0x18 base flip interval in VBlanks: 2, from a settings byte
//           (settings + 0x822, the settings being game object + 0x50)
//     +0x1C flip interval in use: the VBlank handler flips the buffers
//           when a frame is ready and +0x1C VBlanks have passed since +0x10
//     +0x20 logic ticks per drawn frame at the base interval: 1
//   The game object (0x00266C70) holds the logic's time step at +0x68:
//   FUN_0012e808 sets it to (+0x18 / +0x20) / 60 seconds when a mode
//   starts: 1/60 s with a base of 1 VBlank in the title screen, 1/30 s
//   with 2 in the levels. Each frame, the main loop FUN_00144b88 sets +0x1C
//   to the base interval, or to twice it with twice the logic ticks when
//   frames are late (fewer than 4 on time), or to the base alone while a
//   movie plays; then it runs the logic ticks (FUN_00143950 each) and
//   draws.
//
// WHAT THIS OVERRIDE DOES
//   With BEN10_60FPS=1, before each logic tick (FUN_00143950) a base
//   interval (+0x18) of 2 becomes 1 VBlank and the time step 1/60 s, as
//   the title screen has them: the game then
//   flips every VBlank and moves its logic by 1/60 s per tick. When the
//   port cannot draw 60 frames a second, the game's own late-frame rule
//   doubles the interval and the ticks (30 frames, two 1/60 s ticks each),
//   so its speed stays the same. That rule measures frames with EE Timer 0,
//   which the port does not run (the times read 0), so this override has
//   its own: when the VBlanks come clearly slower than 60 a second, it
//   holds the game's on-time count at 0 for a while (30 fps at full
//   speed), then tries 60 again when the EE thread has room for it
//   (findings/35 s.7, findings/61; frame_pace_rule.h). The VIF1 transfers
//   must also end within a VBlank: with BEN10_60FPS the async VIF1 worker
//   gets a delivery limit (src/vu/async_vu1_install.cpp, patch 0097).
//   The replacements are installed whether or not the option is on; off,
//   they only call the originals. The PC Settings menu (findings/41, 49)
//   turns the option on and off while the game runs: the next logic tick
//   switches the level to 60 (or back to its own 30), and the VIF1
//   delivery limit, decoupled completion and the VBlank slack follow
//   (async_vu1::applyFrameRate). Logic that counts updates
//   instead of using the time step runs twice as often at 60 (findings/35
//   s.4); two such places are handled below: script waits (s.12) and the
//   distance at which a rising object still counts as on the ground (s.14).

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"
#include "settings/live_settings.h"
#include "vu/async_vu1.h"
#include "overrides/frame_pace_rule.h"
#include "diagnostics/frame_counters.h"
#include "runtime/ps2_pacing.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace ben10::frame_rate_60
{
    constexpr uint32_t kTickFunction = 0x00143950u;    // FUN_00143950, one logic tick (name TBD)
    constexpr uint32_t kBaseInterval = 0x00268558u;    // frame state + 0x18
    constexpr uint32_t kGameObject = 0x00266C70u;      // the game object (FUN_00143660's s0)
    constexpr uint32_t kTimeStep = kGameObject + 0x68u; // float, seconds per logic tick

    constexpr uint32_t kOnTimeFrames = 0x00268554u;    // frame state + 0x14
    constexpr uint32_t kVBlankCounter = 0x0026854Cu;   // frame state + 0x0C

    PS2Runtime::RecompiledFunction g_original = nullptr;
    uint32_t g_reported = 0;

    // The port's own late-frame rule (findings/35 s.7, s.16, findings/61).
    // The game decides that frames are late from EE Timer 0 times that the
    // port does not produce (they read 0), so it never falls back to 30 fps
    // by itself. When the port cannot keep up, its VBlanks come late instead
    // (they follow the EE's clock), and the game would run in slow motion.
    // So the host time of every 15 VBlanks (a quarter of a second) is
    // measured, with the time the EE thread spent waiting for the next
    // VBlank in it (the scheduler's wait counter, patch 0116), and
    // PaceRule (frame_pace_rule.h) decides: while it holds 30 fps, the
    // on-time count (+0x14) is kept at 0, and the game's own rule then flips
    // every second VBlank with two 1/60 s ticks per frame (30 fps at full
    // speed).
    constexpr uint32_t kMeasureVBlanks = 15u;

    using Clock = std::chrono::steady_clock;
    bool g_sixtyMode = false;                     // the override switched the current mode to 60 fps
    uint32_t g_measureStartVBlank = 0;
    Clock::time_point g_measureStart{};
    uint64_t g_measureStartWaitedNs = 0;
    const Clock::time_point g_clockZero = Clock::now();
    PaceRule g_rule;
    constexpr double kRuleKeptSeconds = 60.0;     // a level set up sooner after the last one keeps its rule
    double g_ruleSince = -1.0;                    // when g_rule was last started anew, seconds since g_clockZero
    unsigned g_settingsSeen = 0;                  // settings::changes() the rule was started with
    uint32_t g_fallbacks = 0;
    uint32_t g_resumes = 0;
    bool g_fallback = true;                       // BEN10_60FPS_FALLBACK=0 (tests): never fall back

    void watchPace(uint8_t *rdram)
    {
        const auto now = Clock::now();
        const double nowSeconds = std::chrono::duration<double>(now - g_clockZero).count();
        const uint32_t vblank = FAST_READ32(kVBlankCounter);
        const uint64_t waitedNs = ps2_pacing::waitedNanoseconds();
        const bool holding = g_rule.holding(nowSeconds);
        frame_counters::holdingThirty.store(holding, std::memory_order_relaxed);
        if (holding)
            FAST_WRITE32(kOnTimeFrames, 0u);
        if (!g_rule.started() || vblank < g_measureStartVBlank)
        {
            if (!g_rule.started())
                g_rule.start(nowSeconds);
            g_measureStart = now;
            g_measureStartVBlank = vblank;
            g_measureStartWaitedNs = waitedNs;
            return;
        }
        if (vblank - g_measureStartVBlank < kMeasureVBlanks)
            return;
        const double seconds = std::chrono::duration<double>(now - g_measureStart).count();
        const double rate = (vblank - g_measureStartVBlank) / seconds;
        const double waited = static_cast<double>(waitedNs - g_measureStartWaitedNs) * 1e-9;
        const double busy = std::clamp(1.0 - waited / seconds, 0.0, 1.0);
        g_measureStart = now;
        g_measureStartVBlank = vblank;
        g_measureStartWaitedNs = waitedNs;
        switch (g_rule.onWindow(nowSeconds, seconds, rate, busy))
        {
        case PaceRule::Action::FallBack:
            FAST_WRITE32(kOnTimeFrames, 0u);
            frame_counters::holdingThirty.store(true, std::memory_order_relaxed);
            if (g_fallbacks++ < 32u)
            {
                // The share at 30 fps before this try: with the speed 60
                // reached, how well the first predicts the second (findings/73).
                char before[32] = "";
                if (g_rule.triedFromBusy() >= 0.0)
                    std::snprintf(before, sizeof(before), ", %.0f%% at 30 fps before", g_rule.triedFromBusy() * 100.0);
                std::fprintf(stderr, "[60fps] %.1f VBlanks per second (game thread %.0f%% busy%s): 30 fps for up to %.0f s, "
                                     "less after 2 s under %.0f%% busy\n",
                             rate, busy * 100.0, before, g_rule.holdSeconds(), g_rule.retryBusyShare() * 100.0);
            }
            break;
        case PaceRule::Action::Resume:
            frame_counters::holdingThirty.store(false, std::memory_order_relaxed);
            if (g_resumes++ < 32u)
                std::fprintf(stderr, "[60fps] game thread %.0f%% busy at 30 fps for 2 s: 60 fps again\n", busy * 100.0);
            break;
        case PaceRule::Action::None:
            break;
        }
    }

    // Off and on while the game runs. Once installed (the option on at
    // start), the override is suspended (its replacements do nothing:
    // every one of them checks g_sixtyMode or g_suspended):
    //   - while the PC Settings menu has turned the option off
    //     (findings/41);
    //   - tools (BEN10_60FPS_SWITCH=<file>): while that file exists, so the
    //     same scene can be compared at 30 and 60 fps in one run (the jump
    //     at 60 fps, findings/35 s.11).
    // Suspending a level running at 60 fps puts back its own settings (base
    // 2, 1/30 s); resuming switches the next mode with base 2, as at start.
    std::string g_switchFile;
    bool g_fileSuspended = false;
    std::atomic<bool> g_optionOn{false};
    bool g_suspended = true; // game thread: the effective state

    void tickFunction(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        if (!g_switchFile.empty())
        {
            static uint32_t ticks = 0;
            if ((ticks++ % 30u) == 0u)
            {
                std::error_code error;
                const bool exists = std::filesystem::exists(g_switchFile, error);
                if (exists != g_fileSuspended)
                    std::fprintf(stderr, "[60fps] %s (BEN10_60FPS_SWITCH)\n", exists ? "suspended: 30 fps" : "on again");
                g_fileSuspended = exists;
            }
        }
        const bool suspend = g_fileSuspended || !g_optionOn.load(std::memory_order_relaxed);
        if (suspend != g_suspended)
        {
            g_suspended = suspend;
            if (suspend && g_sixtyMode)
            {
                // Back to the level's own settings: base 2, 1/30 s.
                FAST_WRITE32(kBaseInterval, 2u);
                const float step = 1.0f / 30.0f;
                uint32_t bits;
                std::memcpy(&bits, &step, sizeof(bits));
                FAST_WRITE32(kTimeStep, bits);
                g_sixtyMode = false;
            }
        }
        if (g_suspended)
        {
            frame_counters::holdingThirty.store(false, std::memory_order_relaxed);
            g_original(rdram, ctx, runtime);
            return;
        }
        // A mode with the 30 fps base (2) gets the 60 fps one; checked on
        // every tick, since FUN_0012e808 sets it again when a mode starts.
        const uint32_t base = FAST_READ32(kBaseInterval);
        // Another resolution, anti-aliasing...: the holds and failed tries were
        // the old setting's. After 4x4 anti-aliasing was tried in full screen,
        // a level stayed at 30 for half a minute with a light one (findings/83).
        if (const unsigned changes = settings::changes(); changes != g_settingsSeen)
        {
            g_settingsSeen = changes;
            g_rule = PaceRule{};
            g_ruleSince = std::chrono::duration<double>(Clock::now() - g_clockZero).count();
        }
        if (base == 2u)
        {
            g_sixtyMode = true;
            // The game set up a level (or the option was turned on): the hold
            // and the failed tries of the scene before do not count for it.
            // The Oil Derrick boss's 30 s hold went on through the map and
            // the first 14 s of the next level (findings/73). Whether the
            // game also comes here on a retry or a checkpoint is not known,
            // so the rule is kept when it is younger than kRuleKeptSeconds:
            // restarts in the middle of a heavy fight cannot add up to
            // switching back and forth.
            const double nowSeconds = std::chrono::duration<double>(Clock::now() - g_clockZero).count();
            if (g_ruleSince < 0.0 || nowSeconds - g_ruleSince >= kRuleKeptSeconds)
            {
                g_rule = PaceRule{};
                g_ruleSince = nowSeconds;
            }
            FAST_WRITE32(kBaseInterval, 1u);
            const float step = 1.0f / 60.0f;
            uint32_t bits;
            std::memcpy(&bits, &step, sizeof(bits));
            FAST_WRITE32(kTimeStep, bits);
            if (g_reported++ < 32u) // often enough to see in a log when the game does this
                std::fprintf(stderr, "[60fps] base flip interval 2 -> 1 VBlank, logic step 1/60 s (BEN10_60FPS)\n");
        }
        else if (base != 1u)
        {
            g_sixtyMode = false;
        }
        if (g_sixtyMode && g_fallback && FAST_READ32(kBaseInterval) == 1u)
            watchPace(rdram);
        g_original(rdram, ctx, runtime);
    }

    // Leaving the ground (findings/35 s.14). The player's script decides
    // each update whether the object stands on the ground by comparing its
    // height (+0x1A4, the scripts' object property 0x12) with the height
    // of the ground under it found by ass_GroundCollision (+0x36C, property
    // 0x45, read through FUN_00185ba0): on the ground while
    // height < ground + 0.3. At 30 updates a second a jump's take-off
    // update lifts the object 0.36, so the check (later in the same update)
    // sees it in the air; at 60 the take-off lifts it 0.19, the check finds
    // it "on the ground" and the script takes its landing path at once
    // (landing animation and sound) while the object keeps rising. The
    // jump counter then starts again: a third jump in the air, and a
    // stalled update at the double jump. A rule that gives the same answer
    // at both rates: while the object is rising, the distance counts per
    // update, so at 60 it is half (0.15). When the script of a rising
    // object reads its ground height while it is 0.15-0.3 above it (the
    // only case where the two rules differ), the value it gets is 0.15
    // lower. Rising: higher than at the start of this update, or this
    // update started higher than the previous one. Falling and standing
    // objects keep 0.3 (landings and small steps down stay as they were);
    // the object's own ground height is not changed.
    constexpr uint32_t kStratHeight = 0x1A4u;        // float: position y
    constexpr float kGroundDistance = 0.3f;          // the scripts' constant (the player's physics subroutine)
    constexpr float kGroundDistanceHalf = kGroundDistance * 0.5f;
    struct LastHeight
    {
        float height = 0.0f;        // the height when the object's update of `tick` started
        uint32_t tick = 0;
        bool startedHigher = false; // that update started higher than the one of the tick before
    };
    std::unordered_map<uint32_t, LastHeight> g_lastHeight;
    uint64_t g_groundLowered = 0;
    constexpr uint32_t kObjectProperty = 0x00185BA0u; // FUN_00185ba0(object, result*, -, property number)
    constexpr uint32_t kPropertyGroundHeight = 0x45u;
    PS2Runtime::RecompiledFunction g_originalObjectProperty = nullptr;

    float readFloat(uint8_t *rdram, uint32_t address)
    {
        const uint32_t bits = FAST_READ32(address);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    uint32_t floatBits(float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    }

    // Script waits (findings/35 s.12). The game's objects ("strats") run
    // scripts of threaded code; FUN_00193b00 updates one object each tick,
    // and its "wait N updates" instruction keeps N in the object at +0x280
    // (a halfword): while it is not 0 the update only counts it down and
    // the script does not run. The scripts were written for the levels' 30
    // updates a second, so at 60 every wait lasted half as long. Here the
    // count goes down every second tick at 60 fps (the frame counter at
    // game object + 0x64 tells odd from even), so a wait keeps its length
    // in seconds; the scripts themselves still run every tick.
    constexpr uint32_t kStratUpdate = 0x00193B00u;   // FUN_00193b00, one object's update
    constexpr uint32_t kStratWait = 0x280u;          // halfword: updates left to wait
    constexpr uint32_t kFrameCounter = kGameObject + 0x64u;
    PS2Runtime::RecompiledFunction g_originalStratUpdate = nullptr;
    uint64_t g_waitsStretched = 0;

    // The scripts' object property read (opcode 0x42, first table): a0 the
    // object, a1 where the value goes, a3 the property number.
    void objectProperty(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t object = GPR_U32(ctx, 4);
        const uint32_t result = GPR_U32(ctx, 5);
        const uint32_t property = GPR_U32(ctx, 7);
        g_originalObjectProperty(rdram, ctx, runtime);
        if (property != kPropertyGroundHeight || object == 0u || result == 0u)
            return;
        if (!g_sixtyMode || g_suspended || FAST_READ32(kBaseInterval) != 1u)
            return;
        const auto entry = g_lastHeight.find(object);
        if (entry == g_lastHeight.end() || entry->second.tick != FAST_READ32(kFrameCounter))
            return;                                   // not an object updated this tick
        const float height = readFloat(rdram, object + kStratHeight);
        const bool rising = entry->second.startedHigher || height > entry->second.height + 1.0e-4f;
        const float ground = readFloat(rdram, result);
        const float above = height - ground;
        if (!rising || above < kGroundDistanceHalf || above >= kGroundDistance)
            return;
        FAST_WRITE32(result, floatBits(ground - kGroundDistanceHalf));
        if (g_groundLowered++ < 4u)
            std::fprintf(stderr, "[60fps] object 0x%08X rising %.2f above the ground: ground distance 0.15 for its script (findings/35 s.14)\n",
                         object, above);
    }

    void stratUpdate(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t object = GPR_U32(ctx, 4);
        const bool stretch = g_sixtyMode && !g_suspended && (FAST_READ32(kFrameCounter) & 1u) != 0u &&
                             FAST_READ32(kBaseInterval) == 1u && object != 0u;
        const uint32_t waitBefore = stretch ? FAST_READ16(object + kStratWait) : 0u;

        // Leaving the ground at 60 fps (see above): note where the update
        // starts. The update does not always finish inside this call (the
        // script interpreter can continue from the EE scheduler), so the
        // property read below finds the object's entry by address and tick.
        const bool sixty = g_sixtyMode && !g_suspended && FAST_READ32(kBaseInterval) == 1u && object != 0u;
        if (sixty && g_originalObjectProperty)
        {
            const uint32_t tick = FAST_READ32(kFrameCounter);
            const float height = readFloat(rdram, object + kStratHeight);
            LastHeight &last = g_lastHeight[object];
            if (last.tick != tick)
            {
                last.startedHigher = last.tick + 1u == tick && height > last.height + 1.0e-4f;
                last.height = height;
                last.tick = tick;
            }
        }

        g_originalStratUpdate(rdram, ctx, runtime);

        // While waiting, the update only counted the wait down: undone on
        // odd ticks.
        if (waitBefore != 0u && FAST_READ16(object + kStratWait) == waitBefore - 1u)
        {
            FAST_WRITE16(object + kStratWait, waitBefore);
            ++g_waitsStretched;
        }
    }

    // The PC Settings menu (game thread, inside the pause script's native
    // call): from the next logic tick.
    PS2Runtime *g_runtime = nullptr;

    bool applySetting(const std::string &value)
    {
        if (!g_runtime || !g_original)
            return false;
        const bool on = !value.empty() && value != "0";
        g_optionOn.store(on, std::memory_order_relaxed);
        async_vu1::applyFrameRate(*g_runtime);
        std::fprintf(stderr, "[60fps] %s (PC Settings)\n", on ? "on" : "off: the game's own 30 fps");
        return true;
    }

    void apply(PS2Runtime &runtime)
    {
        const char *setting = std::getenv("BEN10_60FPS");
        const bool on = setting && *setting && std::strcmp(setting, "0") != 0;
        g_optionOn.store(on, std::memory_order_relaxed);
        g_runtime = &runtime;
        g_original = runtime.lookupFunction(kTickFunction);
        if (!g_original)
        {
            std::fprintf(stderr, "[60fps] logic tick function not found, option not installed\n");
            return;
        }
        if (const char *file = std::getenv("BEN10_60FPS_SWITCH"); file && *file)
            g_switchFile = file;
        if (const char *fallback = std::getenv("BEN10_60FPS_FALLBACK"); fallback && std::strcmp(fallback, "0") == 0)
        {
            g_fallback = false;
            std::fprintf(stderr, "[60fps] no fallback to 30 fps (BEN10_60FPS_FALLBACK=0, for tests: a slow PC runs in slow motion)\n");
        }
        runtime.replaceFunction(kTickFunction, &tickFunction);
        settings::registerApplier("BEN10_60FPS", &applySetting);
        g_originalStratUpdate = runtime.lookupFunction(kStratUpdate);
        if (g_originalStratUpdate)
            runtime.replaceFunction(kStratUpdate, &stratUpdate);
        else
            std::fprintf(stderr, "[60fps] object update function not found: script waits not stretched\n");
        g_originalObjectProperty = runtime.lookupFunction(kObjectProperty);
        if (g_originalObjectProperty)
            runtime.replaceFunction(kObjectProperty, &objectProperty);
        else
            std::fprintf(stderr, "[60fps] object property function not found: the jump may land at once (findings/35 s.14)\n");
        if (on)
            std::fprintf(stderr, "[60fps] on: the game flips every VBlank when it keeps up (BEN10_60FPS)\n");
    }
}

PS2_REGISTER_GAME_OVERRIDE("60 frames per second option", "SLUS_216.61", 0x00100008u, 0u, &ben10::frame_rate_60::apply);

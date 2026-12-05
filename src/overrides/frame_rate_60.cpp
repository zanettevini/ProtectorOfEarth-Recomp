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
//   so its speed stays the same. Without the variable nothing is
//   installed. Untested on gameplay timing: logic that counts frames
//   instead of using the time step would run twice as fast (findings/35
//   s.4).

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ben10::frame_rate_60
{
    constexpr uint32_t kTickFunction = 0x00143950u;    // FUN_00143950, one logic tick (name TBD)
    constexpr uint32_t kBaseInterval = 0x00268558u;    // frame state + 0x18
    constexpr uint32_t kGameObject = 0x00266C70u;      // the game object (FUN_00143660's s0)
    constexpr uint32_t kTimeStep = kGameObject + 0x68u; // float, seconds per logic tick

    PS2Runtime::RecompiledFunction g_original = nullptr;
    uint32_t g_reported = 0;

    void tickFunction(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // A mode with the 30 fps base (2) gets the 60 fps one; checked on
        // every tick, since FUN_0012e808 sets it again when a mode starts.
        const uint32_t base = FAST_READ32(kBaseInterval);
        if (base == 2u)
        {
            FAST_WRITE32(kBaseInterval, 1u);
            const float step = 1.0f / 60.0f;
            uint32_t bits;
            std::memcpy(&bits, &step, sizeof(bits));
            FAST_WRITE32(kTimeStep, bits);
            if (g_reported++ < 4u)
                std::fprintf(stderr, "[60fps] base flip interval 2 -> 1 VBlank, logic step 1/60 s (BEN10_60FPS)\n");
        }
        g_original(rdram, ctx, runtime);
    }

    void apply(PS2Runtime &runtime)
    {
        const char *setting = std::getenv("BEN10_60FPS");
        if (!setting || !*setting || std::strcmp(setting, "0") == 0)
            return;
        g_original = runtime.lookupFunction(kTickFunction);
        if (!g_original)
        {
            std::fprintf(stderr, "[60fps] logic tick function not found, option not installed\n");
            return;
        }
        runtime.replaceFunction(kTickFunction, &tickFunction);
        std::fprintf(stderr, "[60fps] installed: the game flips every VBlank when it keeps up (BEN10_60FPS)\n");
    }
}

PS2_REGISTER_GAME_OVERRIDE("60 frames per second option", "SLUS_216.61", 0x00100008u, 0u, &ben10::frame_rate_60::apply);

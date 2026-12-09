// widescreen.cpp: the game's own 16:9 mode, and the shape of the picture in the window (findings/36).
//
// WHAT IT IS FOR
//   The game has a complete widescreen mode of its own, written for a PS2
//   on a 16:9 TV that stretches the 640x448 picture: the 3D projection
//   widens its aspect by 4/3 (FUN_00118cf0), the 2D projection scales x by
//   3/4 (FUN_00118e40), the HUD panels, menus, dialogs and the movie
//   player have their own 16:9 paths. It is keyed by a flag in the game's
//   settings block (+4) that no code in the executable sets, so the mode
//   is never seen. With the flag on and the picture shown at 16:9 nothing
//   is stretched: the 3D sees more at the sides, the 2D keeps its shape.
//
// HOW IT HOOKS IN
//   - The settings flag: every function that reads it is wrapped and sets
//     it to the option's value first (kFlagReaders below).
//   - FUN_001cc2f8 is libscf's sceScfGetAspect (the name from its
//     structure, the same as the PS2SDK's: it calls GetOsdConfigParam and
//     returns bits 1-2 of the first word, the TV type: 0 4:3, 1 full,
//     2 16:9). With the option it returns 2, the console of a 16:9 TV, for
//     the scripts' ass_GetConsoleWidescreen (via FUN_00142e88).
//   - The window: PS2Runtime::setDisplayAspect (patch 0102). 16:9 with the
//     option, except while a 4:3 movie plays (4:3, pillarboxed); 4:3
//     without it, the shape a 4:3 TV gave the picture (the runtime used the
//     640x448 pixels' 10:7 before). BEN10_ASPECT=source keeps the 10:7.
//
// ORIGINAL BEHAVIOUR
//   BEN10_WIDESCREEN=1 turns the mode on; off by default (AGENTS.md s.6):
//   the game runs in its 4:3 mode, like a PS2 on a 4:3 TV.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace ben10::widescreen
{
    constexpr uint32_t kGetAspect = 0x001CC2F8u; // FUN_001cc2f8 = sceScfGetAspect
    constexpr uint32_t kAspectWide = 2u;         // the TV type for 16:9 (0 4:3, 1 full)

    // The game's settings (the object at the pointer in 0x00266D14, the game
    // object 0x00266C70 + 0xA4) keep a widescreen flag at +4 that the game's
    // C++ code reads in every place that draws for a 16:9 TV: the 3D
    // projection (FUN_00118cf0 widens the aspect by 4/3 and narrows the
    // field of view by 0.85), the 2D projection (FUN_00118e40 scales x by
    // 3/4), the HUD panels (ass_SetPanelScaleWideScreen ...), the dialogs
    // and the scripts (ass_GetSystemVar). No code in the executable sets it:
    // it arrives with the settings block, which is saved on the memory card
    // and loaded with it. The flag is set to the option's value (1 with
    // BEN10_WIDESCREEN, else 0) at the start of each of these functions,
    // before they read it, so a save written in one mode does not carry
    // the mode into the other (findings/36).
    constexpr uint32_t kSettingsPointer = 0x00266D14u;
    constexpr uint32_t kSettingsWidescreen = 0x4u;
    constexpr uint32_t kFlagReaders[] = {
        0x001060D0u, 0x00106170u, // 2D placement helpers (names TBD)
        0x00118CF0u, 0x00118E40u, // the 3D and 2D projections
        0x00128680u, 0x00128DC8u, 0x00128EC0u, 0x00129860u,
        0x0018F0B8u, 0x0018F150u, 0x001A3FF8u,
        0x001841C0u,              // ass_GetSystemVar (case 5)
        0x001799D0u, 0x00179AB0u, // ass_SetPanelScaleWideScreen, ass_SetPanelScaleNormWideScreen
        // Read through the game object's +0xA4 instead of 0x00266D14:
        0x0012CCD0u, 0x0012DB58u, 0x00150868u, 0x00192488u, 0x001A3CB0u,
        0x0017CDB0u,              // the movie player's aspect choice ("16:9 anamorphic movie @ 16:9 aspect")
    };
    constexpr size_t kReaderCount = sizeof(kFlagReaders) / sizeof(kFlagReaders[0]);
    PS2Runtime::RecompiledFunction g_originalReaders[kReaderCount] = {};
    uint64_t g_flagSet = 0;
    uint32_t g_flagValue = 0;

    void setFlag(uint8_t *rdram)
    {
        const uint32_t settings = FAST_READ32(kSettingsPointer);
        if (settings < 0x00100000u || settings >= 0x02000000u || (settings & 3u) != 0u)
            return; // no settings block yet
        if (FAST_READ32(settings + kSettingsWidescreen) != g_flagValue)
        {
            FAST_WRITE32(settings + kSettingsWidescreen, g_flagValue);
            if (g_flagSet++ < 2u)
                std::fprintf(stderr, "[widescreen] the game's widescreen flag set to %u (settings 0x%08X + 4)\n", g_flagValue, settings);
        }
    }

    // Movies (findings/36 s.3). FUN_0017cdb0 starts one: a2 bit 0 marks a
    // 16:9 anamorphic movie, which the game draws over the whole picture
    // for a 16:9 TV ("16:9 anamorphic movie @ 16:9 aspect"); any other
    // movie is 4:3 ("full screen movie") and is drawn over the whole
    // picture too, which a 16:9 TV stretches. While such a movie plays
    // (0x0021E058, the player's "playing" word, is 1: set by FUN_00118320,
    // cleared by its stop at 0x001184E4), the picture is shown at 4:3
    // (pillarboxed); everything else at 16:9.
    constexpr uint32_t kMovieStart = 0x0017CDB0u;
    constexpr uint32_t kMoviePlaying = 0x0021E058u;
    bool g_wide = false;
    bool g_movieAnamorphic = true;
    float g_shownAspect = 0.0f;
    bool g_sourceAspect = false;

    void showAspect(PS2Runtime *runtime, float aspect)
    {
        if (g_sourceAspect || aspect == g_shownAspect)
            return;
        g_shownAspect = aspect;
        runtime->setDisplayAspect(aspect);
    }

    void updateAspect(uint8_t *rdram, PS2Runtime *runtime)
    {
        if (!g_wide)
            return;
        const bool movie4x3 = FAST_READ32(kMoviePlaying) == 1u && !g_movieAnamorphic;
        showAspect(runtime, movie4x3 ? 4.0f / 3.0f : 16.0f / 9.0f);
    }

    template <size_t Index>
    void flagReader(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setFlag(rdram);
        if (kFlagReaders[Index] == kMovieStart)
        {
            g_movieAnamorphic = (GPR_U32(ctx, 6) & 1u) != 0u;
            if (g_wide)
                std::fprintf(stderr, "[widescreen] movie: %s\n", g_movieAnamorphic ? "16:9 anamorphic, shown at 16:9" : "4:3, shown at 4:3");
        }
        g_originalReaders[Index](rdram, ctx, runtime);
        updateAspect(rdram, runtime);
    }

    // The movie player's per-frame draw (FUN_00117b80): the aspect while a
    // movie plays.
    constexpr uint32_t kMovieDraw = 0x00117B80u;
    PS2Runtime::RecompiledFunction g_originalMovieDraw = nullptr;
    void movieDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        updateAspect(rdram, runtime);
        g_originalMovieDraw(rdram, ctx, runtime);
    }

    template <size_t... Index>
    void installReaders(PS2Runtime &runtime, std::index_sequence<Index...>)
    {
        ((g_originalReaders[Index] = runtime.lookupFunction(kFlagReaders[Index]),
          g_originalReaders[Index] ? (void)runtime.replaceFunction(kFlagReaders[Index], &flagReader<Index>)
                                   : (void)std::fprintf(stderr, "[widescreen] function 0x%08X not found\n", kFlagReaders[Index])),
         ...);
    }

    // sceScfGetAspect for a console set to a 16:9 TV.
    void getAspectWide(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        (void)runtime;
        SET_GPR_U32(ctx, 2, kAspectWide);
        ctx->pc = GPR_U32(ctx, 31); // return to the caller ($ra)
    }

    bool settingOn(const char *name)
    {
        const char *value = std::getenv(name);
        return value && *value && std::strcmp(value, "0") != 0;
    }

    void apply(PS2Runtime &runtime)
    {
        const char *aspect = std::getenv("BEN10_ASPECT");
        g_sourceAspect = aspect && std::strcmp(aspect, "source") == 0;
        g_wide = settingOn("BEN10_WIDESCREEN");
        g_flagValue = g_wide ? 1u : 0u;
        installReaders(runtime, std::make_index_sequence<kReaderCount>{});
        if (!g_wide)
        {
            if (!g_sourceAspect)
                runtime.setDisplayAspect(4.0f / 3.0f);
            return;
        }
        runtime.replaceFunction(kGetAspect, &getAspectWide);
        g_originalMovieDraw = runtime.lookupFunction(kMovieDraw);
        if (g_originalMovieDraw)
            runtime.replaceFunction(kMovieDraw, &movieDraw);
        if (!g_sourceAspect)
        {
            g_shownAspect = 16.0f / 9.0f;
            runtime.setDisplayAspect(g_shownAspect);
        }
        std::fprintf(stderr, "[widescreen] the console's TV type is 16:9 and the game's widescreen flag is on: the game's own 16:9 mode (BEN10_WIDESCREEN)\n");
    }
}

PS2_REGISTER_GAME_OVERRIDE("16:9 widescreen option", "SLUS_216.61", 0x00100008u, 0u, &ben10::widescreen::apply);

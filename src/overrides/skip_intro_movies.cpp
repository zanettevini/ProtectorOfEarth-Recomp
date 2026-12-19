// skip_intro_movies.cpp: an option to skip the five logo movies at boot (findings/63).
//
// WHAT IT IS FOR
//   At every start the game plays five Bink movies before its title screen:
//   the rating screen, the legal text and three logo animations (ESRB.BIK,
//   Legal.BIK, CN.BIK, D3.BIK, HVSIntro.BIK; findings/25 s.4). Each can be
//   skipped with a button, one by one. BEN10_SKIP_INTRO=1 (skip_intro in
//   ben10_poe.ini, "Skip intro videos" in the launcher) skips them all; off
//   by default (the original's behaviour, AGENTS.md s.6). The story movies
//   still play.
//
// HOW IT HOOKS IN
//   The movie player's Play (CBinkPlayer::Play, FUN_00118508; called from
//   the script function FUN_0017cdb0) takes the movie's name in $a0
//   (without ".BIK": Play formats the file name from it with the format
//   string at 0x002395F0; $a1 is a word it keeps at 0x0021E070) and
//   returns 0 at once, without playing, when the player is not ready
//   (its "ready" flag at 0x0021E058 is not 1; findings/25 s.3). The game
//   then goes straight on: that is how every movie was skipped before the
//   player worked (findings/25 s.1). The override replaces Play: for one of
//   the five intro files it returns the same 0 without calling it; any other
//   movie goes to the generated function unchanged.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace ben10::skip_intro
{
    constexpr uint32_t kPlay = 0x00118508u; // FUN_00118508, CBinkPlayer::Play(name in $a0, a flag word in $a1)

    PS2Runtime::RecompiledFunction g_original = nullptr;

    // The movie's name ($a0), lower case, without a folder.
    std::string movieName(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address)
    {
        // READ8: the runtime's guest memory read (address mask, bounds).
        std::string name;
        if (address == 0u)
            return name;
        for (uint32_t i = 0; i < 64u; ++i)
        {
            const char c = static_cast<char>(READ8(address + i));
            if (c == '\0')
                break;
            name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
        const size_t slash = name.find_last_of("/\\:");
        return slash == std::string::npos ? name : name.substr(slash + 1);
    }

    // The name with or without its ".bik" (the caller passes it without;
    // Play adds the extension when it looks the file up).
    bool isIntroMovie(std::string name)
    {
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".bik") == 0)
            name.resize(name.size() - 4);
        static const char *const kIntro[] = {"esrb", "legal", "cn", "d3", "hvsintro"};
        for (const char *intro : kIntro)
            if (name == intro)
                return true;
        return false;
    }

    void play(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Only a call entered at its start; one the scheduler resumes in
        // the middle is already playing.
        const bool atStart = ctx->pc == kPlay || ctx->pc == 0u;
        if (atStart)
        {
            const std::string name = movieName(rdram, ctx, runtime, GPR_U32(ctx, 4));
            if (std::getenv("BEN10_SKIP_INTRO_TRACE"))
                std::fprintf(stderr, "[skip-intro] Play(\"%s\")\n", name.c_str());
            if (isIntroMovie(name))
            {
                std::fprintf(stderr, "[skip-intro] %s skipped\n", name.c_str());
                setReturnS32(ctx, 0);       // Play's "not played" (the not-ready path)
                ctx->pc = GPR_U32(ctx, 31); // back to the caller ($ra)
                return;
            }
        }
        g_original(rdram, ctx, runtime);
    }

    void apply(PS2Runtime &runtime)
    {
        const char *value = std::getenv("BEN10_SKIP_INTRO");
        if (!value || std::strcmp(value, "1") != 0)
            return;
        g_original = runtime.lookupFunction(kPlay);
        if (!g_original)
        {
            std::fprintf(stderr, "[skip-intro] movie player not found, the intro movies play\n");
            return;
        }
        runtime.replaceFunction(kPlay, &play);
        std::fprintf(stderr, "[skip-intro] the five intro movies are skipped (BEN10_SKIP_INTRO=1)\n");
    }
}

PS2_REGISTER_GAME_OVERRIDE("Skip the intro movies (BEN10_SKIP_INTRO)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::skip_intro::apply);

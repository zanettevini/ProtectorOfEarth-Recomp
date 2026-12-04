// gs_texture_rules.cpp: switches the CPU GS's texture rules for comparison with paraLLEl-GS (BEN10_GS_TEX_RULES, findings/30 s.8).
//
// Why
//   In the 3D levels the CPU GS and paraLLEl-GS (the GS on the GPU) differ
//   in 12-17% of the displayed pixels, paraLLEl-GS mostly one step darker
//   over textured surfaces (findings/30 s.7b). Two texture rules are the
//   suspects, and only a real GPU's sampler can tell which matters, so the
//   CPU GS can switch to paraLLEl-GS's version of each (PS2Recomp patch
//   0095, GSCpuBackend::TextureRules) and the mirror (BEN10_GS_GPU=mirror)
//   measures the difference with and without it, in one build.
//
// What this file does
//   At startup it reads BEN10_GS_TEX_RULES, a comma-separated list:
//     sixteenths  texture coordinates in sixteenths of a texel, bilinear
//                 weights in sixteenths, results rounded half to even
//     mipmaps     TEX1's level of detail chooses the filter and the mip
//                 level (MIPTBP1/2) for S/T/Q textures
//     all         both
//   and sets the rules for every CPU GS backend (the band threads of
//   gs_async_backend.cpp included). Without the variable the CPU GS keeps
//   its own rules (the game's default look). It is a measuring switch, not
//   a setting: which rule is right is still open (findings/30).

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"
#include "runtime/gs/gs_cpu_backend.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace ben10::gs_texture_rules
{
    void apply(PS2Runtime &)
    {
        const char *list = std::getenv("BEN10_GS_TEX_RULES");
        if (!list || !*list)
            return;
        const std::string text = list;
        GSCpuBackend::TextureRules rules;
        const bool all = text.find("all") != std::string::npos;
        rules.sixteenths = all || text.find("sixteenths") != std::string::npos;
        rules.mipmaps = all || text.find("mipmaps") != std::string::npos;
        GSCpuBackend::SetTextureRules(rules);
        std::fprintf(stderr, "[gs-tex] CPU GS texture rules (BEN10_GS_TEX_RULES): sixteenths %s, mipmaps %s\n",
                     rules.sixteenths ? "on" : "off", rules.mipmaps ? "on" : "off");
    }
}

PS2_REGISTER_GAME_OVERRIDE("CPU GS texture rules (BEN10_GS_TEX_RULES)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::gs_texture_rules::apply);

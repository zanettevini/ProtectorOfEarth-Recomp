// gs_texture_rules.cpp: turns on paraLLEl-GS's texture rules in the CPU GS (mipmaps, sixteenths), with BEN10_GS_TEX_RULES to choose (findings/30 s.8-9).
//
// Why
//   The CPU GS of PS2Recomp sampled every texture at its full size (no mip
//   levels) and filtered with full float precision. paraLLEl-GS (the GS on
//   the GPU, whose rules its author matched against the GS) uses TEX1's
//   level of detail with the MIPTBP levels, and coordinates and bilinear
//   weights in sixteenths of a texel. With the mirror on a real GPU
//   (findings/30 s.9) the first level's pictures went from 10-15% of the
//   pixels differing to 0.5-1.7% with both rules, and the boot and menu
//   screens to 0%. PS2Recomp patch 0095 has the rules behind a switch,
//   off by default; the port turns both on.
//
// What this file does
//   At startup it sets GSCpuBackend::TextureRules for every CPU GS backend
//   (the band threads of gs_async_backend.cpp included): both rules on,
//   unless BEN10_GS_TEX_RULES says otherwise, a comma-separated list:
//     none        the CPU GS's own rules (level 0 only, float bilinear)
//     sixteenths  coordinates and bilinear weights in sixteenths, halves
//                 rounded to even
//     mipmaps     TEX1's level of detail chooses the filter and the mip
//                 level (MIPTBP1/2) for S/T/Q textures
//     all         both (the default)
//   The log says which rules are on.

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
        GSCpuBackend::TextureRules rules;
        rules.sixteenths = true; // the default: both (findings/30 s.9)
        rules.mipmaps = true;
        const char *list = std::getenv("BEN10_GS_TEX_RULES");
        if (list && *list)
        {
            const std::string text = list;
            const bool all = text.find("all") != std::string::npos;
            rules.sixteenths = all || text.find("sixteenths") != std::string::npos;
            rules.mipmaps = all || text.find("mipmaps") != std::string::npos;
        }
        GSCpuBackend::SetTextureRules(rules);
        std::fprintf(stderr, "[gs-tex] CPU GS texture rules: sixteenths %s, mipmaps %s%s\n",
                     rules.sixteenths ? "on" : "off", rules.mipmaps ? "on" : "off",
                     (list && *list) ? " (BEN10_GS_TEX_RULES)" : " (default)");
    }
}

PS2_REGISTER_GAME_OVERRIDE("CPU GS texture rules: mipmaps and sixteenths (BEN10_GS_TEX_RULES)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::gs_texture_rules::apply);

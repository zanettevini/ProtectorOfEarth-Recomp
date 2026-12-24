// vu1_native_install.cpp: turns on the translated VU1 code (vu1_native.h) when the game starts.
//
// A game override: before the game runs, the VU units hand their programs
// to the port's own VU model (vu/core/vu_core_runner.h, findings/21 s.35),
// and Core::setNativeResolver gets ben10::vu1_native::resolve, so every VU1
// program run uses the translated function of each pair whose address and
// 64 bits match the generated tables, and the model's own per-pair step for
// the rest (findings/21). BEN10_VU1_NATIVE=0 leaves everything to PS2Recomp's
// interpreter (comparisons). The VU0 unit gets ben10::vu1_native::resolveVu0
// the same way, for the pairs that also decode the same on VU0 (findings/21
// s.19); BEN10_VU0_NATIVE=0 leaves VU0 to the interpreter. Translated blocks
// (straight-line runs of pairs, findings/21 s.24) are on unless
// BEN10_VU1_BLOCKS=0.

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "vu/vu0_programs.h"
#include "vu/vu1_native.h"
#include "vu/core/vu_core_runner.h"

#include <cstdio>
#include <cstdlib>

namespace ben10::vu1_native_install
{
    void apply(PS2Runtime &)
    {
        if (const char *v = std::getenv("BEN10_VU1_NATIVE"); v != nullptr && v[0] == '0')
        {
            std::fprintf(stderr, "[vu1] BEN10_VU1_NATIVE=0: VU1 and VU0 programs run in PS2Recomp's interpreter\n");
            return;
        }
        // Translated blocks (findings/21 s.24): on unless BEN10_VU1_BLOCKS=0.
        if (const char *b = std::getenv("BEN10_VU1_BLOCKS"); b != nullptr && b[0] == '0')
        {
            ben10::vu1_native::setBlocksEnabled(false);
            std::fprintf(stderr, "[vu1] BEN10_VU1_BLOCKS=0: translated pairs run one by one\n");
        }
        else
            std::fprintf(stderr, "[vu1] translated blocks on: %zu (BEN10_VU1_BLOCKS=0 turns them off)\n",
                         ben10::vu1_native::blockCount());
        ben10::vu::Core::setNativeResolver(&ben10::vu1_native::resolve);
        ben10::vu::installRunner(true, false);
        std::fprintf(stderr, "[vu1] VU1 programs run on the port's own VU model (src/vu/core)\n");
        std::fprintf(stderr, "[vu1] translated VU1 code on: %zu pairs (BEN10_VU1_NATIVE=0 turns it off)\n",
                     ben10::vu1_native::pairCount());
        // The VU0 microprograms (the skinning, findings/21 s.19) are in the
        // same .vutext tables; pairs that decode the same on VU0 run on the
        // VU0 instance too.
        if (const char *v0 = std::getenv("BEN10_VU0_NATIVE"); v0 != nullptr && v0[0] == '0')
        {
            std::fprintf(stderr, "[vu0] BEN10_VU0_NATIVE=0: VU0 microprograms run in PS2Recomp's interpreter\n");
            return;
        }
        ben10::vu::Core::setNativeResolverVu0(&ben10::vu1_native::resolveVu0);
        ben10::vu::installRunner(false, true);
        std::fprintf(stderr, "[vu0] VU0 microprograms run on the port's own VU model (src/vu/core)\n");
        std::fprintf(stderr, "[vu0] translated VU0 code on: %zu pairs (BEN10_VU0_NATIVE=0 turns it off)\n",
                     ben10::vu1_native::vu0PairCount());
        // Whole programs on the EE's registers (findings/71): they come from
        // blocks, so BEN10_VU1_BLOCKS=0 leaves them out too.
        const char *b0 = std::getenv("BEN10_VU1_BLOCKS");
        const char *p0 = std::getenv("BEN10_VU0_PROGRAMS");
        if ((b0 == nullptr || b0[0] != '0') && (p0 == nullptr || p0[0] != '0'))
        {
            ben10::vu::setVu0ProgramFinder(&ben10::vu1_native::findVu0Program);
            std::fprintf(stderr, "[vu0] %zu whole VU0 programs run on the EE's registers with fast VU math (BEN10_VU0_PROGRAMS=0 turns it off)\n",
                         ben10::vu1_native::kVu0ProgramCount);
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("Translated VU1 code", "SLUS_216.61", 0x00100008u, 0u, &ben10::vu1_native_install::apply);

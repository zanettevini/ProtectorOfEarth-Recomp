// memory_card_modules.cpp: the memory card's IOP modules are not loaded (findings/40).
//
// WHAT IT IS FOR
//   The game loads MCMAN.IRX and MCSERV.IRX, the IOP side of the memory
//   card, and PS2Recomp's IOP interpreter ran them. The EE side never uses
//   them: the game's whole memory-card library (sceMcInit 0x001C2088 and
//   the rest) is the port's own (src/saves/memory_card_native.cpp,
//   findings/78; PS2Recomp's handlers with BEN10_NATIVE_SAVES=0), and keeps
//   each card as a folder on the PC (findings/18 s.3). Nothing
//   else imports their exports (tools/analyzer/irx_imports.py: MCSERV
//   imports MCMAN; MCMAN, PADMAN and MTAPMAN import SIO2MAN).
//
// WHAT IT DOES
//   Registers both as native modules (PS2Recomp patch 0092): the game's
//   load calls succeed with a module ID, but the IRXs are neither loaded
//   nor run.
//
// OPTIONS (environment)
//   BEN10_NATIVE_MCSERV=0   the two IRXs are loaded and run as before

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "ps2x/iop/iop_native_imports.h"

#include <cstdio>
#include <cstdlib>

namespace ben10::memory_card_modules
{
    namespace
    {
        void apply(PS2Runtime &)
        {
            if (const char *off = std::getenv("BEN10_NATIVE_MCSERV"); off && off[0] == '0')
            {
                std::fprintf(stderr, "[iop-native] MCSERV.IRX and MCMAN.IRX are loaded (BEN10_NATIVE_MCSERV=0)\n");
                return;
            }
            ps2x::iop::registerNativeModule("MCSERV.IRX");
            ps2x::iop::registerNativeModule("MCMAN.IRX");
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("Memory card IRXs not loaded (BEN10_NATIVE_MCSERV)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::memory_card_modules::apply);

// iop_module_unload.cpp: the game's "stop IOP module" and "unload IOP module" calls, done by the runtime.
//
// WHAT IT IS FOR
//   After the last intro movie, the movie player's shutdown (0x001B2AF8)
//   stops and unloads its IOP module: 0x001C9F88 (the SDK's
//   sceSifStopModule(id, arg_len, args, &result), loader function 7) and
//   0x001CA190 (sceSifUnloadModule(id), loader function 8). Both first
//   bind the module loader's RPC server (0x001C9BF0, SID 0x80000006). That
//   server is in the IOP ROM and is never published here: the runtime
//   loads modules itself (the two load entry points are bound in
//   ben10_poe.toml). So the bind loop spun forever and the game never left
//   the last intro movie (findings/25 s.8).
//
// WHAT IT DOES
//   Stop: PS2Runtime::stopIopModule, which ends the module's threads,
//   removes its RPC servers and its export entries, and forgets it. The
//   module's result goes to *result when the pointer is not 0; the return
//   value is 0, or -1 for an unknown id.
//   Unload: the module is already gone after the stop (the runtime does
//   both in one step); returns the id, as the loader does on success, or
//   stops it first if the game unloads without a stop. The caller ignores
//   both results.
//
// HOW IT HOOKS IN
//   PS2Runtime::replaceFunction on both entry points. Neither runs any
//   game code, so the loader's bind never happens.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <cstdint>
#include <cstdio>

namespace ben10::iop_module_unload
{
    constexpr uint32_t kStopModule = 0x001C9F88u;   // sceSifStopModule
    constexpr uint32_t kUnloadModule = 0x001CA190u; // sceSifUnloadModule

    void returnTo(R5900Context *ctx, int32_t value)
    {
        SET_GPR_S32(ctx, 2, value);
        ctx->pc = GPR_U32(ctx, 31);
    }

    void stopModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const int32_t id = static_cast<int32_t>(GPR_U32(ctx, 4));
        const uint32_t resultAddress = GPR_U32(ctx, 7);
        int32_t result = 0;
        const bool stopped = runtime->stopIopModule(id, &result);
        if (resultAddress != 0u)
            WRITE32(resultAddress, static_cast<uint32_t>(stopped ? result : -1));
        std::fprintf(stderr, "[iop-module] stop id=%d -> %s\n", id, stopped ? "stopped" : "unknown id");
        returnTo(ctx, stopped ? 0 : -1);
    }

    void unloadModule(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        const int32_t id = static_cast<int32_t>(GPR_U32(ctx, 4));
        // Stopped already in the usual order; a module still loaded is
        // stopped here (the runtime has no separate unload).
        const bool stoppedHere = runtime->stopIopModule(id, nullptr);
        std::fprintf(stderr, "[iop-module] unload id=%d%s\n", id, stoppedHere ? " (stopped now)" : "");
        returnTo(ctx, id);
    }

    void apply(PS2Runtime &runtime)
    {
        runtime.replaceFunction(kStopModule, &stopModule);
        runtime.replaceFunction(kUnloadModule, &unloadModule);
        std::fprintf(stderr, "[iop-module] module stop and unload done by the runtime\n");
    }
}

PS2_REGISTER_GAME_OVERRIDE("IOP module stop and unload", "SLUS_216.61", 0x00100008u, 0u, &ben10::iop_module_unload::apply);

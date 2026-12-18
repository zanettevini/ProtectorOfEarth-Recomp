// call_trace.cpp: optional log of calls to chosen game functions.
//
// Why
//   Finding why the game takes a path (for example why it skips its Bink
//   movies, findings/25) often comes down to "what did this function get and
//   return". This prints it without a debugger.
//
// What this file does
//   Only when BEN10_TRACE_CALLS is set, to a comma-separated list of up to 8
//   function addresses (hex, e.g. "0x1B2730,0x1C9AD8"): each of those
//   recompiled functions is wrapped. The wrapper prints the arguments
//   ($a0-$a3) and the return address, calls the original unchanged, then
//   prints the return value ($v0):
//     [call] 0x001B2730(a0=0x4 a1=0x1 a2=0x... a3=0x12 f12=0 f13=0) ra=0x001183F0 -> 0x0
//   Without the variable nothing is installed.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

namespace ben10::call_trace
{
    namespace
    {
        constexpr int kSlots = 8;
        std::array<uint32_t, kSlots> g_address{};
        std::array<PS2Runtime::RecompiledFunction, kSlots> g_original{};

        template <int Slot>
        void traced(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t a0 = getRegU32(ctx, 4), a1 = getRegU32(ctx, 5);
            const uint32_t a2 = getRegU32(ctx, 6), a3 = getRegU32(ctx, 7);
            const uint32_t ra = getRegU32(ctx, 31);
            // $f12 and $f13: the first float arguments (MIPS EABI).
            const float f12 = ctx->f[12], f13 = ctx->f[13];
            g_original[Slot](rdram, ctx, runtime);
            std::fprintf(stderr, "[call] 0x%08X(a0=0x%X a1=0x%X a2=0x%X a3=0x%X f12=%g f13=%g) ra=0x%08X -> 0x%X\n",
                         g_address[Slot], a0, a1, a2, a3, f12, f13, ra, getRegU32(ctx, 2));
        }

        template <int... Slots>
        constexpr std::array<PS2Runtime::RecompiledFunction, kSlots> makeWrappers(std::integer_sequence<int, Slots...>)
        {
            return {&traced<Slots>...};
        }

        void apply(PS2Runtime &runtime)
        {
            const char *list = std::getenv("BEN10_TRACE_CALLS");
            if (!list || !*list)
                return;
            static const auto wrappers = makeWrappers(std::make_integer_sequence<int, kSlots>{});
            std::string text(list);
            int slot = 0;
            size_t start = 0;
            while (start <= text.size() && slot < kSlots)
            {
                const size_t end = text.find(',', start);
                const std::string item = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
                start = end == std::string::npos ? text.size() + 1 : end + 1;
                if (item.empty())
                    continue;
                const uint32_t address = static_cast<uint32_t>(std::strtoul(item.c_str(), nullptr, 16));
                const PS2Runtime::RecompiledFunction original = runtime.lookupFunction(address);
                if (!original)
                {
                    std::fprintf(stderr, "[call] no function at 0x%08X\n", address);
                    continue;
                }
                g_address[slot] = address;
                g_original[slot] = original;
                runtime.replaceFunction(address, wrappers[slot]);
                std::fprintf(stderr, "[call] tracing 0x%08X\n", address);
                ++slot;
            }
        }
    }
}

// (The registration macro names its objects after __LINE__: in a unity
// batch two files may not register on the same line.)

PS2_REGISTER_GAME_OVERRIDE("Call trace (BEN10_TRACE_CALLS)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::call_trace::apply);

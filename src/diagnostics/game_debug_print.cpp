// game_debug_print.cpp: optional output of the game's own debug messages.
//
// Why
//   The game's code still calls a printf-like debug function with messages
//   such as "CBinkPlayer::Play(%s)" or "File not found %s", but in the
//   shipped executable that function is empty: FUN_00205600 only saves its
//   variable arguments to the stack and returns. Those messages say what the
//   game is doing (findings/25), so the port can print them.
//
// What this file does
//   Only when BEN10_GAME_PRINT is set: it replaces FUN_00205600 with a native
//   function that formats the message and writes it to stderr as
//   "[game] ...". Arguments follow the EE's n32 convention: the format in
//   $a0, the next values in $a1-$a3 and $t0-$t3 (registers 5-11). Supported
//   conversions: %d %i %u %x %X %c %s %p %% (with flags/width ignored);
//   floating-point ones print "<float>" (their values travel in FPU
//   registers). Strings are read through the runtime's accessors, at most
//   256 bytes. Without the variable nothing is installed.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace ben10::game_debug_print
{
    namespace
    {
        constexpr uint32_t kDebugPrint = 0x00205600u; // empty varargs function

        std::string guestString(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address)
        {
            std::string text;
            if (address == 0u)
                return "(null)";
            for (uint32_t i = 0; i < 256u; ++i)
            {
                const char c = static_cast<char>(READ8(address + i));
                if (c == '\0')
                    break;
                text.push_back(c);
            }
            return text;
        }

        void nativePrint(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            const std::string format = guestString(rdram, ctx, runtime, getRegU32(ctx, 4));
            std::string out;
            int nextArg = 5; // $a1
            auto arg = [&]() -> uint32_t { return nextArg <= 11 ? getRegU32(ctx, nextArg++) : 0u; };
            for (size_t i = 0; i < format.size(); ++i)
            {
                if (format[i] != '%')
                {
                    out.push_back(format[i]);
                    continue;
                }
                size_t j = i + 1;
                while (j < format.size() && std::string("-+ #0123456789.lhz").find(format[j]) != std::string::npos)
                    ++j;
                if (j >= format.size())
                    break;
                char buffer[32];
                switch (format[j])
                {
                case '%': out.push_back('%'); break;
                case 'd':
                case 'i': std::snprintf(buffer, sizeof(buffer), "%d", static_cast<int32_t>(arg())); out += buffer; break;
                case 'u': std::snprintf(buffer, sizeof(buffer), "%u", arg()); out += buffer; break;
                case 'x': std::snprintf(buffer, sizeof(buffer), "%x", arg()); out += buffer; break;
                case 'X': std::snprintf(buffer, sizeof(buffer), "%X", arg()); out += buffer; break;
                case 'p': std::snprintf(buffer, sizeof(buffer), "0x%08X", arg()); out += buffer; break;
                case 'c': out.push_back(static_cast<char>(arg())); break;
                case 's': out += guestString(rdram, ctx, runtime, arg()); break;
                case 'f':
                case 'g':
                case 'e': out += "<float>"; break;
                default: out.append(format, i, j - i + 1); break;
                }
                i = j;
            }
            while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
                out.pop_back();
            std::fprintf(stderr, "[game] %s\n", out.c_str());
        }

        void apply(PS2Runtime &runtime)
        {
            if (!std::getenv("BEN10_GAME_PRINT"))
                return;
            runtime.replaceFunction(kDebugPrint, &nativePrint);
            std::fprintf(stderr, "[game] debug messages on (BEN10_GAME_PRINT)\n");
        }
    }
}

// (The registration macro names its objects after __LINE__: in a unity
// batch two files may not register on the same line, hence this note.)
PS2_REGISTER_GAME_OVERRIDE("Game debug messages (BEN10_GAME_PRINT)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::game_debug_print::apply);

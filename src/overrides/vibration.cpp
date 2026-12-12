// vibration.cpp: the game's controller vibration on the host gamepads (findings/39).
//
// WHAT IT IS FOR
//   The DualShock 2 has two motors: a small one, on or off, and a large one
//   with 256 strengths. The game drives them through libpad:
//     scePadSetActAlign (0x001C1DA0)  six bytes: which motor each byte of
//                                     the next calls drives (0 small,
//                                     1 large, 0xFF none), PADMAN command 0x08
//     scePadSetActDirect (0x001C1CD8) six bytes: the motor values, in that
//                                     order (findings/15 s.11)
//   Both were bound to PS2Recomp's pad stubs (ben10_poe.toml), which answer
//   "done" and drop the values: no vibration.
//
// WHAT IT DOES
//   Replaces both functions. SetActAlign keeps the alignment per player;
//   SetActDirect turns the values into the host gamepad's rumble through
//   PS2Recomp's SDL3 host (ps2HostRumble, patch 0106): the large motor to
//   SDL's low-frequency motor at value / 255, the small one to the
//   high-frequency motor, full while its byte is not 0. Each port and
//   multitap slot drives the gamepad of the player there
//   (src/input/players.cpp: up to four). A motor keeps running until the game changes its
//   value, as on the PS2: the rumble is sent when the values change and
//   sent again every second while a motor runs (each time for two
//   seconds), so it also stops by itself within two seconds if the game
//   ever stops sending.
//
// OPTIONS (environment)
//   BEN10_VIBRATION=0        no vibration (settings file: vibration = 0);
//                            the PC Settings menu switches it while the
//                            game runs (findings/41): the replacements stay
//                            installed and only the rumble is left out
//   BEN10_TRACE_VIBRATION=1  logs every call ([vibration] lines)
//
// Both replacements return 1, as the stubs did (libpad: the command was
// sent).

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"
#include "runtime/ps2_memory.h"
#include "input/players.h"
#include "settings/live_settings.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace ben10::vibration
{
    namespace
    {
        constexpr uint32_t kSetActDirect = 0x001C1CD8u; // scePadSetActDirect (findings/15 s.11)
        constexpr uint32_t kSetActAlign = 0x001C1DA0u;  // scePadSetActAlign
        constexpr uint8_t kNoMotor = 0xFFu;
        constexpr uint32_t kRumbleMs = 2000;              // each send lasts this long...
        constexpr auto kResend = std::chrono::seconds(1); // ...and is renewed this often while running

        struct Motors
        {
            std::array<uint8_t, 6> align = {kNoMotor, kNoMotor, kNoMotor, kNoMotor, kNoMotor, kNoMotor};
            uint8_t small = 0;  // small motor: 0 off, else on
            uint8_t large = 0;  // large motor: 0-255
            bool sent = false;  // the host has these values
            std::chrono::steady_clock::time_point lastSend{};
        };

        std::mutex g_lock;
        std::array<Motors, input::kMaxPlayers> g_players; // per player
        bool g_trace = false;
        std::atomic<bool> g_enabled{true}; // BEN10_VIBRATION, or the menu

        // Six bytes of guest memory at `address` (the runtime's accessor,
        // which masks the address); false when it is not readable.
        bool readSix(uint8_t *rdram, uint32_t address, std::array<uint8_t, 6> &out)
        {
            for (uint32_t i = 0; i < 6; ++i)
            {
                const uint8_t *byte = getConstMemPtr(rdram, address + i);
                if (!byte)
                    return false;
                out[i] = *byte;
            }
            return true;
        }

        // Called with g_lock held.
        void send(int player, Motors &state, bool force)
        {
            const auto now = std::chrono::steady_clock::now();
            const bool running = state.small != 0 || state.large != 0;
            if (!force && state.sent && !(running && now - state.lastSend >= kResend))
                return;
            if (!input::connected(player))
                return;
            const bool on = g_enabled.load(std::memory_order_relaxed);
            const float low = on ? static_cast<float>(state.large) / 255.0f : 0.0f; // the large motor
            const float high = on && state.small != 0 ? 1.0f : 0.0f;               // the small motor
            input::rumble(player, low, high, running && on ? kRumbleMs : 0u);
            state.sent = true;
            state.lastSend = now;
        }

        void setActAlign(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            const int player = input::playerAt(static_cast<int>(getRegU32(ctx, 4)), static_cast<int>(getRegU32(ctx, 5)));
            std::array<uint8_t, 6> align{};
            if (player >= 0 && readSix(rdram, getRegU32(ctx, 6), align))
            {
                std::lock_guard<std::mutex> lock(g_lock);
                g_players[size_t(player)].align = align;
                if (g_trace)
                    std::fprintf(stderr, "[vibration] player %d align %02X %02X %02X %02X %02X %02X\n", player + 1, align[0],
                                 align[1], align[2], align[3], align[4], align[5]);
            }
            setReturnS32(ctx, 1);
        }

        void setActDirect(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            // Back to $ra, also when the scheduler resumed the call (findings/48 s.5).
            ctx->pc = getRegU32(ctx, 31);
            const int player = input::playerAt(static_cast<int>(getRegU32(ctx, 4)), static_cast<int>(getRegU32(ctx, 5)));
            std::array<uint8_t, 6> data{};
            if (player >= 0 && readSix(rdram, getRegU32(ctx, 6), data))
            {
                std::lock_guard<std::mutex> lock(g_lock);
                Motors &state = g_players[size_t(player)];
                uint8_t small = 0;
                uint8_t large = 0;
                for (size_t i = 0; i < data.size(); ++i)
                {
                    if (state.align[i] == 0)
                        small = data[i];
                    else if (state.align[i] == 1)
                        large = data[i];
                }
                const bool changed = small != state.small || large != state.large;
                if (g_trace && changed)
                    std::fprintf(stderr, "[vibration] player %d small %u large %u\n", player + 1, unsigned(small),
                                 unsigned(large));
                state.small = small;
                state.large = large;
                send(player, state, changed);
            }
            setReturnS32(ctx, 1);
        }

        // The PC Settings menu (window thread): on or off from now; turning
        // it off stops the motors at once.
        bool applySetting(const std::string &value)
        {
            const bool on = !(value.size() > 0 && value[0] == '0');
            g_enabled.store(on, std::memory_order_relaxed);
            std::lock_guard<std::mutex> lock(g_lock);
            for (int player = 0; player < input::kMaxPlayers; ++player)
                send(player, g_players[size_t(player)], true);
            return true;
        }

        void apply(PS2Runtime &runtime)
        {
            if (const char *off = std::getenv("BEN10_VIBRATION"); off && off[0] == '0')
            {
                g_enabled.store(false, std::memory_order_relaxed);
                std::fprintf(stderr, "[vibration] off (BEN10_VIBRATION=0)\n");
            }
            settings::registerApplier("BEN10_VIBRATION", &applySetting);
            g_trace = std::getenv("BEN10_TRACE_VIBRATION") != nullptr;
            if (!runtime.lookupFunction(kSetActDirect) || !runtime.lookupFunction(kSetActAlign))
            {
                std::fprintf(stderr, "[vibration] libpad's actuator functions not found: no vibration\n");
                return;
            }
            runtime.replaceFunction(kSetActAlign, &setActAlign);
            runtime.replaceFunction(kSetActDirect, &setActDirect);
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("Controller vibration (BEN10_VIBRATION)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::vibration::apply);

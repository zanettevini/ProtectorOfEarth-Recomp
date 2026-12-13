// players.cpp: the players' controllers, up to four (see players.h, findings/40).
//
// The button and key mapping is PS2Recomp's (ps2_pad.cpp, patches 0011,
// 0017): the same keys and gamepad buttons as before this file existed.
//   Gamepad (SDL's names): D-pad = D-pad, A/B/X/Y = cross/circle/square/
//   triangle, LB/RB = L1/R1, LT/RT = L2/R2 (past 10%), Start/Back =
//   START/SELECT, stick clicks = L3/R3, sticks = sticks.
//   Keyboard (player 1 only): arrows = D-pad, WASD = left stick (full
//   tilt), X or Space = cross, C or Esc = circle, Z or numpad 0 = square,
//   V or numpad 1 = triangle, Q/E = L1/R1, left/right Shift = L2/R2,
//   Enter = START, Tab = SELECT.
//
// Which gamepad each player uses can change while the game runs (the PC
// Settings screen, findings/41, 44: the applier below). The screen itself
// reads player 1's controller through read().

#include "input/players.h"

#include "ps2_host_backend.h" // IsKeyDown, IsGamepadButtonDown, ps2HostRumble (SDL3 host)
#include "settings/live_settings.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace ben10::input
{
    namespace
    {
        // PS2 buttons in the frame's 16-bit word (active-low).
        constexpr uint16_t kSelect = 0x0001u, kL3 = 0x0002u, kR3 = 0x0004u, kStart = 0x0008u;
        constexpr uint16_t kUp = 0x0010u, kRight = 0x0020u, kDown = 0x0040u, kLeft = 0x0080u;
        constexpr uint16_t kL2 = 0x0100u, kR2 = 0x0200u, kL1 = 0x0400u, kR1 = 0x0800u;
        constexpr uint16_t kTriangle = 0x1000u, kCircle = 0x2000u, kCross = 0x4000u, kSquare = 0x8000u;

        struct Options
        {
            int players = 1;
            std::array<int, kMaxPlayers> gamepad = {0, 1, 2, 3};
        };

        // Each player's gamepad as the menu last set it (-1: the start's
        // value, Options::gamepad). Read by the pad threads, written by the
        // window thread.
        std::array<std::atomic<int>, kMaxPlayers> g_gamepadChoice = {-1, -1, -1, -1};

        // The player count as the menu last set it (-1: the start's value,
        // Options::players). "Second Player" (BEN10_PLAYER2) sets it.
        std::atomic<int> g_playerCountChoice{-1};

        template <int Player>
        bool applyGamepad(const std::string &value)
        {
            const int g = std::atoi(value.c_str());
            if (g < 0 || g >= kMaxPlayers)
                return false;
            g_gamepadChoice[Player].store(g, std::memory_order_relaxed);
            return true;
        }

        // The menu's appliers for the players' gamepads, registered before
        // main() (the menu exists only later).
        struct RegisterAppliers
        {
            RegisterAppliers()
            {
                settings::registerApplier("BEN10_PLAYER1_GAMEPAD", &applyGamepad<0>);
                settings::registerApplier("BEN10_PLAYER2_GAMEPAD", &applyGamepad<1>);
                settings::registerApplier("BEN10_PLAYER3_GAMEPAD", &applyGamepad<2>);
                settings::registerApplier("BEN10_PLAYER4_GAMEPAD", &applyGamepad<3>);
            }
        };
        const RegisterAppliers g_registerAppliers;

        int envInt(const char *name, int fallback)
        {
            const char *value = std::getenv(name);
            if (!value || !*value)
                return fallback;
            return std::atoi(value);
        }

        const Options &options()
        {
            static const Options parsed = [] {
                Options o;
                // BEN10_PLAYER2=1 (src/overrides/second_player.cpp) is two players.
                if (const char *two = std::getenv("BEN10_PLAYER2"); two && *two && std::strcmp(two, "0") != 0)
                    o.players = 2;
                o.players = envInt("BEN10_PLAYERS", o.players);
                if (o.players < 1)
                    o.players = 1;
                if (o.players > kMaxPlayers)
                    o.players = kMaxPlayers;
                for (int p = 0; p < kMaxPlayers; ++p)
                {
                    const std::string name = "BEN10_PLAYER" + std::to_string(p + 1) + "_GAMEPAD";
                    const int g = envInt(name.c_str(), p);
                    o.gamepad[size_t(p)] = (g >= 0 && g < kMaxPlayers) ? g : p;
                }
                if (o.players > 1)
                {
                    std::fprintf(stderr, "[players] %d players:", o.players);
                    for (int p = 0; p < o.players; ++p)
                    {
                        const Seat seat = seatOf(p);
                        std::fprintf(stderr, " %d = gamepad %d%s (port %d slot %d)%s", p + 1, o.gamepad[size_t(p)],
                                     p == 0 ? " and keyboard" : "", seat.port, seat.slot,
                                     p + 1 < o.players ? ";" : "\n");
                    }
                }
                return o;
            }();
            return parsed;
        }

        uint8_t axisByte(float axis)
        {
            if (axis < -1.0f)
                axis = -1.0f;
            if (axis > 1.0f)
                axis = 1.0f;
            return static_cast<uint8_t>(128 + axis * 127); // as PS2Recomp's pad backend
        }
    }

    Seat seatOf(int player)
    {
        switch (player)
        {
        case 0: return {0, 0};
        case 1: return {1, 0};
        case 2: return {0, 1};
        case 3: return {1, 1};
        default: return {-1, -1};
        }
    }

    int playerAt(int port, int slot)
    {
        for (int p = 0; p < kMaxPlayers; ++p)
        {
            const Seat seat = seatOf(p);
            if (seat.port == port && seat.slot == slot)
                return p < playerCount() ? p : -1;
        }
        return -1;
    }

    int playerCount()
    {
        const int chosen = g_playerCountChoice.load(std::memory_order_relaxed);
        return chosen >= 1 ? chosen : options().players;
    }

    void setPlayerCount(int players)
    {
        if (players < 1)
            players = 1;
        if (players > kMaxPlayers)
            players = kMaxPlayers;
        g_playerCountChoice.store(players, std::memory_order_relaxed);
        std::fprintf(stderr, "[players] %d player(s) from now on\n", players);
    }

    int startPlayerCount()
    {
        return options().players;
    }

    int gamepadOf(int player)
    {
        if (player < 0 || player >= playerCount())
            return -1;
        const int chosen = g_gamepadChoice[size_t(player)].load(std::memory_order_relaxed);
        return chosen >= 0 ? chosen : options().gamepad[size_t(player)];
    }

    bool connected(int player)
    {
        if (player == 0)
            return true; // the keyboard
        const int gamepad = gamepadOf(player);
        return gamepad >= 0 && IsGamepadAvailable(gamepad);
    }

    bool read(int player, uint8_t (&frame)[32])
    {
        if (!connected(player))
            return false;
        std::memset(frame, 0, sizeof(frame));
        frame[0] = 0x01;
        frame[1] = 0x73; // DualShock; the caller sets the mode the game asked for
        frame[4] = frame[5] = frame[6] = frame[7] = 0x80;
        uint16_t buttons = 0xFFFFu;
        const auto press = [&buttons](bool down, uint16_t mask) {
            if (down)
                buttons = static_cast<uint16_t>(buttons & ~mask);
        };

        // Say once per player which device drives it.
        static std::array<std::atomic<bool>, kMaxPlayers> reported{};
        const int gamepad = gamepadOf(player);
        const bool useGamepad = gamepad >= 0 && IsGamepadAvailable(gamepad);
        if (!reported[size_t(player)].exchange(true))
        {
            const char *name = useGamepad ? GetGamepadName(gamepad) : nullptr;
            if (player == 0 && !useGamepad)
                std::fprintf(stderr, "[players] player 1: keyboard only (no gamepad %d)\n", gamepad);
            else if (player == 0)
                std::fprintf(stderr, "[players] player 1: gamepad %d: %s (the keyboard also works)\n", gamepad,
                             name ? name : "(no name)");
            else
                std::fprintf(stderr, "[players] player %d: gamepad %d: %s\n", player + 1, gamepad,
                             name ? name : "(no name)");
        }

        if (useGamepad)
        {
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_UP), kUp);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_DOWN), kDown);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_LEFT), kLeft);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_FACE_RIGHT), kRight);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN), kCross);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT), kCircle);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_LEFT), kSquare);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_FACE_UP), kTriangle);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_1), kL1);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_1), kR1);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_TRIGGER_2), kL2);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_TRIGGER_2), kR2);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_MIDDLE_RIGHT), kStart);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_MIDDLE_LEFT), kSelect);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_LEFT_THUMB), kL3);
            press(IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_RIGHT_THUMB), kR3);
            frame[6] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_X));
            frame[7] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_Y));
            frame[4] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_X));
            frame[5] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_Y));
        }

        if (player == 0)
        {
            // The keyboard is player 1's, with or without a gamepad; a key and
            // a button for the same PS2 button both press it; a WASD key
            // overrides the left stick's axis.
            press(IsKeyDown(KEY_UP), kUp);
            press(IsKeyDown(KEY_DOWN), kDown);
            press(IsKeyDown(KEY_LEFT), kLeft);
            press(IsKeyDown(KEY_RIGHT), kRight);
            const int stickX = (IsKeyDown(KEY_D) ? 1 : 0) - (IsKeyDown(KEY_A) ? 1 : 0);
            const int stickY = (IsKeyDown(KEY_S) ? 1 : 0) - (IsKeyDown(KEY_W) ? 1 : 0);
            if (stickX != 0)
                frame[6] = stickX < 0 ? 0x00 : 0xFF;
            if (stickY != 0)
                frame[7] = stickY < 0 ? 0x00 : 0xFF;
            press(IsKeyDown(KEY_X) || IsKeyDown(KEY_SPACE), kCross);
            press(IsKeyDown(KEY_C) || IsKeyDown(KEY_ESCAPE), kCircle);
            press(IsKeyDown(KEY_Z) || IsKeyDown(KEY_KP_0), kSquare);
            press(IsKeyDown(KEY_V) || IsKeyDown(KEY_KP_1), kTriangle);
            press(IsKeyDown(KEY_Q), kL1);
            press(IsKeyDown(KEY_E), kR1);
            press(IsKeyDown(KEY_LEFT_SHIFT), kL2);
            press(IsKeyDown(KEY_RIGHT_SHIFT), kR2);
            press(IsKeyDown(KEY_ENTER), kStart);
            press(IsKeyDown(KEY_TAB), kSelect);
        }

        frame[2] = static_cast<uint8_t>(buttons & 0xFFu);
        frame[3] = static_cast<uint8_t>(buttons >> 8);
        return true;
    }

    bool rumble(int player, float low, float high, uint32_t milliseconds)
    {
        const int gamepad = gamepadOf(player);
        return gamepad >= 0 && ps2HostRumble(gamepad, low, high, milliseconds);
    }
}

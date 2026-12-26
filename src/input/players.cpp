// players.cpp: the players' controllers, up to four (see players.h, findings/40).
//
// The keys and gamepad buttons are remappable (findings/62 s.2): the list
// of inputs, their settings (key_<id>, pad_<id>) and their defaults are in
// controls.h. The defaults are PS2Recomp's mapping (ps2_pad.cpp, patches
// 0011, 0017), the one this file had before:
//   Gamepad (SDL's names): D-pad = D-pad, A/B/X/Y = cross/circle/square/
//   triangle, LB/RB = L1/R1, LT/RT = L2/R2 (past 10%), Start/Back =
//   START/SELECT, stick clicks = L3/R3, sticks = sticks.
//   Keyboard (player 1 only): arrows = D-pad, WASD = left stick (full
//   tilt), X or Space = cross, C or Esc = circle, Z or numpad 0 = square,
//   V or numpad 1 = triangle, Q/E = L1/R1, left/right Shift = L2/R2,
//   Enter = START, Tab = SELECT.
// The gamepad bindings apply to every player's gamepad; the keyboard is
// player 1's. A gamepad's analog sticks stay its sticks.
//
// Which gamepad each player uses can change while the game runs (the PC
// Settings screen, findings/41, 44: the applier below). The screen itself
// reads player 1's controller through read().

#include "input/players.h"
#include "input/controls.h"

#include "ps2_host_backend.h" // IsKeyDown, IsGamepadButtonDown, ps2HostRumble (SDL3 host)
#include "settings/live_settings.h"

#include <array>
#include <cctype>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ben10::input
{
    namespace
    {
        // SDL's gamepad names (controls.h) as the host's raylib button
        // numbers (ps2_host_sdl3.h; triggers count past 10%).
        int gamepadButtonOf(const std::string &name)
        {
            static const struct
            {
                const char *name;
                int button;
            } kNames[] = {
                {"a", GAMEPAD_BUTTON_RIGHT_FACE_DOWN},       {"b", GAMEPAD_BUTTON_RIGHT_FACE_RIGHT},
                {"x", GAMEPAD_BUTTON_RIGHT_FACE_LEFT},       {"y", GAMEPAD_BUTTON_RIGHT_FACE_UP},
                {"dpup", GAMEPAD_BUTTON_LEFT_FACE_UP},       {"dpdown", GAMEPAD_BUTTON_LEFT_FACE_DOWN},
                {"dpleft", GAMEPAD_BUTTON_LEFT_FACE_LEFT},   {"dpright", GAMEPAD_BUTTON_LEFT_FACE_RIGHT},
                {"leftshoulder", GAMEPAD_BUTTON_LEFT_TRIGGER_1}, {"rightshoulder", GAMEPAD_BUTTON_RIGHT_TRIGGER_1},
                {"lefttrigger", GAMEPAD_BUTTON_LEFT_TRIGGER_2},  {"righttrigger", GAMEPAD_BUTTON_RIGHT_TRIGGER_2},
                {"back", GAMEPAD_BUTTON_MIDDLE_LEFT},        {"guide", GAMEPAD_BUTTON_MIDDLE},
                {"start", GAMEPAD_BUTTON_MIDDLE_RIGHT},      {"leftstick", GAMEPAD_BUTTON_LEFT_THUMB},
                {"rightstick", GAMEPAD_BUTTON_RIGHT_THUMB},
            };
            for (const auto &n : kNames)
                if (name == n.name)
                    return n.button;
            return -1;
        }

        // "X, Space" -> {"X", "Space"}; "none" and "" -> {}.
        std::vector<std::string> splitList(const std::string &value)
        {
            std::vector<std::string> out;
            size_t start = 0;
            while (start <= value.size())
            {
                size_t end = value.find(',', start);
                if (end == std::string::npos)
                    end = value.size();
                std::string item = value.substr(start, end - start);
                const size_t first = item.find_first_not_of(" \t");
                const size_t last = item.find_last_not_of(" \t");
                item = first == std::string::npos ? std::string() : item.substr(first, last - first + 1);
                std::string lower = item;
                for (char &ch : lower)
                    ch = char(std::tolower(static_cast<unsigned char>(ch)));
                if (!item.empty() && lower != "none")
                    out.push_back(item); // matched in any case (SDL's names, gamepadButtonOf)
                start = end + 1;
            }
            return out;
        }

        // Each control's keys (host key numbers) and gamepad buttons, read
        // once from the settings (BEN10_KEY_<ID>, BEN10_PAD_<ID>) or the
        // defaults (controls.h). An unknown name is left out, with a line
        // in the log.
        struct Binding
        {
            std::vector<int> keys;
            std::vector<int> buttons;
        };

        const std::array<Binding, controls::kControlCount> &bindings()
        {
            static const std::array<Binding, controls::kControlCount> parsed = [] {
                std::array<Binding, controls::kControlCount> b{};
                int changed = 0;
                for (size_t i = 0; i < controls::kControlCount; ++i)
                {
                    const controls::Control &c = controls::kControls[i];
                    const char *keyValue = std::getenv(c.keyVar);
                    const char *padValue = std::getenv(c.padVar);
                    const bool keySet = keyValue && *keyValue;
                    const bool padSet = padValue && *padValue;
                    changed += (keySet ? 1 : 0) + (padSet ? 1 : 0);
                    for (const std::string &name : splitList(keySet ? keyValue : c.keys))
                    {
                        const int key = ps2HostKeyFromName(name.c_str());
                        if (key >= 0)
                            b[i].keys.push_back(key);
                        else
                            std::fprintf(stderr, "[controls] %s: no key named \"%s\"\n", c.keyName, name.c_str());
                    }
                    for (const std::string &name : splitList(padSet ? padValue : c.pad))
                    {
                        std::string lower = name;
                        for (char &ch : lower)
                            ch = char(std::tolower(static_cast<unsigned char>(ch)));
                        const int button = gamepadButtonOf(lower);
                        if (button >= 0)
                            b[i].buttons.push_back(button);
                        else
                            std::fprintf(stderr, "[controls] %s: no gamepad button named \"%s\"\n", c.padName,
                                         name.c_str());
                    }
                }
                if (changed > 0)
                    std::fprintf(stderr, "[controls] %d binding(s) from the settings, the rest default\n", changed);
                return b;
            }();
            return parsed;
        }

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

        // Say which device drives a player, and again when that changes (a
        // gamepad may appear after the game's first read).
        static std::array<std::atomic<int>, kMaxPlayers> reported{}; // 0 nothing said, 1 no gamepad, 2 a gamepad
        const int gamepad = gamepadOf(player);
        const bool useGamepad = gamepad >= 0 && IsGamepadAvailable(gamepad);
        const int device = useGamepad ? 2 : 1;
        if (reported[size_t(player)].exchange(device) != device)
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
            frame[6] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_X));
            frame[7] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_Y));
            frame[4] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_X));
            frame[5] = axisByte(GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_Y));
        }

        // The bound keys (player 1) and gamepad buttons: a key and a button
        // for the same input both press it. A stick direction's key or
        // button gives full tilt on that axis, over the analog stick, as
        // WASD did before (both directions at once: the stick as it is).
        // stick[0..1] left X/Y, stick[2..3] right X/Y: -1, 0, +1.
        int stick[4] = {0, 0, 0, 0};
        const auto &binds = bindings();
        for (size_t i = 0; i < controls::kControlCount; ++i)
        {
            const controls::Control &c = controls::kControls[i];
            bool down = false;
            if (player == 0)
                for (int key : binds[i].keys)
                    down = down || IsKeyDown(key);
            if (useGamepad)
                for (int button : binds[i].buttons)
                    down = down || IsGamepadButtonDown(gamepad, button);
            if (!down)
                continue;
            if (c.kind == controls::Kind::Button)
                press(true, c.mask);
            else
            {
                const int at = (c.kind == controls::Kind::StickLeft ? 0 : 2) + c.axis;
                stick[at] += c.sign;
            }
        }
        // Frame bytes: [6] left X, [7] left Y, [4] right X, [5] right Y.
        const int byteOf[4] = {6, 7, 4, 5};
        for (int a = 0; a < 4; ++a)
            if (stick[a] != 0)
                frame[byteOf[a]] = stick[a] < 0 ? 0x00 : 0xFF;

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

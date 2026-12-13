// second_player.cpp: a second host gamepad as player 2's controller, on request (BEN10_PLAYER2).
//
// WHAT IT IS FOR
//   The game has local co-op for two players (findings/20 s.9: its co-op
//   pause menu, "Drop Player One"). The runtime gives port 0 the keyboard
//   and the first host gamepad and, since patch 0015, reports no
//   controller in port 1: before, every port read player 1's input and
//   the game saw a second player pressing the same buttons.
//
// WHAT IT DOES
//   With BEN10_PLAYER2=1 (settings file: player2 = 1), port 1 has a
//   controller while a second host gamepad (gamepad 1) is connected, read
//   from that gamepad only (patch 0104, PSPadBackend::setSecondController).
//   Off by default: a device that the system wrongly reports as a gamepad
//   would otherwise appear as player 2.
//
//   The PC Settings menu turns it on and off while the game runs: the
//   player count (src/input/players.cpp) and PS2Recomp's pad backend
//   (used with BEN10_NATIVE_PADMAN=0) follow at once (findings/49).

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "input/players.h"
#include "settings/live_settings.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace ben10::second_player
{
    // The PC Settings menu: two players or one. BEN10_PLAYERS above 2 (a
    // file-only option) is kept when the option turns on.
    bool applySetting(const std::string &value)
    {
        const bool on = !value.empty() && value != "0";
        const int start = input::startPlayerCount();
        input::setPlayerCount(on ? (start > 2 ? start : 2) : 1);
        PSPadBackend::setSecondController(on);
        return true;
    }

    void apply(PS2Runtime &runtime)
    {
        (void)runtime;
        settings::registerApplier("BEN10_PLAYER2", &applySetting);
        const char *value = std::getenv("BEN10_PLAYER2");
        if (!value || !*value || std::strcmp(value, "0") == 0)
            return;
        PSPadBackend::setSecondController(true);
        std::fprintf(stderr, "[pad] player 2: a second gamepad, when connected, is the controller in port 1 (BEN10_PLAYER2)\n");
    }
}

PS2_REGISTER_GAME_OVERRIDE("Second player's gamepad", "SLUS_216.61", 0x00100008u, 0u, &ben10::second_player::apply);

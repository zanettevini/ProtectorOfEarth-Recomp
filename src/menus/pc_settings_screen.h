// pc_settings_screen.h: the PC Settings screen inside the game
// (pc_settings_screen.cpp), opened from the pause menu's item
// (pause_pc_settings.cpp).

#pragma once

#include "ps2_runtime.h"

#include <cstdint>

namespace ben10::menus
{
    // One frame of the screen, called by the patched pause script through
    // the game's native-call opcode (game thread). `object` is the pause
    // menu's strat. True while the screen stays open; false once it has
    // closed (the script then shows the pause menu again).
    bool screenFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t object);
}

// controls.h: the remappable controls, shared by the game and the launcher (findings/62 s.2).
//
// WHAT IT IS
//   The list of the DualShock 2's inputs a player can bind, each with its
//   settings names and its default keys and gamepad buttons. The game
//   (src/input/players.cpp) reads the bindings; the launcher's Controls
//   page (launcher/src/controls_page.cpp) shows and writes them. Header
//   only, no dependencies, so the launcher (a project of its own) includes
//   it as ../src/input/controls.h.
//
// THE SETTINGS
//   Each input has two lines in ben10_poe.ini (or the variables):
//     key_<id> = X, Space          BEN10_KEY_<ID>: keyboard keys, player 1
//     pad_<id> = a                 BEN10_PAD_<ID>: gamepad buttons, every player
//   A value is a comma-separated list; any of them presses the input.
//   "none" binds nothing. A missing or empty line keeps the default below.
//   Keys are SDL's scancode names (SDL_GetScancodeName: "Space", "Left
//   Shift", "Keypad 0", "Return"; by position, as before: "Z" is the key
//   left of X on any layout). Gamepad buttons are SDL's gamepad names
//   (SDL_GetGamepadStringForButton: a, b, x, y = the bottom, right, left
//   and top face buttons, back, guide, start, leftstick, rightstick,
//   leftshoulder, rightshoulder, dpup, dpdown, dpleft, dpright), plus
//   lefttrigger and righttrigger (pressed past 10%).
//
// THE DEFAULTS
//   The mapping the port had before this list existed (PS2Recomp's,
//   patches 0011 and 0017; players.cpp before findings/62), so nothing
//   changes for a player who binds nothing. The right stick has no keys by
//   default, as before.
//   The analog sticks of a gamepad stay its sticks; the stick inputs below
//   are for keys (full tilt) and, if bound, gamepad buttons.

#pragma once

#include <cstddef>

namespace ben10::controls
{
    enum class Kind
    {
        Button,    // a DualShock 2 button
        StickLeft, // a direction of the left stick
        StickRight // a direction of the right stick
    };

    struct Control
    {
        const char *id;        // "cross"
        const char *label;     // "Cross"
        const char *keyName;   // "key_cross" (ben10_poe.ini)
        const char *keyVar;    // "BEN10_KEY_CROSS"
        const char *padName;   // "pad_cross"
        const char *padVar;    // "BEN10_PAD_CROSS"
        const char *keys;      // default keys
        const char *pad;       // default gamepad buttons ("" none)
        Kind kind;
        unsigned short mask;   // the button's bit in the pad frame (Button)
        int axis;              // stick: 0 = X, 1 = Y
        int sign;              // stick: -1 or +1
    };

    // PS2 buttons in the pad frame's 16-bit word (active-low).
    constexpr unsigned short kSelect = 0x0001u, kL3 = 0x0002u, kR3 = 0x0004u, kStart = 0x0008u;
    constexpr unsigned short kUp = 0x0010u, kRight = 0x0020u, kDown = 0x0040u, kLeft = 0x0080u;
    constexpr unsigned short kL2 = 0x0100u, kR2 = 0x0200u, kL1 = 0x0400u, kR1 = 0x0800u;
    constexpr unsigned short kTriangle = 0x1000u, kCircle = 0x2000u, kCross = 0x4000u, kSquare = 0x8000u;

#define BEN10_CONTROL(id, ID, label, keys, pad, kind, mask, axis, sign) \
    {id, label, "key_" id, "BEN10_KEY_" ID, "pad_" id, "BEN10_PAD_" ID, keys, pad, kind, mask, axis, sign}

    inline constexpr Control kControls[] = {
        BEN10_CONTROL("cross", "CROSS", "Cross", "X, Space", "a", Kind::Button, kCross, 0, 0),
        BEN10_CONTROL("circle", "CIRCLE", "Circle", "C, Escape", "b", Kind::Button, kCircle, 0, 0),
        BEN10_CONTROL("square", "SQUARE", "Square", "Z, Keypad 0", "x", Kind::Button, kSquare, 0, 0),
        BEN10_CONTROL("triangle", "TRIANGLE", "Triangle", "V, Keypad 1", "y", Kind::Button, kTriangle, 0, 0),
        BEN10_CONTROL("up", "UP", "D-pad up", "Up", "dpup", Kind::Button, kUp, 0, 0),
        BEN10_CONTROL("down", "DOWN", "D-pad down", "Down", "dpdown", Kind::Button, kDown, 0, 0),
        BEN10_CONTROL("left", "LEFT", "D-pad left", "Left", "dpleft", Kind::Button, kLeft, 0, 0),
        BEN10_CONTROL("right", "RIGHT", "D-pad right", "Right", "dpright", Kind::Button, kRight, 0, 0),
        BEN10_CONTROL("l1", "L1", "L1", "Q", "leftshoulder", Kind::Button, kL1, 0, 0),
        BEN10_CONTROL("r1", "R1", "R1", "E", "rightshoulder", Kind::Button, kR1, 0, 0),
        BEN10_CONTROL("l2", "L2", "L2", "Left Shift", "lefttrigger", Kind::Button, kL2, 0, 0),
        BEN10_CONTROL("r2", "R2", "R2", "Right Shift", "righttrigger", Kind::Button, kR2, 0, 0),
        BEN10_CONTROL("l3", "L3", "L3 (left stick click)", "none", "leftstick", Kind::Button, kL3, 0, 0),
        BEN10_CONTROL("r3", "R3", "R3 (right stick click)", "none", "rightstick", Kind::Button, kR3, 0, 0),
        BEN10_CONTROL("start", "START", "START", "Return", "start", Kind::Button, kStart, 0, 0),
        BEN10_CONTROL("select", "SELECT", "SELECT", "Tab", "back", Kind::Button, kSelect, 0, 0),
        BEN10_CONTROL("lstick_up", "LSTICK_UP", "Left stick up", "W", "none", Kind::StickLeft, 0, 1, -1),
        BEN10_CONTROL("lstick_down", "LSTICK_DOWN", "Left stick down", "S", "none", Kind::StickLeft, 0, 1, 1),
        BEN10_CONTROL("lstick_left", "LSTICK_LEFT", "Left stick left", "A", "none", Kind::StickLeft, 0, 0, -1),
        BEN10_CONTROL("lstick_right", "LSTICK_RIGHT", "Left stick right", "D", "none", Kind::StickLeft, 0, 0, 1),
        BEN10_CONTROL("rstick_up", "RSTICK_UP", "Right stick up", "none", "none", Kind::StickRight, 0, 1, -1),
        BEN10_CONTROL("rstick_down", "RSTICK_DOWN", "Right stick down", "none", "none", Kind::StickRight, 0, 1, 1),
        BEN10_CONTROL("rstick_left", "RSTICK_LEFT", "Right stick left", "none", "none", Kind::StickRight, 0, 0, -1),
        BEN10_CONTROL("rstick_right", "RSTICK_RIGHT", "Right stick right", "none", "none", Kind::StickRight, 0, 0, 1),
    };
#undef BEN10_CONTROL

    inline constexpr size_t kControlCount = sizeof(kControls) / sizeof(kControls[0]);
}

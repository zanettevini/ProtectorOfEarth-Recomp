// cursor_hide.cpp: the mouse cursor goes away over the game's window when the mouse is idle.
//
// WHAT IT IS FOR
//   The game is played with the keyboard or a gamepad; the mouse cursor
//   stayed in the middle of the picture. It now hides after 3 seconds
//   without mouse movement, clicks or wheel, and comes back as soon as the
//   mouse moves (the maintainer's request, 2026-12-19; findings/62 s.1).
//
// THE OPTION
//   BEN10_CURSOR_HIDE_MS (cursor_hide in ben10_poe.ini, "Hide Mouse" in PC
//   Settings): milliseconds without mouse activity before the cursor
//   hides; 0 never hides it. Default 3000. The menu changes it while the
//   game runs (an applier).
//
// HOW IT HOOKS IN
//   The SDL3 host does the hiding in its event pump on the window thread
//   (patches/ps2recomp/0119: ps2HostSetCursorHideDelay, any thread). A
//   game override, run when the game's ELF is loaded, gives it the delay;
//   the menu's applier gives it a new one.

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "ps2_host_backend.h"
#include "settings/live_settings.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace ben10::cursor_hide
{
    constexpr long kDefaultMs = 3000;

    // "3000", "0", "" (the default); false for a value that is not a number
    // of milliseconds.
    bool parse(const std::string &value, uint32_t &milliseconds)
    {
        if (value.empty())
        {
            milliseconds = uint32_t(kDefaultMs);
            return true;
        }
        char *end = nullptr;
        const long ms = std::strtol(value.c_str(), &end, 10);
        if (end == value.c_str() || *end != '\0' || ms < 0 || ms > 600000)
            return false;
        milliseconds = uint32_t(ms);
        return true;
    }

    bool applyValue(const std::string &value)
    {
#if defined(PS2X_HOST_SDL3)
        uint32_t ms = 0;
        if (!parse(value, ms))
            return false;
        ps2HostSetCursorHideDelay(ms);
        return true;
#else
        (void)value;
        return false;
#endif
    }

    // The menu's applier, registered before main() (the menu exists later).
    struct RegisterApplier
    {
        RegisterApplier() { settings::registerApplier("BEN10_CURSOR_HIDE_MS", &applyValue); }
    };
    const RegisterApplier g_registerApplier;

    void apply(PS2Runtime &)
    {
        const char *value = std::getenv("BEN10_CURSOR_HIDE_MS");
        const std::string text = value ? value : "";
        if (!applyValue(text))
        {
            std::fprintf(stderr, "[cursor] BEN10_CURSOR_HIDE_MS=%s is not a number of milliseconds; using %ld\n",
                         text.c_str(), kDefaultMs);
            applyValue("");
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("Mouse cursor hidden when idle (BEN10_CURSOR_HIDE_MS)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::cursor_hide::apply);

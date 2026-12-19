// controls_page.h: the launcher's Controls page, where a player binds keys and gamepad buttons (findings/62 s.2).
//
// The page lists the DualShock 2's inputs (src/input/controls.h, shared
// with the game) with their keyboard keys and gamepad buttons. Clicking one
// waits for the next key or gamepad button and binds it; the game reads the
// bindings from ben10_poe.ini (key_<id>, pad_<id>) the next time it starts.
// A binding equal to the default has no line in the file.

#pragma once

#include "ui.h"

#include <SDL3/SDL.h>

#include <array>
#include <string>
#include <vector>

namespace launcher
{
class ControlsPage
{
public:
    // The settings file (ben10_poe.ini) to read and write; read again when
    // it changes (another install folder).
    void open(const std::string &settingsFile);
    // Before ImGui sees an event: while waiting for a key or button, the
    // event binds it and is not passed on (true). Gamepads come and go
    // here too.
    bool handleEvent(const SDL_Event &e);
    // The page. `ensureFile` makes ben10_poe.ini with the first start's
    // settings when it does not exist yet (Setup::ensureSettingsFile).
    void draw(const ui::Fonts &fonts, float k, bool gameRunning, bool (*ensureFile)(void *), void *ensureContext);
    void closeGamepads();

private:
    struct Row
    {
        std::vector<std::string> keys; // SDL scancode names
        std::vector<std::string> pad;  // SDL gamepad names
    };
    enum class Listen
    {
        None,
        Key,
        Pad
    };

    void load();
    bool save(bool (*ensureFile)(void *), void *ensureContext);
    void bind(const std::string &name);

    std::string m_file;
    std::vector<Row> m_rows;
    Listen m_listen = Listen::None;
    size_t m_listenRow = 0;
    std::string m_pending;   // a key or button caught by handleEvent, bound in draw()
    bool m_pendingSet = false;
    std::string m_status;    // the last save's result
    bool m_statusError = false;
    std::vector<SDL_Gamepad *> m_gamepads;
};
} // namespace launcher

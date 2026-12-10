// pc_settings.h: the PC Settings menu, drawn by the window's Vulkan
// presenter over the game's picture (findings/41).
//
// WHAT IT IS
//   A menu of the port's own options (src/settings/live_settings.h):
//   display, graphics, controls. It opens with F1 at any time, or with the
//   gamepad's Back button while the game is paused (the game's pause
//   menu); Esc, the gamepad's Back or B button, or its Close button close
//   it. Options whose part of the port can change them while the game runs
//   take effect at once; the others are marked "next start". Closing the
//   menu saves what changed to ben10_poe.ini.
//
// WHY AN OVERLAY AND NOT AN ITEM OF THE GAME'S PAUSE MENU
//   The game's menus are panels built by its scripts (the "Panel-Options-N"
//   text entries and the ass_Panel* script functions, findings/41 s.3);
//   adding an item means changing the script data, which is not
//   understood yet. The overlay is drawn by the port (Dear ImGui, MIT,
//   CREDITS.md) and does not touch the game.
//
// HOW IT HOOKS IN
//   vk_presenter.cpp calls, on the window thread, each frame: update()
//   before Granite's begin_frame (input, the menu's layout, changes),
//   upload() before the swapchain's render pass (the font atlas), render()
//   inside it, after the picture. SDL's events reach it through an event
//   watch (SDL_AddEventWatch), queued until update(); the host still gets
//   every event. While the menu is open the game's controllers read as
//   released (settings::setGameInputBlocked), and stay so after it closes
//   until every key and button is let go (the key that closed it must not
//   reach the game).
//
// OPTIONS (environment)
//   BEN10_PC_SETTINGS=0           no menu
//   BEN10_TRACE_PC_SETTINGS=1     logs the game's pause state changes

#pragma once

#include <memory>
#include <string>

struct SDL_Window;
class PS2Runtime;

namespace Vulkan
{
    class CommandBuffer;
    class Device;
}

namespace ben10::host
{
    class PcSettings
    {
    public:
        PcSettings();
        ~PcSettings();

        // After the presenter's device exists. False (with `why`) leaves
        // the menu out; the game runs without it.
        bool start(SDL_Window *window, Vulkan::Device &device, std::string &why);

        // Each frame, before begin_frame: events, the pause state, the
        // menu's layout and the changes made in it. `linearFilter` is the
        // picture's current scaling (for the menu's display of it).
        void update(PS2Runtime *runtime, bool linearFilter);

        // Each frame, after begin_frame, outside a render pass: the menu's
        // textures (the font atlas) created or updated.
        void upload(Vulkan::Device &device);

        // Each frame, inside the swapchain's render pass, after the picture.
        void render(Vulkan::CommandBuffer &cmd, unsigned width, unsigned height);

        // Before the device goes.
        void stop();

        struct State; // pc_settings.cpp (public for its SDL event watch)

    private:
        std::unique_ptr<State> m_state;
    };
}

// pc_settings_screen.cpp: the PC Settings screen, drawn by the game itself.
//
// WHAT IT IS
//   The port's options (src/settings/live_settings.cpp) as a screen of the
//   game: every frame it calls the game's own text functions (the script
//   API: ass_SetDisplayFont, ass_DisplayTextScale, ass_DisplayTextCol,
//   ass_DisplayText) with the parameters of the game's options screen
//   (Ben10InGameOptionsScreen, findings/42 s.5, findings/44 s.4): the
//   title in font 1 at scale 1.4 at (-100, -190), the items in font 0 at
//   scale 1.2 from y = -85 every 35 units, the selected one larger and
//   yellow, the button prompt at (90, 142). Like the game's screens, the
//   positions and scales are multiplied by the script globals 5, 6 and 7
//   (the 2D screen's x, y and text scale: 1, 0.9333 = 448/480 and 1) and
//   an item is drawn 16 x its scale higher than its y. The sounds are the
//   game's menu sounds (script globals 0x0E accept, 0x0F move, 0x10 back).
//   The text is the game's font and goes through the game's text list, so
//   it looks like the game's screens; the green bars around it are the
//   game's own HoverBoardUI strat, spawned by the pause script block
//   (pause_pc_settings.cpp).
//
// PAGES
//   The first page lists the sections (Display, Graphics, Controls) and
//   "Accept Settings"; a section lists its options as "Label: Value". Up
//   and down move the cursor; left and right (or Cross) change a value,
//   which takes effect at once when that part of the port can change while
//   the game runs (else from the next start, and the first page says so);
//   Cross on a section opens it; Triangle goes back. "Accept Settings"
//   saves what changed to ben10_poe.ini and closes; Triangle on the first
//   page closes and puts the values back as they were when the screen
//   opened, as the game's own options screen does. After closing, the
//   screen stays (drawing nothing) until Cross and Triangle are released:
//   the pause menu reads new presses again on its next frame, and the same
//   Cross would choose "PC Settings" again (or Triangle resume the game).
//
// HOW THE GAME'S FUNCTIONS ARE CALLED
//   The screen runs inside a native call from the pause script, on the
//   game thread. A script function takes the calling object in a0 and a
//   pointer to its argument slots in a1 (findings/42 s.3); the arguments
//   and the text objects (GameText: 10 languages x {text, 0}) are written
//   into the port's corner of guest RAM (guest_ram.h). The context is
//   saved before each call and put back after it, so the script's call
//   returns as if nothing else had run.

#include "menus/pc_settings_screen.h"

#include "menus/guest_ram.h"

#include "input/players.h"
#include "settings/live_settings.h"

#include "ps2_runtime_macros.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace ben10::menus
{
    namespace
    {
        // The script API's text functions (findings/42 s.5).
        constexpr uint32_t kSetDisplayFont = 0x0016EF58u;
        constexpr uint32_t kDisplayTextScale = 0x0016EAF8u;
        constexpr uint32_t kDisplayTextCol = 0x0016EB50u; // r, g, b as 0..1 (x128)
        constexpr uint32_t kDisplayText = 0x0016DEE8u;    // x, y, GameText (centred)
        constexpr uint32_t kSoundPlay = 0x001826B8u;      // ass_SoundPlay1: a sound handle

        // The script globals (opcode 0x42 with operand b = 0x7x reads
        // global a): an array at *(0x00222594) + 0x1004 (findings/44 s.4).
        constexpr uint32_t kGlobalsPointer = 0x00222594u;
        constexpr uint32_t kGlobalsOffset = 0x1004u;
        constexpr uint32_t kGlobalScaleX = 5u, kGlobalScaleY = 6u, kGlobalTextScale = 7u;
        constexpr uint32_t kGlobalSoundAccept = 0x0Eu, kGlobalSoundMove = 0x0Fu, kGlobalSoundBack = 0x10u;

        // Guest RAM for the calls (guest_ram.h's text area).
        constexpr uint32_t kArgs = kTextArea + 0x1000u;      // 4 argument slots
        constexpr uint32_t kTextPool = kTextArea + 0x1100u;  // GameText objects
        constexpr uint32_t kTextStride = 0x50u + 0x60u;      // the object, then its text (96 bytes)
        constexpr uint32_t kTextSlots = 24u;

        // Button bits in a DualShock frame's bytes 2-3 (active low).
        constexpr uint16_t kUp = 0x0010u, kRight = 0x0020u, kDown = 0x0040u, kLeft = 0x0080u;
        constexpr uint16_t kTriangle = 0x1000u, kCross = 0x4000u;

        // The options screen's layout (findings/42 s.5).
        constexpr float kTitleX = -100.0f, kTitleY = -190.0f, kTitleScale = 1.4f;
        constexpr float kFirstY = -85.0f, kStepY = 35.0f, kItemScale = 1.2f;
        // The selected item's scale as measured in the game's text list
        // (1.4132-1.4133 in two RAM copies of the options screen).
        constexpr float kSelectedScale = 1.4133f;
        constexpr float kItemRaise = 16.0f; // an item is drawn 16 x its scale higher
        constexpr float kPromptX = 90.0f, kPromptY = 142.0f;

        struct Session
        {
            bool open = false;
            int closing = 0;            // 0: open; else closed, waiting for the buttons to be released
            int page = -1;              // -1: the sections; else the section's index
            int cursor = 0;
            int sectionCursor = 0;      // the cursor on the first page, kept while in a section
            uint16_t previous = 0xFFFFu; // last frame's buttons (to see new presses)
            int repeatFrames = 0;       // a held direction repeats
            uint32_t frame = 0;
            std::map<std::string, std::string> before;  // variable -> value when the screen opened
            std::map<std::string, std::string> changed; // variable -> new value
            bool restartNeeded = false;
            uint32_t nextText = 0;
        };
        Session g_session;

        // A script global (findings/44 s.4); `fallback` if the array is not
        // where it should be.
        uint32_t globalWord(const uint8_t *rdram, uint32_t index, uint32_t fallback)
        {
            const uint32_t base = readWord(rdram, kGlobalsPointer);
            if (base < 0x00100000u || base + kGlobalsOffset + 0x400u > PS2_RAM_SIZE)
                return fallback;
            return readWord(rdram, base + kGlobalsOffset + index * 4u);
        }

        float globalFloat(const uint8_t *rdram, uint32_t index, float fallback)
        {
            uint32_t bits;
            std::memcpy(&bits, &fallback, 4);
            bits = globalWord(rdram, index, bits);
            float value;
            std::memcpy(&value, &bits, 4);
            return std::isfinite(value) && value > 0.1f && value < 10.0f ? value : fallback;
        }

        const std::vector<const char *> &sections()
        {
            static const std::vector<const char *> list = {"Display", "Graphics", "Controls"};
            return list;
        }

        // The options of a section that the screen shows (with a label and
        // choices).
        std::vector<const settings::Option *> optionsOf(const char *section)
        {
            std::vector<const settings::Option *> list;
            for (const settings::Option &option : settings::options())
            {
                if (option.label && !option.choices.empty() && std::strcmp(option.section, section) == 0)
                    list.push_back(&option);
            }
            return list;
        }

        int choiceIndex(const settings::Option &option, const std::string &value)
        {
            for (size_t i = 0; i < option.choices.size(); ++i)
            {
                if (value == option.choices[i].value)
                    return int(i);
            }
            return -1;
        }

        // ---- calling the game's script functions -------------------------

        uint32_t callScript(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t function, uint32_t object)
        {
            PS2Runtime::RecompiledFunction fn = runtime->lookupFunction(function);
            if (!fn)
                return 0;
            const R5900Context saved = *ctx;
            SET_GPR_U32(ctx, 4, object);
            SET_GPR_U32(ctx, 5, kArgs);
            SET_GPR_U32(ctx, 6, kArgs);
            fn(rdram, ctx, runtime);
            const uint32_t result = GPR_U32(ctx, 2);
            *ctx = saved;
            return result;
        }

        // A GameText for `text` (a new one per call in a frame).
        uint32_t gameText(uint8_t *rdram, const std::string &text)
        {
            const uint32_t object = kTextPool + (g_session.nextText++ % kTextSlots) * kTextStride;
            const uint32_t chars = object + 0x50u;
            writeString(rdram, chars, text.substr(0, 0x5Fu));
            for (uint32_t language = 0; language < 10u; ++language)
            {
                writeWord(rdram, object + language * 8u, chars);
                writeWord(rdram, object + language * 8u + 4u, 0u);
            }
            return object;
        }

        struct Draw
        {
            uint8_t *rdram;
            R5900Context *ctx;
            PS2Runtime *runtime;
            uint32_t object;

            void font(uint32_t id) const
            {
                writeWord(rdram, kArgs, id);
                callScript(rdram, ctx, runtime, kSetDisplayFont, object);
            }
            void scale(float value) const
            {
                writeFloat(rdram, kArgs, value);
                callScript(rdram, ctx, runtime, kDisplayTextScale, object);
            }
            void colour(float r, float g, float b) const
            {
                writeFloat(rdram, kArgs + 0u, r);
                writeFloat(rdram, kArgs + 4u, g);
                writeFloat(rdram, kArgs + 8u, b);
                callScript(rdram, ctx, runtime, kDisplayTextCol, object);
            }
            void text(float x, float y, const std::string &value) const
            {
                const uint32_t gt = gameText(rdram, value);
                writeFloat(rdram, kArgs + 0u, x);
                writeFloat(rdram, kArgs + 4u, y);
                writeWord(rdram, kArgs + 8u, gt);
                callScript(rdram, ctx, runtime, kDisplayText, object);
            }
            void sound(uint32_t global) const
            {
                const uint32_t handle = globalWord(rdram, global, 0u);
                if (handle < 0x00100000u || handle >= PS2_RAM_SIZE)
                    return;
                writeWord(rdram, kArgs, handle);
                callScript(rdram, ctx, runtime, kSoundPlay, object);
            }
        };

        // ---- the screen ----------------------------------------------------

        std::string valueLabel(const settings::Option &option)
        {
            const std::string value = settings::current(option);
            const int index = choiceIndex(option, value);
            return index >= 0 ? option.choices[size_t(index)].label : value;
        }

        void setValue(const settings::Option &option, int step)
        {
            const int count = int(option.choices.size());
            int index = choiceIndex(option, settings::current(option));
            index = index < 0 ? 0 : (index + step + count) % count;
            const std::string value = option.choices[size_t(index)].value;
            if (!g_session.before.count(option.variable))
                g_session.before[option.variable] = settings::current(option);
            const bool now = settings::change(option, value);
            g_session.changed[option.variable] = value;
            g_session.restartNeeded = g_session.restartNeeded || !now;
        }

        void open()
        {
            g_session = Session();
            g_session.open = true;
            std::fprintf(stderr, "[pc-settings] the in-game screen opens\n");
        }

        void close(bool keep)
        {
            if (keep && !g_session.changed.empty())
            {
                std::vector<std::pair<std::string, std::string>> list(g_session.changed.begin(), g_session.changed.end());
                std::string error;
                if (!settings::save(list, error))
                    std::fprintf(stderr, "[pc-settings] not saved: %s\n", error.c_str());
            }
            else if (!keep)
            {
                // As the game's options screen: leaving without accepting
                // puts the values back.
                for (const auto &[variable, value] : g_session.before)
                    if (const settings::Option *option = settings::find(variable.c_str()))
                        settings::change(*option, value);
            }
            g_session.closing = keep ? 1 : 2;
            std::fprintf(stderr, "[pc-settings] the in-game screen closes (%s)\n", keep ? "accepted" : "left");
        }

        // New presses this frame, with a repeat for held up/down/left/right.
        uint16_t pressed(uint16_t held)
        {
            uint16_t fresh = uint16_t(held & ~g_session.previous);
            const uint16_t directions = held & (kUp | kDown | kLeft | kRight);
            if (directions && !(fresh & directions))
            {
                // Held: after 0.4 s, every 0.1 s (60 frames a second).
                if (++g_session.repeatFrames >= 24 && (g_session.repeatFrames - 24) % 6 == 0)
                    fresh |= directions;
            }
            else
            {
                g_session.repeatFrames = 0;
            }
            g_session.previous = held;
            return fresh;
        }
    }

    bool screenFrame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t object)
    {
        if (!g_session.open)
            open();
        Session &s = g_session;
        ++s.frame;

        // The controller (player 1: keyboard or the first gamepad).
        uint8_t pad[32] = {};
        uint16_t held = 0;
        if (input::read(0, pad))
            held = uint16_t(~(uint16_t(pad[2]) | uint16_t(pad[3]) << 8));
        // The press that opened the screen is not taken again.
        if (s.frame == 1u)
            s.previous = held;
        const uint16_t press = pressed(held);

        // Closed: nothing drawn until Cross and Triangle are up again.
        if (s.closing != 0)
        {
            if (held & (kCross | kTriangle))
                return true;
            s.open = false;
            return false;
        }
        const Draw draw{rdram, ctx, runtime, object};

        // The items of this page.
        std::vector<std::string> lines;
        std::vector<const settings::Option *> options;
        if (s.page < 0)
        {
            for (const char *section : sections())
                lines.emplace_back(section);
            lines.emplace_back("Accept Settings");
        }
        else
        {
            options = optionsOf(sections()[size_t(s.page)]);
            for (const settings::Option *option : options)
                lines.push_back(std::string(option->label) + ": " + valueLabel(*option));
        }
        const int count = int(lines.size());
        s.cursor = std::min(std::max(s.cursor, 0), count - 1);

        if (press & (kUp | kDown))
        {
            s.cursor = (press & kUp) ? (s.cursor + count - 1) % count : (s.cursor + 1) % count;
            draw.sound(kGlobalSoundMove);
        }
        if (s.page < 0)
        {
            if (press & kCross)
            {
                draw.sound(kGlobalSoundAccept);
                if (s.cursor < int(sections().size()))
                {
                    s.sectionCursor = s.cursor;
                    s.page = s.cursor;
                    s.cursor = 0;
                }
                else
                {
                    close(true);
                    return true;
                }
            }
            else if (press & kTriangle)
            {
                draw.sound(kGlobalSoundBack);
                close(false);
                return true;
            }
        }
        else
        {
            const settings::Option *option = options.empty() ? nullptr : options[size_t(s.cursor)];
            if (option && (press & (kRight | kCross | kLeft)))
            {
                setValue(*option, (press & kLeft) ? -1 : +1);
                draw.sound(kGlobalSoundMove);
            }
            if (press & kTriangle)
            {
                draw.sound(kGlobalSoundBack);
                s.cursor = s.sectionCursor;
                s.page = -1;
            }
        }
        // The lines again after a change (values, page).
        lines.clear();
        if (s.page < 0)
        {
            for (const char *section : sections())
                lines.emplace_back(section);
            lines.emplace_back("Accept Settings");
        }
        else
        {
            options = optionsOf(sections()[size_t(s.page)]);
            for (const settings::Option *option : options)
                lines.push_back(std::string(option->label) + ": " + valueLabel(*option));
        }

        // Draw, as the options screen does (findings/44 s.4).
        const float sx = globalFloat(rdram, kGlobalScaleX, 1.0f);
        const float sy = globalFloat(rdram, kGlobalScaleY, 448.0f / 480.0f);
        const float st = globalFloat(rdram, kGlobalTextScale, 1.0f);
        auto item = [&](float y, float scale, const std::string &text) {
            draw.scale(scale * st);
            draw.text(0.0f, (y - kItemRaise * scale) * sy, text);
        };
        draw.font(1);
        draw.scale(kTitleScale * st);
        draw.colour(1.0f, 1.0f, 1.0f);
        draw.text(kTitleX * sx, kTitleY * sy, s.page < 0 ? "PC Settings" : sections()[size_t(s.page)]);
        draw.font(0);
        // Six lines fit above the prompt; more stand closer together.
        const float step = lines.size() > 6u ? kStepY * 6.0f / float(lines.size()) : kStepY;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            // The selected item: yellow and larger.
            const bool selected = int(i) == s.cursor;
            if (selected)
                draw.colour(1.0f, 1.0f, 0.0f);
            else
                draw.colour(1.0f, 1.0f, 1.0f);
            item(kFirstY + step * float(i), selected ? kSelectedScale : kItemScale, lines[i]);
        }
        draw.colour(1.0f, 1.0f, 1.0f);
        if (s.page < 0 && s.restartNeeded)
            item(kFirstY + kStepY * float(lines.size()) + 10.0f, 0.9f, "Some changes need a restart of the game.");
        draw.scale(kItemScale * st);
        // "\x01" and "\x02" are the game's Cross and Triangle button icons.
        draw.text(kPromptX * sx, kPromptY * sy, s.page < 0 ? "\x02 Exit" : "\x02 Back");
        return true;
    }
}

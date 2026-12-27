// settings_file.cpp: the player's options in a text file, ben10_poe.ini, instead of environment variables.
//
// WHAT IT IS FOR
//   Every option of the port is an environment variable (BEN10_*), set by
//   hand or by a .bat file. A player needs a file to edit instead: this one
//   reads ben10_poe.ini and sets the matching variables before the port
//   reads any of them.
//
// THE FILE
//   One option per line, "name = value"; '#' or ';' starts a comment. A
//   name is either one of the short names below (widescreen, fps60, ...)
//   or a variable's own name (BEN10_...), for every other option
//   (docs/01-building.md lists them). An empty value leaves the option
//   alone. Where it is looked for, first found wins:
//     1. the file named by BEN10_SETTINGS;
//     2. ben10_poe.ini in the current folder;
//     3. ben10_poe.ini next to the executable.
//   When none exists, a commented one (every option off: the original
//   game) is written next to the executable, for the player to edit.
//
// PRIORITY
//   A variable already set in the environment wins over the file, so a
//   .bat file or a test can still choose. The log says what was taken
//   from the file ("[settings] ...").
//
// HOW IT HOOKS IN
//   A static object's constructor, which runs before main(): nothing in
//   the port or the runtime reads its variables before main() (they are
//   read when the runtime, the renderer and the game overrides start).
//   Compiled outside the unity batches (CMakeLists.txt): <windows.h>.

#include "settings/live_settings.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ben10::settings
{
    namespace fs = std::filesystem;

    // The short names (fullscreen, scale, ...) are the option list's
    // (live_settings.cpp), shared with the in-game PC Settings screen.

    const char *kDefaultFile =
        "# Protector of Earth Recomp: settings.\n"
        "# One option per line, name = value. Remove the '#' at the start of a line\n"
        "# to use it. With every line commented the game runs as on a PS2, except\n"
        "# for the anti-flicker blur (see no_flicker_blur).\n"
        "# A variable set in the environment (a .bat file) wins over this file.\n"
        "# Any other option: its variable's own name (BEN10_...), see docs/01-building.md.\n"
        "# In the game, \"PC Settings\" in the pause menu changes most of these while\n"
        "# playing and saves them here.\n"
        "\n"
        "# The renderer is the port's own (native). gpu (paraLLEl-GS) and cpu (the\n"
        "# CPU GS) are kept only for comparisons while developing the port.\n"
        "# renderer = gpu\n"
        "\n"
        "# Resolution as a multiple of the PS2's 640x448 ): 3 is 1920x1344.\n"
        "# scale = 3\n"
        "\n"
        "# Anti-aliasing: smaa smooths the edges of the picture (light); 2 and 4\n"
        "# draw 4 and 16 times the pixels and average them (a lot of GPU work).\n"
        "# antialiasing = smaa\n"
        "\n"
        "# Sharper textures at a higher scale.\n"
        "# mip_bias = auto\n"
        "\n"
        "# The PS2's anti-flicker blur (two lines blended, made for CRT TVs) is\n"
        "# off unless this is 0. Full colour: no 16-bit dithering.\n"
        "# no_flicker_blur = 0\n"
        "# full_colour = 1\n"
        "\n"
        "# Fast VU math, on unless this is 0: faster effect-heavy scenes, the VU\n"
        "# float math without the PS2's edge-case checks (results may differ\n"
        "# slightly from the PS2's). 0 is the exact PS2 math.\n"
        "# fast_vu_math = 0\n"
        "\n"
        "# 60 frames per second in the levels (1), and never falling back to 30 (0).\n"
        "# fps60 = 1\n"
        "# fps60_fallback = 1\n"
        "\n"
        "# The game's own 16:9 widescreen mode.\n"
        "# widescreen = 1\n"
        "\n"
        "# Skip the five logo movies at boot (the story movies still play).\n"
        "# skip_intro = 1\n"
        "\n"
        "# Borderless fullscreen (F11 switches), or the window's size.\n"
        "# fullscreen = 1\n"
        "# window = 1920x1080\n"
        "\n"
        "# A second gamepad as player 2's controller (co-op).\n"
        "# player2 = 1\n"
        "\n"
        "# Which gamepad (0-3, in the order they were connected) each player uses.\n"
        "# (players = 3 or 4 prepares two more controllers; the game itself has two.)\n"
        "# player1_gamepad = 0\n"
        "# player2_gamepad = 1\n"
        "\n"
        "# Controller vibration (on by default; 0 turns it off).\n"
        "# vibration = 0\n"
        "\n"
        "# The mouse cursor hides after this many milliseconds without moving it\n"
        "# (3000 by default; 0 never hides it).\n"
        "# cursor_hide = 0\n"
        "\n"
        "# Keys and gamepad buttons: key_<input> = keys (player 1), pad_<input> =\n"
        "# gamepad buttons (every player); none binds nothing. The launcher's\n"
        "# Controls page writes these; docs/01-building.md lists the names.\n"
        "# key_cross = X, Space\n"
        "# pad_cross = a\n"
        "\n"
        "# Wait for the display's refresh (on by default; 0: lower latency, may tear).\n"
        "# vsync = 0\n"
        "\n"
        "# Troubleshooting the picture: sdl draws with SDL's own renderer instead of\n"
        "# Vulkan; readback copies the native renderer's picture through the CPU.\n"
        "# presenter = sdl\n"
        "# gpu_presentation = readback\n"
        "\n"
        "# Where the memory cards are kept (default: saves/ in the game's folder).\n"
        "# save_folder = C:\\Games\\ben10_saves\n";

    std::string trim(const std::string &text)
    {
        size_t begin = 0;
        size_t end = text.size();
        while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
            ++begin;
        while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
            --end;
        return text.substr(begin, end - begin);
    }

    bool variableSet(const char *name)
    {
        const char *value = std::getenv(name);
        return value != nullptr && *value != '\0';
    }

    void setVariable(const std::string &name, const std::string &value)
    {
#ifdef _WIN32
        _putenv_s(name.c_str(), value.c_str());
#else
        setenv(name.c_str(), value.c_str(), 1);
#endif
    }

    fs::path findFile()
    {
        return fs::path(settings::filePath());
    }

    void writeDefault(const fs::path &file)
    {
        std::ofstream out(file, std::ios::binary);
        if (!out)
        {
            std::fprintf(stderr, "[settings] could not write %s; the options stay as the environment has them\n",
                         file.string().c_str());
            return;
        }
        out << kDefaultFile;
        std::fprintf(stderr, "[settings] wrote %s (every option off: edit it to choose)\n", file.string().c_str());
    }

    void load()
    {
        // What the environment set before the file: it wins over the file
        // (marked: settings::fromEnvironment; at the next start the
        // environment wins again over a value the PC Settings screen saved).
        for (const settings::Option &option : settings::options())
        {
            if (variableSet(option.variable))
                settings::markFromEnvironment(option.variable);
        }
        const fs::path file = findFile();
        if (file.empty())
            return;
        std::error_code ec;
        if (!fs::is_regular_file(file, ec))
        {
            if (std::getenv("BEN10_SETTINGS") == nullptr)
                writeDefault(file);
            else
                std::fprintf(stderr, "[settings] BEN10_SETTINGS names %s, which does not exist\n", file.string().c_str());
            return;
        }
        std::ifstream in(file, std::ios::binary);
        std::string line;
        int lineNumber = 0;
        int taken = 0;
        while (std::getline(in, line))
        {
            ++lineNumber;
            const size_t comment = line.find_first_of("#;");
            if (comment != std::string::npos)
                line.resize(comment);
            line = trim(line);
            if (line.empty())
                continue;
            const size_t equals = line.find('=');
            if (equals == std::string::npos)
            {
                std::fprintf(stderr, "[settings] %s line %d: no '=' (ignored)\n", file.string().c_str(), lineNumber);
                continue;
            }
            const std::string name = trim(line.substr(0, equals));
            const std::string value = trim(line.substr(equals + 1));
            if (value.empty())
                continue;
            std::string variable = settings::variableForKey(name);
            if (variable.empty() && name.rfind("BEN10_", 0) == 0)
                variable = name;
            if (variable.empty())
            {
                std::fprintf(stderr, "[settings] %s line %d: unknown option '%s' (ignored)\n",
                             file.string().c_str(), lineNumber, name.c_str());
                continue;
            }
            if (variableSet(variable.c_str()))
            {
                std::fprintf(stderr, "[settings] %s: the environment's value is kept (%s)\n", name.c_str(), variable.c_str());
                continue;
            }
            setVariable(variable, value);
            ++taken;
            std::fprintf(stderr, "[settings] %s = %s (%s)\n", name.c_str(), value.c_str(), variable.c_str());
        }
        std::fprintf(stderr, "[settings] %d option(s) from %s\n", taken, file.string().c_str());
    }

    struct Loader
    {
        Loader() { load(); }
    };
    const Loader g_loader;
}

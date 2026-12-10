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

    constexpr const char *kFileName = "ben10_poe.ini";

    // Short names for the options a player is most likely to change.
    struct ShortName
    {
        const char *name;
        const char *variable;
    };
    constexpr ShortName kShortNames[] = {
        {"widescreen", "BEN10_WIDESCREEN"},                 // findings/36
        {"aspect", "BEN10_ASPECT"},                         // findings/36: "source" for the pixels' 10:7
        {"fps60", "BEN10_60FPS"},                           // findings/35
        {"fps60_fallback", "BEN10_60FPS_FALLBACK"},         // findings/35: 0 never falls back to 30
        {"renderer", "BEN10_GS_GPU"},                       // native, gpu (paraLLEl-GS), cpu
        {"scale", "BEN10_NATIVE_SCALE"},                    // findings/34: resolution as a multiple of 640x448
        {"antialiasing", "BEN10_NATIVE_SSAA"},              // findings/34
        {"mip_bias", "BEN10_NATIVE_MIP_BIAS"},              // findings/34: auto = sharper textures at a higher scale
        {"no_flicker_blur", "BEN10_NATIVE_SHARP"},          // findings/34: one CRT circuit
        {"full_colour", "BEN10_NATIVE_FULL_COLOUR"},        // findings/34: no 16-bit dithering
        {"fullscreen", "BEN10_FULLSCREEN"},                 // findings/32
        {"window", "BEN10_WINDOW"},                         // findings/32: e.g. 1920x1080
        {"present_filter", "BEN10_PRESENT_FILTER"},         // findings/32: nearest or bilinear
        {"save_folder", "BEN10_SAVE_DIR"},                  // src/saves/save_location.cpp
        {"fps_log", "BEN10_FPS_LOG"},                       // findings/35
        {"player2", "BEN10_PLAYER2"},                       // src/overrides/second_player.cpp
        {"players", "BEN10_PLAYERS"},                       // src/input/players.cpp: 1-4 controllers
        {"player1_gamepad", "BEN10_PLAYER1_GAMEPAD"},       // which host gamepad (0-3) each player uses
        {"player2_gamepad", "BEN10_PLAYER2_GAMEPAD"},
        {"player3_gamepad", "BEN10_PLAYER3_GAMEPAD"},
        {"player4_gamepad", "BEN10_PLAYER4_GAMEPAD"},
        {"vibration", "BEN10_VIBRATION"},                   // src/overrides/vibration.cpp: 0 = off
        {"vsync", "BEN10_VSYNC"},                           // findings/38: 0 = no wait for the display
        {"presenter", "BEN10_PRESENTER"},                   // findings/38: sdl = SDL's 2D renderer
        {"gpu_presentation", "BEN10_NATIVE_PRESENT"},       // findings/37: readback = copy back
    };

    const char *kDefaultFile =
        "# Protector of Earth Recomp: settings.\n"
        "# One option per line, name = value. Remove the '#' at the start of a line\n"
        "# to use it. With every line commented the game runs as on a PS2.\n"
        "# A variable set in the environment (a .bat file) wins over this file.\n"
        "# Any other option: its variable's own name (BEN10_...), see docs/01-building.md.\n"
        "\n"
        "# The renderer: native (the port's own, any resolution), gpu (paraLLEl-GS), cpu.\n"
        "# renderer = native\n"
        "\n"
        "# Resolution as a multiple of the PS2's 640x448 (native renderer): 3 is 1920x1344.\n"
        "# scale = 3\n"
        "\n"
        "# Anti-aliasing (native renderer): 2 draws at twice the scale and averages.\n"
        "# antialiasing = 2\n"
        "\n"
        "# Sharper textures at a higher scale (native renderer).\n"
        "# mip_bias = auto\n"
        "\n"
        "# No anti-flicker blur, full colour (native renderer).\n"
        "# no_flicker_blur = 1\n"
        "# full_colour = 1\n"
        "\n"
        "# 60 frames per second in the levels (1), and never falling back to 30 (0).\n"
        "# fps60 = 1\n"
        "# fps60_fallback = 1\n"
        "\n"
        "# The game's own 16:9 widescreen mode.\n"
        "# widescreen = 1\n"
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

    std::string lower(std::string text)
    {
        for (char &c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }

    fs::path executableFolder()
    {
#ifdef _WIN32
        std::wstring buffer(32768, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0 || length >= buffer.size())
            return {};
        buffer.resize(length);
        return fs::path(buffer).parent_path();
#else
        std::error_code ec;
        const fs::path self = fs::read_symlink("/proc/self/exe", ec);
        return ec ? fs::path() : self.parent_path();
#endif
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
        std::error_code ec;
        if (const char *chosen = std::getenv("BEN10_SETTINGS"); chosen && *chosen)
            return fs::path(chosen);
        const fs::path here = fs::current_path(ec) / kFileName;
        if (!ec && fs::is_regular_file(here, ec))
            return here;
        const fs::path folder = executableFolder();
        if (folder.empty())
            return {};
        return folder / kFileName;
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
            std::string variable;
            for (const ShortName &shortName : kShortNames)
            {
                if (lower(name) == shortName.name)
                    variable = shortName.variable;
            }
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

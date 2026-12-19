// live_settings.cpp: the option list, appliers and saving (see
// live_settings.h, findings/41).
//
// Compiled on its own (library ben10_settings): <windows.h> for the
// executable's folder and _putenv_s.

#include "settings/live_settings.h"

#include "input/controls.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ben10::settings
{
    namespace fs = std::filesystem;

    namespace
    {
        constexpr const char *kFileName = "ben10_poe.ini";

        // The list. label == nullptr: a file-only option (still a short
        // name for the parser). The menu shows the rest, by section, in
        // this order. Defaults are what the port does with the variable
        // unset (the original game's behaviour, AGENTS.md s.6).
        const std::vector<Option> &table()
        {
            // Local, like the list: the list is first used by other files'
            // static constructors (settings_file.cpp's loader), before this
            // file's namespace-scope objects would be made.
            const std::vector<Choice> kOnOff = {{"0", "Off"}, {"1", "On"}};
            const std::vector<Choice> kOnOffDefaultOn = {{"1", "On"}, {"0", "Off"}};
            static const std::vector<Option> list = [&] {
                std::vector<Option> l = {
                    // Display
                    {"fullscreen", "BEN10_FULLSCREEN", "Display", "Fullscreen", "Borderless, at the desktop's resolution (F11 also switches)", "0", kOnOff},
                    {"vsync", "BEN10_VSYNC", "Display", "Vertical Sync", "Off: lower latency, the picture may tear", "1", kOnOffDefaultOn},
                    {"present_filter", "BEN10_PRESENT_FILTER", "Display", "Picture", "How the picture is stretched to the window", "auto",
                     {{"auto", "Automatic"}, {"nearest", "Sharp"}, {"linear", "Smooth"}}},
                    {"widescreen", "BEN10_WIDESCREEN", "Display", "Widescreen", "The game's own 16:9 mode", "0", kOnOff},
                    {"fps60", "BEN10_60FPS", "Display", "60 FPS", "The levels at 60 fps (30 when the PC cannot keep up)", "0", kOnOff},
                    {"aspect", "BEN10_ASPECT", "Display", nullptr, nullptr, "", {}},
                    {"window", "BEN10_WINDOW", "Display", nullptr, nullptr, "", {}},
                    {"fps60_fallback", "BEN10_60FPS_FALLBACK", "Display", nullptr, nullptr, "", {}},
                    {"fps_log", "BEN10_FPS_LOG", "Display", nullptr, nullptr, "", {}},
                    // Graphics
                    // The native renderer is the game's renderer (findings/51);
                    // paraLLEl-GS (gpu) and the CPU GS (cpu) stay for
                    // comparisons and are no longer in the menu.
                    {"renderer", "BEN10_GS_GPU", "Graphics", nullptr, nullptr, "native", {}},
                    {"scale", "BEN10_NATIVE_SCALE", "Graphics", "Resolution", "The screen's, or a multiple of the PS2's 640x448", "1",
                     {{"screen", "Screen"}, {"1", "1x"}, {"2", "2x"}, {"3", "3x"}, {"4", "4x"}, {"6", "6x"}}},
                    {"antialiasing", "BEN10_NATIVE_SSAA", "Graphics", "Anti-Aliasing", "Draws larger and averages", "1",
                     {{"1", "Off"}, {"2", "2x2"}, {"4", "4x4"}}},
                    {"mip_bias", "BEN10_NATIVE_MIP_BIAS", "Graphics", "Sharp Textures", "At a higher resolution", "0",
                     {{"0", "Off"}, {"auto", "On"}}},
                    // Off by default and not in the menu (the maintainer's
                    // choice, 2026-12-18): the PS2's two-line blend was made to
                    // hide interlace flicker on a CRT; on a PC screen at a
                    // higher resolution it only blurs and doubles the picture.
                    // "no_flicker_blur = 0" in the .ini brings it back.
                    {"no_flicker_blur", "BEN10_NATIVE_SHARP", "Graphics", nullptr, nullptr, "", {}},
                    {"full_colour", "BEN10_NATIVE_FULL_COLOUR", "Graphics", "Full Colour", "No 16-bit dithering", "0", kOnOff},
                    // On by default (decision D22, the maintainer's choice).
                    {"fast_vu_math", "BEN10_VU_FAST_MATH", "Graphics", "Fast VU Math",
                     "Faster effects; may differ slightly from the PS2 (next start)", "1", kOnOffDefaultOn},
                    {"presenter", "BEN10_PRESENTER", "Graphics", nullptr, nullptr, "", {}},
                    {"gpu_presentation", "BEN10_NATIVE_PRESENT", "Graphics", nullptr, nullptr, "", {}},
                    // Controls
                    {"vibration", "BEN10_VIBRATION", "Controls", "Vibration", nullptr, "1", kOnOffDefaultOn},
                    {"player2", "BEN10_PLAYER2", "Controls", "Second Player", "A second gamepad as player 2's controller (co-op)", "0", kOnOff},
                    {"player1_gamepad", "BEN10_PLAYER1_GAMEPAD", "Controls", "Player 1 Pad", "In the order they were connected", "0",
                     {{"0", "Pad 1"}, {"1", "Pad 2"}, {"2", "Pad 3"}, {"3", "Pad 4"}}},
                    {"player2_gamepad", "BEN10_PLAYER2_GAMEPAD", "Controls", "Player 2 Pad", "In the order they were connected", "1",
                     {{"0", "Pad 1"}, {"1", "Pad 2"}, {"2", "Pad 3"}, {"3", "Pad 4"}}},
                    // findings/62 s.1: the cursor over the window hides when the
                    // mouse is idle (src/input/cursor_hide.cpp).
                    {"cursor_hide", "BEN10_CURSOR_HIDE_MS", "Controls", "Hide Mouse", "After 3 seconds without moving it", "3000",
                     {{"3000", "On"}, {"0", "Off"}}},
                    {"players", "BEN10_PLAYERS", "Controls", nullptr, nullptr, "", {}},
                    {"player3_gamepad", "BEN10_PLAYER3_GAMEPAD", "Controls", nullptr, nullptr, "", {}},
                    {"player4_gamepad", "BEN10_PLAYER4_GAMEPAD", "Controls", nullptr, nullptr, "", {}},
                    {"save_folder", "BEN10_SAVE_DIR", "Controls", nullptr, nullptr, "", {}},
                };
                // The remappable controls (src/input/controls.h, findings/62
                // s.2): key_<id> and pad_<id>, file only (the launcher's
                // Controls page writes them), read at the start.
                for (const controls::Control &c : controls::kControls)
                {
                    l.push_back({c.keyName, c.keyVar, "Controls", nullptr, nullptr, "", {}});
                    l.push_back({c.padName, c.padVar, "Controls", nullptr, nullptr, "", {}});
                }
                return l;
            }();
            return list;
        }

        // Appliers and the environment-origin set. Registrations come from
        // other files' static constructors (before main()), in no defined
        // order relative to this file's: the containers are made on first
        // use; the mutex and the atomic are constant-initialised.
        std::mutex g_lock;

        std::map<std::string, Applier> &appliers()
        {
            static std::map<std::string, Applier> map;
            return map;
        }

        std::set<std::string> &environmentSet()
        {
            static std::set<std::string> set;
            return set;
        }

        std::string lower(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return text;
        }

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

        void setVariable(const char *name, const std::string &value)
        {
#ifdef _WIN32
            _putenv_s(name, value.c_str());
#else
            setenv(name, value.c_str(), 1);
#endif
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

        // The option a file line sets ("key = value", "# key = value"):
        // the option and whether the line is commented. Null when none.
        const Option *optionOfLine(const std::string &line, bool &commented)
        {
            std::string text = trim(line);
            commented = false;
            while (!text.empty() && (text[0] == '#' || text[0] == ';'))
            {
                commented = true;
                text = trim(text.substr(1));
            }
            const size_t equals = text.find('=');
            if (equals == std::string::npos)
                return nullptr;
            const std::string name = trim(text.substr(0, equals));
            if (name.empty() || name.find(' ') != std::string::npos)
                return nullptr; // prose in a comment, not an option line
            for (const Option &option : table())
            {
                if (lower(name) == option.key || name == option.variable)
                    return &option;
            }
            return nullptr;
        }
    }

    const std::vector<Option> &options()
    {
        return table();
    }

    const Option *find(const char *variable)
    {
        for (const Option &option : table())
        {
            if (std::strcmp(option.variable, variable) == 0)
                return &option;
        }
        return nullptr;
    }

    std::string current(const Option &option)
    {
        const char *value = std::getenv(option.variable);
        return value && *value ? std::string(value) : std::string(option.byDefault);
    }

    bool change(const Option &option, const std::string &value)
    {
        // The variable first: an applier (or a part reading it later)
        // sees the new value.
        setVariable(option.variable, value);
        Applier applier = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            const auto it = appliers().find(option.variable);
            if (it != appliers().end())
                applier = it->second;
        }
        const bool now = applier && applier(value);
        std::fprintf(stderr, "[pc-settings] %s = %s (%s)%s\n", option.key, value.c_str(), option.variable,
                     now ? "" : ": from the next start");
        return now;
    }

    void registerApplier(const char *variable, Applier applier)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        appliers()[variable] = applier;
    }

    bool live(const Option &option)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        return appliers().count(option.variable) != 0;
    }

    void markFromEnvironment(const char *variable)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        environmentSet().insert(variable);
    }

    bool fromEnvironment(const Option &option)
    {
        std::lock_guard<std::mutex> lock(g_lock);
        return environmentSet().count(option.variable) != 0;
    }

    std::string filePath()
    {
        std::error_code ec;
        if (const char *chosen = std::getenv("BEN10_SETTINGS"); chosen && *chosen)
            return chosen;
        const fs::path here = fs::current_path(ec) / kFileName;
        if (!ec && fs::is_regular_file(here, ec))
            return here.string();
        const fs::path folder = executableFolder();
        if (folder.empty())
            return {};
        return (folder / kFileName).string();
    }

    bool save(const std::vector<std::pair<std::string, std::string>> &changes, std::string &error)
    {
        const std::string path = filePath();
        if (path.empty())
        {
            error = "the settings file's folder is unknown";
            return false;
        }

        // The file's lines (none when it does not exist yet).
        std::vector<std::string> lines;
        {
            std::ifstream in(path, std::ios::binary);
            std::string line;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                lines.push_back(line);
            }
        }

        for (const auto &[variable, value] : changes)
        {
            const Option *option = find(variable.c_str());
            if (!option)
                continue;
            const std::string newLine = std::string(option->key) + " = " + value;
            // An uncommented line for the option wins over a commented one
            // (the default file has every option commented).
            int uncommented = -1;
            int commentedLine = -1;
            for (size_t i = 0; i < lines.size(); ++i)
            {
                bool commented = false;
                if (optionOfLine(lines[i], commented) != option)
                    continue;
                if (!commented && uncommented < 0)
                    uncommented = int(i);
                if (commented && commentedLine < 0)
                    commentedLine = int(i);
            }
            if (uncommented >= 0)
                lines[size_t(uncommented)] = newLine;
            else if (commentedLine >= 0)
                lines.insert(lines.begin() + commentedLine + 1, newLine);
            else
                lines.push_back(newLine);
        }

        // Written next to the file, then put in its place; the old file
        // stays as .bak.
        std::error_code ec;
        const fs::path target(path);
        const fs::path temporary = target.string() + ".new";
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out)
            {
                error = "cannot write " + temporary.string();
                return false;
            }
#ifdef _WIN32
            const char *newline = "\r\n";
#else
            const char *newline = "\n";
#endif
            for (const std::string &line : lines)
                out << line << newline;
            if (!out)
            {
                error = "writing " + temporary.string() + " failed";
                return false;
            }
        }
        if (fs::exists(target, ec))
            fs::copy_file(target, target.string() + ".bak", fs::copy_options::overwrite_existing, ec);
        fs::rename(temporary, target, ec);
        if (ec)
        {
            error = "cannot replace " + target.string() + ": " + ec.message();
            return false;
        }
        std::fprintf(stderr, "[pc-settings] saved %zu option(s) to %s\n", changes.size(), target.string().c_str());
        return true;
    }

    namespace
    {
        std::atomic<bool> g_automaticLinear{false};
    }

    void setAutomaticFilter(bool linear)
    {
        g_automaticLinear.store(linear, std::memory_order_relaxed);
    }

    bool automaticFilter()
    {
        return g_automaticLinear.load(std::memory_order_relaxed);
    }

    std::string variableForKey(const std::string &key)
    {
        const std::string name = lower(key);
        for (const Option &option : table())
        {
            if (name == option.key)
                return option.variable;
        }
        return {};
    }
}

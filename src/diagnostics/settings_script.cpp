// settings_script.cpp: tools: PC Settings changes at chosen VBlanks, for testing the live options (findings/49).
//
// WHAT IT IS FOR
//   The PC Settings menu changes options while the game runs
//   (settings::change: the variable, then the option's applier). Driving the
//   menu by key presses in a test is slow and fragile; this makes the same
//   calls at given VBlanks:
//     BEN10_SETTINGS_SCRIPT=<vblank>:<VARIABLE>=<value>;<vblank>:...
//   e.g. "1800:BEN10_GS_GPU=native;2400:BEN10_WIDESCREEN=1"; or
//     BEN10_SETTINGS_FILE=<file>
//   whose "<VARIABLE>=<value>" lines are applied each time the file changes
//   (checked every 30 VBlanks), for a test that waits for a scene. Each change is
//   logged by live_settings.cpp ("[pc-settings] ... (from the next start)"
//   when the option has no applier). Nothing is saved to ben10_poe.ini.
//
// HOW IT HOOKS IN
//   The game's VBlank handler (0x0012E5F8) is wrapped: the original runs,
//   then the changes whose VBlank has come, on the game thread (where the
//   menu's own changes run too: inside the game's code).

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "settings/live_settings.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ben10::settings_script
{
    namespace
    {
        constexpr uint32_t kVBlankHandler = 0x0012E5F8u; // the game's VBlank handler (src/diagnostics/frame_rate.cpp)

        struct Step
        {
            uint64_t vblank = 0;
            std::string variable;
            std::string value;
        };

        std::vector<Step> g_steps;
        size_t g_next = 0;
        uint64_t g_vblanks = 0;
        PS2Runtime::RecompiledFunction g_original = nullptr;
        std::string g_file;
        std::filesystem::file_time_type g_fileStamp{};

        void change(const std::string &variable, const std::string &value)
        {
            if (const settings::Option *option = settings::find(variable.c_str()))
            {
                std::fprintf(stderr, "[settings-script] VBlank %llu: %s = %s\n", static_cast<unsigned long long>(g_vblanks),
                             variable.c_str(), value.c_str());
                (void)settings::change(*option, value);
            }
            else
            {
                std::fprintf(stderr, "[settings-script] %s is not a PC Settings option\n", variable.c_str());
            }
        }

        void readFile()
        {
            std::error_code error;
            const auto stamp = std::filesystem::last_write_time(g_file, error);
            if (error || stamp == g_fileStamp)
                return;
            g_fileStamp = stamp;
            std::ifstream in(g_file);
            std::string line;
            while (std::getline(in, line))
            {
                const size_t equals = line.find('=');
                if (equals != std::string::npos && equals > 0)
                    change(line.substr(0, equals), line.substr(equals + 1));
            }
        }

        void vblank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            g_original(rdram, ctx, runtime);
            ++g_vblanks;
            if (!g_file.empty() && (g_vblanks % 30u) == 0u)
                readFile();
            while (g_next < g_steps.size() && g_steps[g_next].vblank <= g_vblanks)
            {
                const Step &step = g_steps[g_next++];
                change(step.variable, step.value);
            }
        }

        void apply(PS2Runtime &runtime)
        {
            const char *script = std::getenv("BEN10_SETTINGS_SCRIPT");
            if (const char *file = std::getenv("BEN10_SETTINGS_FILE"); file && *file)
            {
                g_file = file;
                std::error_code error;
                g_fileStamp = std::filesystem::last_write_time(g_file, error); // only later changes count
            }
            if ((!script || !*script) && g_file.empty())
                return;
            std::string text = script ? script : "";
            size_t at = 0;
            while (at < text.size())
            {
                size_t end = text.find(';', at);
                if (end == std::string::npos)
                    end = text.size();
                const std::string item = text.substr(at, end - at);
                const size_t colon = item.find(':');
                const size_t equals = item.find('=');
                if (colon != std::string::npos && equals != std::string::npos && equals > colon)
                {
                    Step step;
                    step.vblank = std::strtoull(item.substr(0, colon).c_str(), nullptr, 10);
                    step.variable = item.substr(colon + 1, equals - colon - 1);
                    step.value = item.substr(equals + 1);
                    g_steps.push_back(step);
                }
                at = end + 1;
            }
            g_original = runtime.lookupFunction(kVBlankHandler);
            if (!g_original || (g_steps.empty() && g_file.empty()))
                return;
            runtime.replaceFunction(kVBlankHandler, &vblank);
            std::fprintf(stderr, "[settings-script] %zu change(s) scheduled (BEN10_SETTINGS_SCRIPT)%s%s\n", g_steps.size(),
                         g_file.empty() ? "" : "; changes from ", g_file.c_str());
        }
    }
}

// The registration's line number names its descriptor: unique across src/.



PS2_REGISTER_GAME_OVERRIDE("PC Settings changes at chosen VBlanks (BEN10_SETTINGS_SCRIPT, tools)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::settings_script::apply);

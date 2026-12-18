// version.cpp: the port's version in the log and in the window's title.
//
// WHAT IT IS FOR
//   A bug report needs to say which build it came from. The log's first
//   line and the window's title carry the version (VERSION.txt) and the
//   source's commit, both read by CMake when the build is configured
//   (BEN10_VERSION_TEXT and BEN10_COMMIT, given to this file only, so the
//   other sources' flags and objects do not change with each commit).
//
// HOW IT HOOKS IN
//   The log line: a static object's constructor, before main(). The title:
//   a game override, applied by PS2Runtime::loadELF on the main thread,
//   after the runtime created the window (PS2Runtime::initialize).

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "ps2_host_backend.h"

#if defined(PS2X_HOST_SDL3)
#include <SDL3/SDL_video.h>
#endif

#include <cstdio>
#include <string>

#ifndef BEN10_VERSION_TEXT
#define BEN10_VERSION_TEXT "unknown"
#endif
#ifndef BEN10_COMMIT
#define BEN10_COMMIT ""
#endif

namespace ben10::version
{
    std::string text()
    {
        std::string v = BEN10_VERSION_TEXT;
        const std::string commit = BEN10_COMMIT;
        if (!commit.empty())
            v += " (" + commit + ")";
        return v;
    }

    struct Logger
    {
        Logger() { std::fprintf(stderr, "[version] Protector of Earth Recomp %s\n", text().c_str()); }
    };
    const Logger g_logger;

    void apply(PS2Runtime &)
    {
#if defined(PS2X_HOST_SDL3)
        if (SDL_Window *window = ps2HostWindow())
        {
            const std::string title = "Ben 10: Protector of Earth Recomp " + text();
            SDL_SetWindowTitle(window, title.c_str());
        }
#endif
    }
}

PS2_REGISTER_GAME_OVERRIDE("Version in the window's title", "SLUS_216.61", 0x00100008u, 0u, &ben10::version::apply);

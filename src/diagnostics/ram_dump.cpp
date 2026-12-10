// ram_dump.cpp: copies of the EE's RAM on request, to find the game's state by comparison (tools).
//
// WHAT IT IS FOR
//   Finding where the game keeps a piece of state (is it paused, which
//   menu is open) without knowing its code: save the RAM in two states,
//   compare (tools/analyzer/ram_diff.py).
//
// HOW
//   With BEN10_RAM_DUMP=<folder>, a thread looks every 100 ms for the file
//   <folder>/request. When it appears, the 32 MB of EE RAM are written to
//   <folder>/ram_<n>.bin (n = 1, 2, ...) and the request file is removed;
//   the log says which VBlank-time it was ([ram-dump] lines). The copy is
//   taken while the game runs: a word may change during it, which does not
//   matter for flags that hold for seconds. Off by default; the files are
//   the game's memory (never commit them, AGENTS.md s.2).

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "runtime/ps2_memory.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>

namespace ben10::ram_dump
{
    namespace
    {
        void apply(PS2Runtime &runtime)
        {
            const char *folder = std::getenv("BEN10_RAM_DUMP");
            if (!folder || !*folder)
                return;
            const std::filesystem::path dir(folder);
            std::error_code error;
            std::filesystem::create_directories(dir, error);
            std::fprintf(stderr, "[ram-dump] on: create %s to save the EE RAM\n", (dir / "request").string().c_str());
            PS2Runtime *rt = &runtime;
            std::thread([dir, rt] {
                unsigned count = 0;
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    std::error_code e;
                    if (!std::filesystem::exists(dir / "request", e))
                        continue;
                    std::filesystem::remove(dir / "request", e);
                    const std::filesystem::path out = dir / ("ram_" + std::to_string(++count) + ".bin");
                    if (std::FILE *f = std::fopen(out.string().c_str(), "wb"))
                    {
                        std::fwrite(rt->memory().getRDRAM(), 1, PS2_RAM_SIZE, f);
                        std::fclose(f);
                        std::fprintf(stderr, "[ram-dump] %s\n", out.string().c_str());
                    }
                }
            }).detach();
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("EE RAM copies on request (BEN10_RAM_DUMP)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::ram_dump::apply);

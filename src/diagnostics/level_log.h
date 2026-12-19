// level_log.h: per-level sections and summaries in the log (level_log.cpp).

#pragma once

#include <string>

namespace ben10::level_log
{
    // The game opened one of its level files: `name` is the file's code
    // ("32_01"), `file` its name on disc ("32_01.pss"). Called by the
    // game's debug print (game_debug_print.cpp) on the game thread.
    void onOpen(const std::string &name, const std::string &file);
}

// memory_card_native.h: the game's memory card functions as the port answers
// them (memory_card_native.cpp, findings/78), as a list for the binding and
// for tests/runtime/test_memory_card.cpp.

#pragma once

#include "ps2_runtime.h"

#include <cstdint>
#include <span>

namespace ben10::saves
{
    struct CardFunction
    {
        uint32_t address; // in SLUS_216.61, findings/18 s.2
        const char *name; // PS2Recomp's handler for the same function
        PS2Runtime::RecompiledFunction function;
    };
    std::span<const CardFunction> cardFunctions();

    // Only for the tests: what is in memory is gone, as after the program's
    // end. Nothing on the disk changes.
    void forgetCards();
}

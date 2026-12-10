// guest_ram.h: the port's own corner of the PS2's RAM, and small helpers
// to read and write guest memory through the runtime's accessors.
//
// WHY A CORNER OF GUEST RAM
//   The port's in-game menus (pause_pc_settings.cpp) add script code and
//   text objects that the game's script interpreter must read as if they
//   were the game's own: they have to live in EE RAM. 0x000C0000-0x000FFFFF
//   is below the game's load address (0x00100000) and above the runtime's
//   kernel area (0x00020000-0x0007FFFF, ps2_kernel_ram.h); it stayed zero
//   in every RAM copy taken in menus and levels (findings/42 s.5).
//
// Layout (offsets from kBase):
//   0x00000  the pause item's GameText (10 languages x 8 bytes) and its text
//   0x00F00  the pause strat's slots 0x17-0x1F, kept while the screen is
//            open (pause_pc_settings.cpp)
//   0x01000  argument slots for the script functions the screen calls
//   0x01100  the screen's GameText objects and their text (pc_settings_screen.cpp)
//   0x10000  script blocks (bytecode)

#pragma once

#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"

#include <cstdint>
#include <cstring>
#include <string>

namespace ben10::menus
{
    constexpr uint32_t kBase = 0x000C0000u;
    constexpr uint32_t kEnd = 0x00100000u;
    constexpr uint32_t kTextArea = kBase;
    constexpr uint32_t kTextAreaEnd = kBase + 0x10000u;
    constexpr uint32_t kCodeArea = kBase + 0x10000u;
    constexpr uint32_t kCodeAreaEnd = kEnd;

    inline uint32_t readWord(const uint8_t *rdram, uint32_t address)
    {
        const uint8_t *p = getConstMemPtr(rdram, address);
        uint32_t value = 0;
        if (p)
            std::memcpy(&value, p, sizeof(value));
        return value;
    }

    inline void writeWord(uint8_t *rdram, uint32_t address, uint32_t value)
    {
        if (uint8_t *p = getMemPtr(rdram, address))
            std::memcpy(p, &value, sizeof(value));
    }

    inline float readFloat(const uint8_t *rdram, uint32_t address)
    {
        const uint32_t bits = readWord(rdram, address);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    inline void writeFloat(uint8_t *rdram, uint32_t address, float value)
    {
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        writeWord(rdram, address, bits);
    }

    // A zero-terminated guest string (at most `limit` bytes; empty when the
    // address is not readable RAM).
    inline std::string readString(const uint8_t *rdram, uint32_t address, size_t limit = 128)
    {
        std::string text;
        for (size_t i = 0; i < limit; ++i)
        {
            const uint8_t *p = getConstMemPtr(rdram, address + uint32_t(i));
            if (!p || *p == 0)
                break;
            text.push_back(char(*p));
        }
        return text;
    }

    inline void writeString(uint8_t *rdram, uint32_t address, const std::string &text)
    {
        for (size_t i = 0; i <= text.size(); ++i)
            if (uint8_t *p = getMemPtr(rdram, address + uint32_t(i)))
                *p = i < text.size() ? uint8_t(text[i]) : 0u;
    }
}

// Imported from PS2Recomp (include/runtime/ps2_vu1_lower_inl.h, as patched by
// patches/ps2recomp/0001-0074) by tools/vu_core_import (findings/21 s.35):
// the port's own VU model, GPL-3.0. Changed here from now on.
#ifndef BEN10_VU_CORE_LOWER_INL_H
#define BEN10_VU_CORE_LOWER_INL_H

// The VU lower executor, inline, as Core::execLowerInline. Not
// included by vu/core/vu_core.h (it needs the memory and GIF headers):
// src/lib/vu/ps2_vu1_lower.cpp builds the interpreter's out-of-line
// execLower from it, and translated VU1 code includes it to build one
// function per distinct lower word. Moved from src/lib/vu/ps2_vu1_lower.cpp
// (field helpers renamed). Like the upper executor it is a template on the
// instruction: execLowerT<false, 0>(word, ...) is the interpreter,
// execLowerT<true, W>(W, ...) a word known at build time, with every opcode
// case under `if constexpr` so that only the word's own case is compiled
// (vu/core/vu_core_upper_inl.h explains why).

#include "vu/core/vu_core.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"

#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
namespace ben10::vu
{

namespace ps2_vu1_lower_detail
{
    constexpr bool valueIn(uint32_t value, std::initializer_list<uint32_t> values)
    {
        for (uint32_t v : values)
            if (v == value)
                return true;
        return false;
    }
    // Bits 31:25 select the opcode; in the lower-special group (0x40) bits
    // 5:0, and for 0x3C-0x3F there the special selector.
    constexpr uint32_t lowerOpHi(uint32_t word) { return (word >> 25) & 0x7Fu; }
    constexpr uint32_t lowerFunct(uint32_t word) { return word & 0x3Fu; }
    constexpr uint32_t lowerFunct2(uint32_t word) { return (word & 0x3u) | ((word >> 4) & 0x7Cu); }

    // The field helpers of src/lib/vu/ps2_vu1_detail.h under other names
    // (FT, FS... clash with macros of ps2xRecomp's instructions.h).
    inline uint8_t fieldFt(uint32_t i) { return (uint8_t)((i >> 16) & 0x1F); }
    inline uint8_t fieldFs(uint32_t i) { return (uint8_t)((i >> 11) & 0x1F); }
    inline uint8_t fieldVit(uint32_t i) { return (uint8_t)((i >> 16) & 0xF); }
    inline uint8_t fieldVis(uint32_t i) { return (uint8_t)((i >> 11) & 0xF); }
    inline uint8_t fieldVid(uint32_t i) { return (uint8_t)((i >> 6) & 0xF); }
    inline int16_t fieldImm11(uint32_t i) { return (int16_t)(int32_t)((int32_t)(i << 21) >> 21); }
}

namespace ps2_vu1_lower_detail
{
    inline float vuEatan(float value)
    {
        constexpr float coefficients[] = {
            0.999999344348907f,
            -0.333298563957214f,
            0.199465364217758f,
            -0.13085337519646f,
            0.096420042216778f,
            -0.055909886956215f,
            0.021861229091883f,
            -0.004054057877511f};
        constexpr float quarterPi = 0.785398185253143f;

        const float squared = value * value;
        float polynomial = coefficients[7];
        for (int index = 6; index >= 0; --index)
            polynomial = coefficients[index] + squared * polynomial;
        return quarterPi + value * polynomial;
    }

    inline float vuEsin(float value)
    {
        constexpr float coefficients[] = {
            1.0f,
            -0.166666567325592f,
            0.008333025500178f,
            -0.000198074136279f,
            0.000002601886990f};

        const float squared = value * value;
        float polynomial = coefficients[4];
        for (int index = 3; index >= 0; --index)
            polynomial = coefficients[index] + squared * polynomial;
        return value * polynomial;
    }

    inline float vuEexp(float value)
    {
        constexpr float coefficients[] = {
            0.249998688697815f,
            0.031257584691048f,
            0.002591371303424f,
            0.000171562001924f,
            0.000005430199963f,
            0.000000690600018f};

        float polynomial = coefficients[5];
        for (int index = 4; index >= 0; --index)
            polynomial = coefficients[index] + value * polynomial;
        polynomial = 1.0f + value * polynomial;
        polynomial *= polynomial;
        polynomial *= polynomial;
        return polynomial != 0.0f ? 1.0f / polynomial : std::numeric_limits<float>::max();
    }
}

// True when the case with these opcodes is to be compiled: always in the
// interpreter (kConst false), only the known word's own case otherwise.
#define BEN10_VU_LOWER_CASE(...) \
    (!kConst || ps2_vu1_lower_detail::valueIn(ps2_vu1_lower_detail::lowerOpHi(kInstr), {__VA_ARGS__}))
#define BEN10_VU_LOWER_FUNCT_CASE(...) \
    (!kConst || ps2_vu1_lower_detail::valueIn(ps2_vu1_lower_detail::lowerFunct(kInstr), {__VA_ARGS__}))
#define BEN10_VU_LOWER_FUNCT2_CASE(...) \
    (!kConst || ps2_vu1_lower_detail::valueIn(ps2_vu1_lower_detail::lowerFunct2(kInstr), {__VA_ARGS__}))

// ============================================================================
// Lower instructions
// ============================================================================
template <bool kConst, uint32_t kInstr>
BEN10_VU_FORCEINLINE void Core::execLowerT(uint32_t instrArg, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr)
{
    using namespace ps2_vu1_lower_detail;
    const uint32_t instr = kConst ? kInstr : instrArg;
    (void)upperInstr;
    if (instr == 0x00000000 || instr == 0x8000033C) // NOP
        return;

    uint8_t opHi = (instr >> 25) & 0x7F;
    const uint32_t pcMask = microAddressMask();

    // The lower instruction encoding uses bits 31:25 for the primary opcode
    switch (opHi)
    {
    case 0x00: // LQ (Load Quadword from VU data memory)
        if constexpr (BEN10_VU_LOWER_CASE(0x00))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldFt(instr);  // VF destination
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr); // VI base
            uint8_t dest = (instr >> 21) & 0xF;
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            uint32_t addr = ((uint32_t)(int32_t)(m_state.vi[is] + imm)) * 16u;
            addr &= (dataSize - 1);
            if (addr + 16 <= dataSize)
            {
                float tmp[4];
                std::memcpy(tmp, vuData + addr, 16);
                applyDest(m_state.vf[it], tmp, dest);
            }
            return;
        }
        return;
    case 0x01: // SQ (Store Quadword to VU data memory)
        if constexpr (BEN10_VU_LOWER_CASE(0x01))
        {
            uint8_t is = ps2_vu1_lower_detail::fieldFs(instr);  // VF source
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr); // VI base
            uint8_t dest = (instr >> 21) & 0xF;
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            uint32_t addr = ((uint32_t)(int32_t)(m_state.vi[it] + imm)) * 16u;
            addr &= (dataSize - 1);
            if (addr + 16 <= dataSize)
            {
                uint32_t words[4]{};
                std::memcpy(words, m_state.vf[is], sizeof(words));
                storeOrQueue<kConst>(addr, words, dest);
            }
            return;
        }
        return;
    case 0x04: // ILW (Integer Load Word from VU data memory)
        if constexpr (BEN10_VU_LOWER_CASE(0x04))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr); // VI destination
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr); // VI base
            uint8_t dest = (instr >> 21) & 0xF;
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            uint32_t addr = ((uint32_t)(int32_t)(m_state.vi[is] + imm)) * 16u;
            addr &= (dataSize - 1);
            if (addr + 16 <= dataSize)
            {
                int comp = 0;
                if (dest & 0x8)
                    comp = 0;
                else if (dest & 0x4)
                    comp = 1;
                else if (dest & 0x2)
                    comp = 2;
                else
                    comp = 3;
                uint32_t v;
                std::memcpy(&v, vuData + addr + comp * 4, 4);
                if (it != 0)
                    m_state.vi[it] = (int32_t)(int16_t)(v & 0xFFFF);
            }
            return;
        }
        return;
    case 0x05: // ISW (Integer Store Word to VU data memory)
        if constexpr (BEN10_VU_LOWER_CASE(0x05))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr); // VI source
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr); // VI base
            uint8_t dest = (instr >> 21) & 0xF;
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            uint32_t addr = ((uint32_t)(int32_t)(m_state.vi[is] + imm)) * 16u;
            addr &= (dataSize - 1);
            if (addr + 16 <= dataSize)
            {
                const uint32_t val = static_cast<uint32_t>(static_cast<uint16_t>(m_state.vi[it] & 0xFFFF));
                const uint32_t words[4] = {val, val, val, val};
                storeOrQueue<kConst>(addr, words, dest);
            }
            return;
        }
        return;
    case 0x08: // IADDIU
        if constexpr (BEN10_VU_LOWER_CASE(0x08))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = (int16_t)(instr & 0x7FF) | ((instr >> 10) & 0x7800);
            if (it != 0)
                m_state.vi[it] = (int16_t)(m_state.vi[is] + imm);
            return;
        }
        return;
    case 0x09: // ISUBIU
        if constexpr (BEN10_VU_LOWER_CASE(0x09))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = (int16_t)(instr & 0x7FF) | ((instr >> 10) & 0x7800);
            if (it != 0)
                m_state.vi[it] = (int16_t)(m_state.vi[is] - imm);
            return;
        }
        return;
    case 0x10: // FCEQ
        if constexpr (BEN10_VU_LOWER_CASE(0x10))
        {
            materializeFlags(); // the flags as of this cycle
            uint32_t imm24 = instr & 0xFFFFFF;
            if (1 != 0)
                m_state.vi[1] = ((m_state.clip & 0xFFFFFF) == imm24) ? 1 : 0;
            return;
        }
        return;
    case 0x11: // FCSET
        if constexpr (BEN10_VU_LOWER_CASE(0x11))
        {
            queueFcset(instr & 0xFFFFFFu);
            return;
        }
        return;
    case 0x12: // FCAND
        if constexpr (BEN10_VU_LOWER_CASE(0x12))
        {
            materializeFlags(); // the flags as of this cycle
            uint32_t imm24 = instr & 0xFFFFFF;
            if (1 != 0)
                m_state.vi[1] = ((m_state.clip & imm24) != 0) ? 1 : 0;
            return;
        }
        return;
    case 0x13: // FCOR
        if constexpr (BEN10_VU_LOWER_CASE(0x13))
        {
            materializeFlags(); // the flags as of this cycle
            uint32_t imm24 = instr & 0xFFFFFF;
            if (1 != 0)
                m_state.vi[1] = ((m_state.clip | imm24) == 0xFFFFFF) ? 1 : 0;
            return;
        }
        return;
    case 0x14: // FSEQ
        if constexpr (BEN10_VU_LOWER_CASE(0x14))
        {
            materializeFlags(); // the flags as of this cycle
            const uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            const uint16_t imm12 = static_cast<uint16_t>((((instr >> 21) & 0x1u) << 11) | (instr & 0x7FFu));
            if (it != 0)
                m_state.vi[it] = ((m_state.status & 0xFFFu) == imm12) ? 1 : 0;
            return;
        }
        return;
    case 0x15: // FSSET
        if constexpr (BEN10_VU_LOWER_CASE(0x15))
        {
            const uint16_t imm12 = static_cast<uint16_t>((((instr >> 21) & 0x1u) << 11) | (instr & 0x7FFu));
            queueFsset(imm12);
            return;
        }
        return;
    case 0x16: // FSAND
        if constexpr (BEN10_VU_LOWER_CASE(0x16))
        {
            materializeFlags(); // the flags as of this cycle
            const uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            const uint16_t imm12 = static_cast<uint16_t>((((instr >> 21) & 0x1u) << 11) | (instr & 0x7FFu));
            if (it != 0)
                m_state.vi[it] = static_cast<int32_t>((m_state.status & 0xFFFu) & imm12);
            return;
        }
        return;
    case 0x17: // FSOR
        if constexpr (BEN10_VU_LOWER_CASE(0x17))
        {
            materializeFlags(); // the flags as of this cycle
            const uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            const uint16_t imm12 = static_cast<uint16_t>((((instr >> 21) & 0x1u) << 11) | (instr & 0x7FFu));
            if (it != 0)
                m_state.vi[it] = static_cast<int32_t>((m_state.status & 0xFFFu) | imm12);
            return;
        }
        return;
    case 0x18: // FMEQ
        if constexpr (BEN10_VU_LOWER_CASE(0x18))
        {
            materializeFlags(); // the flags as of this cycle
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            if (it != 0)
                m_state.vi[it] = ((m_state.mac & 0xFFFF) == (uint32_t)(uint16_t)m_state.vi[is]) ? 1 : 0;
            return;
        }
        return;
    case 0x1A: // FMAND
        if constexpr (BEN10_VU_LOWER_CASE(0x1A))
        {
            materializeFlags(); // the flags as of this cycle
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            if (it != 0)
                m_state.vi[it] = (int32_t)(m_state.mac & (uint32_t)(uint16_t)m_state.vi[is]);
            return;
        }
        return;
    case 0x1B: // FMOR
        if constexpr (BEN10_VU_LOWER_CASE(0x1B))
        {
            materializeFlags(); // the flags as of this cycle
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            if (it != 0)
                m_state.vi[it] = (int32_t)(m_state.mac | (uint32_t)(uint16_t)m_state.vi[is]);
            return;
        }
        return;
    case 0x1C: // FCGET
        if constexpr (BEN10_VU_LOWER_CASE(0x1C))
        {
            materializeFlags(); // the flags as of this cycle
            const uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            if (it != 0)
                m_state.vi[it] = static_cast<int32_t>(m_state.clip & 0x0FFFu);
            return;
        }
        return;
    case 0x20: // B (unconditional branch)
        if constexpr (BEN10_VU_LOWER_CASE(0x20))
        {
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
            m_state.branchPending = true;
            m_state.branchTarget = target;
            m_state.branchDelay = 1;
            return;
        }
        return;
    case 0x21: // BAL (Branch and link)
        if constexpr (BEN10_VU_LOWER_CASE(0x21))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
            if (it != 0)
                m_state.vi[it] = (int32_t)((m_state.pc + 16) / 8);
            m_state.branchPending = true;
            m_state.branchTarget = target;
            m_state.branchDelay = 1;
            return;
        }
        return;
    case 0x24: // JR
        if constexpr (BEN10_VU_LOWER_CASE(0x24))
        {
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            uint32_t target = ((uint32_t)(uint16_t)readBranchVi(is) * 8u) & pcMask;
            m_state.branchPending = true;
            m_state.branchTarget = target;
            m_state.branchDelay = 1;
            return;
        }
        return;
    case 0x25: // JALR
        if constexpr (BEN10_VU_LOWER_CASE(0x25))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            uint32_t target = ((uint32_t)(uint16_t)readBranchVi(is) * 8u) & pcMask;
            if (it != 0)
                m_state.vi[it] = (int32_t)((m_state.pc + 16) / 8);
            m_state.branchPending = true;
            m_state.branchTarget = target;
            m_state.branchDelay = 1;
            return;
        }
        return;
    case 0x28: // IBEQ
        if constexpr (BEN10_VU_LOWER_CASE(0x28))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            if ((int16_t)readBranchVi(is) == (int16_t)readBranchVi(it))
            {
                uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
                m_state.branchPending = true;
                m_state.branchTarget = target;
                m_state.branchDelay = 1;
            }
            return;
        }
        return;
    case 0x29: // IBNE
        if constexpr (BEN10_VU_LOWER_CASE(0x29))
        {
            uint8_t it = ps2_vu1_lower_detail::fieldVit(instr);
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            if ((int16_t)readBranchVi(is) != (int16_t)readBranchVi(it))
            {
                uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
                m_state.branchPending = true;
                m_state.branchTarget = target;
                m_state.branchDelay = 1;
            }
            return;
        }
        return;
    case 0x2C: // IBLTZ
        if constexpr (BEN10_VU_LOWER_CASE(0x2C))
        {
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            if ((int16_t)readBranchVi(is) < 0)
            {
                uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
                m_state.branchPending = true;
                m_state.branchTarget = target;
                m_state.branchDelay = 1;
            }
            return;
        }
        return;
    case 0x2D: // IBGTZ
        if constexpr (BEN10_VU_LOWER_CASE(0x2D))
        {
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            if ((int16_t)readBranchVi(is) > 0)
            {
                uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
                m_state.branchPending = true;
                m_state.branchTarget = target;
                m_state.branchDelay = 1;
            }
            return;
        }
        return;
    case 0x2E: // IBLEZ
        if constexpr (BEN10_VU_LOWER_CASE(0x2E))
        {
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            if ((int16_t)readBranchVi(is) <= 0)
            {
                uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
                m_state.branchPending = true;
                m_state.branchTarget = target;
                m_state.branchDelay = 1;
            }
            return;
        }
        return;
    case 0x2F: // IBGEZ
        if constexpr (BEN10_VU_LOWER_CASE(0x2F))
        {
            uint8_t is = ps2_vu1_lower_detail::fieldVis(instr);
            int16_t imm = ps2_vu1_lower_detail::fieldImm11(instr);
            if ((int16_t)readBranchVi(is) >= 0)
            {
                uint32_t target = (m_state.pc + 8 + imm * 8) & pcMask;
                m_state.branchPending = true;
                m_state.branchTarget = target;
                m_state.branchDelay = 1;
            }
            return;
        }
        return;

    case 0x40: // Lower1 / lower special. Bit31 set; low 6 bits select integer or special op.
        if constexpr (BEN10_VU_LOWER_CASE(0x40))
        {
            const uint8_t funct = instr & 0x3Fu;
            const uint8_t vfT = ps2_vu1_lower_detail::fieldFt(instr);
            const uint8_t vfS = ps2_vu1_lower_detail::fieldFs(instr);
            const uint8_t viT = ps2_vu1_lower_detail::fieldVit(instr);
            const uint8_t viS = ps2_vu1_lower_detail::fieldVis(instr);
            const uint8_t viD = ps2_vu1_lower_detail::fieldVid(instr);
            const uint8_t dest = (instr >> 21) & 0xF;

            switch (funct)
            {
            case 0x30: // IADD
                if constexpr (BEN10_VU_LOWER_FUNCT_CASE(0x30))
                {
                    if (viD != 0)
                        m_state.vi[viD] = (int16_t)(m_state.vi[viS] + m_state.vi[viT]);
                    return;
                }
                return;
            case 0x31: // ISUB
                if constexpr (BEN10_VU_LOWER_FUNCT_CASE(0x31))
                {
                    if (viD != 0)
                        m_state.vi[viD] = (int16_t)(m_state.vi[viS] - m_state.vi[viT]);
                    return;
                }
                return;
            case 0x32: // IADDI
                if constexpr (BEN10_VU_LOWER_FUNCT_CASE(0x32))
                {
                    int16_t imm5 = (int16_t)((int32_t)((instr >> 6) & 0x1F) << 27 >> 27);
                    if (viT != 0)
                        m_state.vi[viT] = (int16_t)(m_state.vi[viS] + imm5);
                    return;
                }
                return;
            case 0x34: // IAND
                if constexpr (BEN10_VU_LOWER_FUNCT_CASE(0x34))
                {
                    if (viD != 0)
                        m_state.vi[viD] = m_state.vi[viS] & m_state.vi[viT];
                    return;
                }
                return;
            case 0x35: // IOR
                if constexpr (BEN10_VU_LOWER_FUNCT_CASE(0x35))
                {
                    if (viD != 0)
                        m_state.vi[viD] = m_state.vi[viS] | m_state.vi[viT];
                    return;
                }
                return;

            case 0x3C:
            case 0x3D:
            case 0x3E:
            case 0x3F: // Lower1 special. Dobie decodes this as (instr & 3) | ((instr >> 4) & 0x7C).
                if constexpr (BEN10_VU_LOWER_FUNCT_CASE(0x3C, 0x3D, 0x3E, 0x3F))
                {
                    const uint8_t funct2 = (uint8_t)((instr & 0x3u) | ((instr >> 4) & 0x7Cu));
                    switch (funct2)
                    {
                    case 0x30: // MOVE
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x30))
                        {
                            float tmp[4];
                            std::memcpy(tmp, m_state.vf[vfS], 16);
                            applyDest(m_state.vf[vfT], tmp, dest);
                            return;
                        }
                        return;
                    case 0x31: // MR32 (rotate right by 32 bits = shift xyzw -> yzwx)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x31))
                        {
                            float tmp[4] = {m_state.vf[vfS][1], m_state.vf[vfS][2], m_state.vf[vfS][3], m_state.vf[vfS][0]};
                            applyDest(m_state.vf[vfT], tmp, dest);
                            return;
                        }
                        return;
                    case 0x34: // LQI (Load Quadword, post-increment)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x34))
                        {
                            uint32_t addr = ((uint32_t)(uint16_t)m_state.vi[viS]) * 16u;
                            addr &= (dataSize - 1);
                            if (addr + 16 <= dataSize)
                            {
                                float tmp[4];
                                std::memcpy(tmp, vuData + addr, 16);
                                applyDest(m_state.vf[vfT], tmp, dest);
                            }
                            if (viS != 0)
                                m_state.vi[viS] = (int16_t)(m_state.vi[viS] + 1);
                            return;
                        }
                        return;
                    case 0x35: // SQI (Store Quadword, post-increment)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x35))
                        {
                            uint32_t addr = ((uint32_t)(uint16_t)m_state.vi[viT]) * 16u;
                            addr &= (dataSize - 1);
                            if (addr + 16 <= dataSize)
                            {
                                uint32_t words[4]{};
                                std::memcpy(words, m_state.vf[vfS], sizeof(words));
                                storeOrQueue<kConst>(addr, words, dest);
                            }
                            if (viT != 0)
                                m_state.vi[viT] = (int16_t)(m_state.vi[viT] + 1);
                            return;
                        }
                        return;
                    case 0x36: // LQD (Load Quadword, pre-decrement)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x36))
                        {
                            if (viS != 0)
                                m_state.vi[viS] = (int16_t)(m_state.vi[viS] - 1);
                            uint32_t addr = ((uint32_t)(uint16_t)m_state.vi[viS]) * 16u;
                            addr &= (dataSize - 1);
                            if (addr + 16 <= dataSize)
                            {
                                float tmp[4];
                                std::memcpy(tmp, vuData + addr, 16);
                                applyDest(m_state.vf[vfT], tmp, dest);
                            }
                            return;
                        }
                        return;
                    case 0x37: // SQD (Store Quadword, pre-decrement)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x37))
                        {
                            if (viT != 0)
                                m_state.vi[viT] = (int16_t)(m_state.vi[viT] - 1);
                            uint32_t addr = ((uint32_t)(uint16_t)m_state.vi[viT]) * 16u;
                            addr &= (dataSize - 1);
                            if (addr + 16 <= dataSize)
                            {
                                uint32_t words[4]{};
                                std::memcpy(words, m_state.vf[vfS], sizeof(words));
                                storeOrQueue<kConst>(addr, words, dest);
                            }
                            return;
                        }
                        return;
                    case 0x38: // DIV
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x38))
                        {
                            int fsf = (instr >> 21) & 0x3;
                            int ftf = (instr >> 23) & 0x3;
                            const float num = normalizeOperand(m_state.vf[vfS][fsf]);
                            const float den = normalizeOperand(m_state.vf[vfT][ftf]);
                            uint32_t statusDi = 0u;
                            float result = 0.0f;
                            if (den == 0.0f)
                            {
                                statusDi = num == 0.0f ? 0x10u : 0x20u;
                                result = std::signbit(num) != std::signbit(den)
                                             ? -std::numeric_limits<float>::max()
                                             : std::numeric_limits<float>::max();
                            }
                            else
                            {
                                result = num / den;
                            }
                            uint32_t ignoredFlags = 0u;
                            result = normalizeResult(result, ignoredFlags);
                            queueQ(result, 7u, statusDi);
                            return;
                        }
                        return;
                    case 0x39: // SQRT
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x39))
                        {
                            int ftf = (instr >> 23) & 0x3;
                            const float val = normalizeOperand(m_state.vf[vfT][ftf]);
                            queueQ(std::sqrt(std::fabs(val)), 7u,
                                   val < 0.0f ? 0x10u : 0u);
                            return;
                        }
                        return;
                    case 0x3A: // RSQRT
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x3A))
                        {
                            int fsf = (instr >> 21) & 0x3;
                            int ftf = (instr >> 23) & 0x3;
                            const float num = normalizeOperand(m_state.vf[vfS][fsf]);
                            const float radicand = normalizeOperand(m_state.vf[vfT][ftf]);
                            const float den = std::sqrt(std::fabs(radicand));
                            uint32_t statusDi = radicand < 0.0f ? 0x10u : 0u;
                            float result = 0.0f;
                            if (den != 0.0f)
                                result = num / den;
                            else
                            {
                                statusDi = num == 0.0f ? 0x10u : 0x20u;
                                result = std::signbit(num)
                                             ? -std::numeric_limits<float>::max()
                                             : std::numeric_limits<float>::max();
                            }
                            uint32_t ignoredFlags = 0u;
                            result = normalizeResult(result, ignoredFlags);
                            queueQ(result, 13u, statusDi);
                            return;
                        }
                        return;
                    case 0x3B: // WAITQ
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x3B))
                        {
                            return;
                        }
                        return;
                    case 0x3C: // MTIR (Move To Integer Register)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x3C))
                        {
                            // MTIR encodes a two-bit fsf component selector in bits
                            // 22:21. It is not a four-bit destination mask.
                            const uint32_t comp = (instr >> 21) & 0x3u;
                            uint32_t fval;
                            std::memcpy(&fval, &m_state.vf[vfS][comp], 4);
                            if (viT != 0)
                                m_state.vi[viT] = (int32_t)(int16_t)(fval & 0xFFFF);
                            return;
                        }
                        return;
                    case 0x3D: // MFIR (Move From Integer Register)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x3D))
                        {
                            float result[4];
                            int32_t val = (int32_t)(int16_t)(m_state.vi[viS] & 0xFFFF);
                            std::memcpy(&result[0], &val, 4);
                            result[1] = result[0];
                            result[2] = result[0];
                            result[3] = result[0];
                            applyDest(m_state.vf[vfT], result, dest);
                            return;
                        }
                        return;
                    case 0x3E: // ILWR - integer load word from address in VI[is]
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x3E))
                        {
                            uint32_t addr = ((uint32_t)(uint16_t)m_state.vi[viS]) * 16u;
                            addr &= (dataSize - 1);
                            if (addr + 16 <= dataSize)
                            {
                                int comp = 0;
                                if (dest & 0x8)
                                    comp = 0;
                                else if (dest & 0x4)
                                    comp = 1;
                                else if (dest & 0x2)
                                    comp = 2;
                                else
                                    comp = 3;
                                uint32_t v;
                                std::memcpy(&v, vuData + addr + comp * 4, 4);
                                if (viT != 0)
                                    m_state.vi[viT] = (int32_t)(int16_t)(v & 0xFFFF);
                            }
                            return;
                        }
                        return;
                    case 0x3F: // ISWR - integer store word to address in VI[is]
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x3F))
                        {
                            uint32_t addr = ((uint32_t)(uint16_t)m_state.vi[viS]) * 16u;
                            addr &= (dataSize - 1);
                            if (addr + 16 <= dataSize)
                            {
                                const uint32_t val =
                                    static_cast<uint32_t>(static_cast<uint16_t>(m_state.vi[viT] & 0xFFFF));
                                const uint32_t words[4] = {val, val, val, val};
                                storeOrQueue<kConst>(addr, words, dest);
                            }
                            return;
                        }
                        return;
                    case 0x40: // RNEXT
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x40))
                        {
                            const uint32_t x = (m_state.r >> 4) & 1u;
                            const uint32_t y = (m_state.r >> 22) & 1u;
                            m_state.r = ((m_state.r << 1) ^ x ^ y) & 0x007FFFFFu;
                            m_state.r |= 0x3F800000u;
                            float value = 0.0f;
                            std::memcpy(&value, &m_state.r, sizeof(value));
                            const float result[4] = {value, value, value, value};
                            applyDest(m_state.vf[vfT], result, dest);
                            return;
                        }
                        return;
                    case 0x41: // RGET
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x41))
                        {
                            float value = 0.0f;
                            std::memcpy(&value, &m_state.r, sizeof(value));
                            const float result[4] = {value, value, value, value};
                            applyDest(m_state.vf[vfT], result, dest);
                            return;
                        }
                        return;
                    case 0x42: // RINIT
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x42))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            uint32_t bits = 0u;
                            std::memcpy(&bits, &m_state.vf[vfS][component], sizeof(bits));
                            m_state.r = 0x3F800000u | (bits & 0x007FFFFFu);
                            return;
                        }
                        return;
                    case 0x43: // RXOR
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x43))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            uint32_t bits = 0u;
                            std::memcpy(&bits, &m_state.vf[vfS][component], sizeof(bits));
                            m_state.r = 0x3F800000u | ((m_state.r ^ bits) & 0x007FFFFFu);
                            return;
                        }
                        return;
                    case 0x64: // MFP (Move From P register)
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x64))
                        {
                            float result[4] = {m_state.p, m_state.p, m_state.p, m_state.p};
                            applyDest(m_state.vf[vfT], result, dest);
                            return;
                        }
                        return;
                    case 0x68: // XTOP - move current VIF1 TOP into VI register
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x68))
                        {
                            if (viT != 0)
                                m_state.vi[viT] = (int32_t)(m_state.top & 0x3FFu);
                            return;
                        }
                        return;
                    case 0x69: // XITOP - move current VIF1 ITOP into VI register
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x69))
                        {
                            if (viT != 0)
                                m_state.vi[viT] = (int32_t)(m_state.itop & 0x3FFu);
                            return;
                        }
                        return;
                    case 0x6C: // XGKICK - send GIF packet from VU1 data memory
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x6C))
                        {
                            startXgkick(static_cast<uint32_t>(static_cast<uint16_t>(m_state.vi[viS])));
                            return;
                        }
                        return;
                    case 0x70: // ESADD
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x70))
                        {
                            const float x = normalizeOperand(m_state.vf[vfS][0]);
                            const float y = normalizeOperand(m_state.vf[vfS][1]);
                            const float z = normalizeOperand(m_state.vf[vfS][2]);
                            queueP(x * x + y * y + z * z, 11u);
                            return;
                        }
                        return;
                    case 0x71: // ERSADD
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x71))
                        {
                            const float x = normalizeOperand(m_state.vf[vfS][0]);
                            const float y = normalizeOperand(m_state.vf[vfS][1]);
                            const float z = normalizeOperand(m_state.vf[vfS][2]);
                            const float sum = x * x + y * y + z * z;
                            queueP(sum != 0.0f ? 1.0f / sum : sum, 18u);
                            return;
                        }
                        return;
                    case 0x72: // ELENG
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x72))
                        {
                            const float x = normalizeOperand(m_state.vf[vfS][0]);
                            const float y = normalizeOperand(m_state.vf[vfS][1]);
                            const float z = normalizeOperand(m_state.vf[vfS][2]);
                            queueP(std::sqrt(x * x + y * y + z * z), 18u);
                            return;
                        }
                        return;
                    case 0x73: // ERLENG
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x73))
                        {
                            const float x = normalizeOperand(m_state.vf[vfS][0]);
                            const float y = normalizeOperand(m_state.vf[vfS][1]);
                            const float z = normalizeOperand(m_state.vf[vfS][2]);
                            const float len = std::sqrt(x * x + y * y + z * z);
                            queueP(len != 0.0f ? 1.0f / len : len, 24u);
                            return;
                        }
                        return;
                    case 0x74: // EATANxy
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x74))
                        {
                            const float x = normalizeOperand(m_state.vf[vfS][0]);
                            const float y = normalizeOperand(m_state.vf[vfS][1]);
                            queueP(x != 0.0f ? vuEatan(y / x) : 0.0f, 54u);
                            return;
                        }
                        return;
                    case 0x75: // EATANxz
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x75))
                        {
                            const float x = normalizeOperand(m_state.vf[vfS][0]);
                            const float z = normalizeOperand(m_state.vf[vfS][2]);
                            queueP(x != 0.0f ? vuEatan(z / x) : 0.0f, 54u);
                            return;
                        }
                        return;
                    case 0x76: // ESUM
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x76))
                        {
                            float sum = 0.0f;
                            for (uint32_t component = 0; component < 4u; ++component)
                                sum += normalizeOperand(m_state.vf[vfS][component]);
                            queueP(sum, 12u);
                            return;
                        }
                        return;
                    case 0x77: // ERSQRT
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x77))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            const float value = normalizeOperand(m_state.vf[vfS][component]);
                            float result = value;
                            if (result >= 0.0f)
                            {
                                result = std::sqrt(result);
                                if (result != 0.0f)
                                    result = 1.0f / result;
                            }
                            queueP(result, 18u);
                            return;
                        }
                        return;
                    case 0x78: // ESQRT
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x78))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            const float value = normalizeOperand(m_state.vf[vfS][component]);
                            queueP(value >= 0.0f ? std::sqrt(value) : value, 12u);
                            return;
                        }
                        return;
                    case 0x79: // ESIN
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x79))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            const float value = normalizeOperand(m_state.vf[vfS][component]);
                            queueP(vuEsin(value), 29u);
                            return;
                        }
                        return;
                    case 0x7A: // ERCPR
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x7A))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            const float value = normalizeOperand(m_state.vf[vfS][component]);
                            queueP(value != 0.0f ? 1.0f / value : value, 12u);
                            return;
                        }
                        return;
                    case 0x7B: // WAITP
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x7B))
                        {
                            return;
                        }
                        return;
                    case 0x7C: // EATAN
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x7C))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            queueP(vuEatan(normalizeOperand(m_state.vf[vfS][component])), 54u);
                            return;
                        }
                        return;
                    case 0x7D: // EEXP
                        if constexpr (BEN10_VU_LOWER_FUNCT2_CASE(0x7D))
                        {
                            const uint32_t component = (instr >> 21) & 3u;
                            queueP(vuEexp(normalizeOperand(m_state.vf[vfS][component])), 44u);
                            return;
                        }
                        return;
                    default:
                        reportReservedInstruction(false, instr);
                        return;
                    }
                }
                return;
            default:
                reportReservedInstruction(false, instr);
                return;
            }
        }
        return;
    default:
        reportReservedInstruction(false, instr);
        break;
    }
}

#undef BEN10_VU_LOWER_CASE
#undef BEN10_VU_LOWER_FUNCT_CASE
#undef BEN10_VU_LOWER_FUNCT2_CASE

BEN10_VU_FORCEINLINE void Core::execLowerInline(uint32_t instr, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr)
{
    execLowerT<false, 0u>(instr, vuData, dataSize, gs, memory, upperInstr);
}

// What translated VU1 code needs of the lower executor.
struct NativeLower
{
    static BEN10_VU_FORCEINLINE void execLower(Core &vu, uint32_t instr, uint8_t *vuData, uint32_t dataSize,
                                             GS &gs, PS2Memory *memory, uint32_t upperInstr)
    {
        vu.execLowerInline(instr, vuData, dataSize, gs, memory, upperInstr);
    }
    // One lower word known at build time: only its own opcode case is
    // compiled.
    template <uint32_t kWord>
    static BEN10_VU_FORCEINLINE void execLowerWord(Core &vu, uint8_t *vuData, uint32_t dataSize,
                                                 GS &gs, PS2Memory *memory, uint32_t upperInstr)
    {
        vu.execLowerT<true, kWord>(kWord, vuData, dataSize, gs, memory, upperInstr);
    }
};


} // namespace ben10::vu
#endif

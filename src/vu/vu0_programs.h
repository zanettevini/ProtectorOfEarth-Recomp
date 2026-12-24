// vu0_programs.h: whole VU0 microprograms that run straight on the EE's copy
// of the VU0 registers (findings/71).
//
// A VCALLMS runs a VU0 program from start to end while the EE waits. The
// game's skinning calls two short ones some 31,000 times a frame in a heavy
// fight (findings/70), and moving the register file into the VU model and
// back, starting it and closing its pipelines cost more than the maths.
//
// tools/vu1_translate writes one function here for each straight-line VU0
// program whose lean body (vu1_lean.h, fast copy) only uses registers and
// loads: the same body, with its registers read from the R5900Context and
// written back there, and the state the program would leave (flags, PC).
// With fast VU math only, and with the sticky Z and S bits of the status
// flag already set, as the lean body itself needs (the caller checks both).
//
// Apart from vu1_native.h so that the other generated files do not depend on it.

#pragma once

#include <cstddef>
#include <cstdint>

struct R5900Context; // ps2_runtime.h

namespace ben10::vu1_native
{
    struct Vu0Program
    {
        uint32_t pc;    // where it starts, in VU0 code memory
        uint32_t count; // pairs, the E bit's delay slot included
        const uint32_t *words; // lower and upper word of each pair
        void (*run)(R5900Context &ctx, uint8_t *data, uint32_t dataSize);
    };

    // Defined by the generated file (generated/vu1/vu0_programs.cpp).
    extern const Vu0Program kVu0Programs[];
    extern const size_t kVu0ProgramCount;

    // The program at `pc` of VU0's code memory, if every pair of it is there
    // as translated; nullptr otherwise.
    const Vu0Program *findVu0Program(const uint8_t *code, uint32_t codeSize, uint32_t pc);
}

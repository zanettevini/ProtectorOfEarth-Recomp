// vu_core_runner.h: the port's own VU model (vu/core/vu_core.h) plugged into
// the runtime's VU units (findings/21 s.35, D17 step 8).
//
// The runtime keeps owning the two units (PS2Runtime::vu0()/vu1(), PS2Recomp
// VU1Interpreter instances): VIF1 and the EE start programs on them, and
// their registers (VU1Interpreter::state()) are what the rest of the runtime
// reads and writes. installRunner (patch 0075, VU1Interpreter::
// setExternalRunner) hands their execute/resume/reset to a ben10::vu::Core
// per unit: it copies the registers in, runs the program with its own
// pipeline model and the translated code, and copies them back. The Core's
// pipeline state (cycle count, queued results, flag entries, XGKICK)
// persists between runs, as the interpreter's own does. VU0 calls from the
// EE (VCALLMS) skip the interpreter's registers: the direct runner moves
// the EE's copy of them into the model and back (patch 0118).

#pragma once

#include "vu/core/vu_core.h"

struct R5900Context; // ps2_runtime.h
namespace ben10::vu1_native
{
    struct Vu0Program; // vu/vu0_programs.h
}

namespace ben10::vu
{
    // Hands the unit's runs to the port's model (VU1 and/or VU0). Call
    // before any unit runs.
    void installRunner(bool vu1, bool vu0);

    // The model behind a unit, if it has run on one (nullptr otherwise).
    const Core *coreOf(const VU1Interpreter &vu);

    // A VU0 microprogram straight on the EE context, as the runtime's VU0
    // calls run once installRunner(..., true) has set the direct runner
    // (patch 0118); also for tools (ben10_vu1_replay --vu0 --direct).
    void runVu0Program(R5900Context *ctx, uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize, GS &gs,
                       PS2Memory *memory, uint32_t startPC, uint32_t maxCycles);

    // Lets the direct runner run whole VU0 programs on the EE's registers
    // (vu/vu0_programs.h): ben10::vu1_native::findVu0Program, or nullptr.
    using Vu0ProgramFinder = const vu1_native::Vu0Program *(*)(const uint8_t *code, uint32_t codeSize, uint32_t pc);
    void setVu0ProgramFinder(Vu0ProgramFinder finder);
    // How many calls ran that way.
    uint64_t vu0ProgramRuns();
}

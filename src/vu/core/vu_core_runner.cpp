// vu_core_runner.cpp: see vu_core_runner.h.

#include "vu/core/vu_core_runner.h"
#include "runtime/ps2_vu0_state.h"

namespace ben10::vu
{
    namespace
    {
        Core &coreFor(VU1Interpreter &vu)
        {
            void *&data = vu.externalData();
            if (data == nullptr)
                data = new Core(vu.unit() == VU1Interpreter::Unit::VU1 ? Core::Unit::VU1 : Core::Unit::VU0);
            return *static_cast<Core *>(data);
        }

        void runnerReset(VU1Interpreter &vu)
        {
            // The interpreter has reset the registers; the model resets its
            // own pipeline state and cycle count (a model made later starts
            // reset anyway).
            if (vu.externalData() != nullptr)
                static_cast<Core *>(vu.externalData())->reset();
        }

        void runnerExecute(VU1Interpreter &vu, uint8_t *vuCode, uint32_t codeSize, uint8_t *vuData, uint32_t dataSize,
                           GS &gs, PS2Memory *memory, uint32_t startPC, uint32_t top, uint32_t itop, uint32_t maxCycles)
        {
            Core &core = coreFor(vu);
            core.state() = vu.state();
            core.execute(vuCode, codeSize, vuData, dataSize, gs, memory, startPC, top, itop, maxCycles);
            vu.state() = core.state();
        }

        void runnerResume(VU1Interpreter &vu, uint8_t *vuCode, uint32_t codeSize, uint8_t *vuData, uint32_t dataSize,
                          GS &gs, PS2Memory *memory, uint32_t top, uint32_t itop, uint32_t maxCycles)
        {
            Core &core = coreFor(vu);
            core.state() = vu.state();
            core.resume(vuCode, codeSize, vuData, dataSize, gs, memory, top, itop, maxCycles);
            vu.state() = core.state();
        }

        void runnerDestroy(VU1Interpreter &vu)
        {
            delete static_cast<Core *>(vu.externalData());
            vu.externalData() = nullptr;
        }

        const VU1Interpreter::ExternalRunner kRunner{&runnerReset, &runnerExecute, &runnerResume, &runnerDestroy};

        // VU0 microprograms straight on the EE's registers (patch 0118,
        // findings/61 s.10): the registers go from the EE context into
        // the model and back, without the interpreter's state in between
        // (two copies of the whole register file per call, with hundreds
        // of calls a frame in busy scenes). The same steps as the
        // interpreter path with this runner: the context into a state,
        // execute from the VCALLMS address with TOP 0 and the context's
        // ITOP, the state back into the context. EE thread only.
        Core *g_vu0Direct = nullptr;

        void runVu0Direct(R5900Context *ctx, uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize, GS &gs,
                          PS2Memory *memory, uint32_t startPC, uint32_t maxCycles)
        {
            if (g_vu0Direct == nullptr)
                g_vu0Direct = new Core(Core::Unit::VU0); // lives as long as the program
            Core &core = *g_vu0Direct;
            ps2_vu0::contextToState(ctx, core.state());
            core.execute(code, codeSize, data, dataSize, gs, memory, startPC, 0u, ctx->vu0_itop, maxCycles);
            ps2_vu0::stateToContext(core.state(), ctx);
        }
    }

    void runVu0Program(R5900Context *ctx, uint8_t *code, uint32_t codeSize, uint8_t *data, uint32_t dataSize, GS &gs,
                       PS2Memory *memory, uint32_t startPC, uint32_t maxCycles)
    {
        runVu0Direct(ctx, code, codeSize, data, dataSize, gs, memory, startPC, maxCycles);
    }

    void installRunner(bool vu1, bool vu0)
    {
        if (vu1)
            VU1Interpreter::setExternalRunner(VU1Interpreter::Unit::VU1, &kRunner);
        if (vu0)
        {
            VU1Interpreter::setExternalRunner(VU1Interpreter::Unit::VU0, &kRunner);
            ps2_vu0::runner() = &runVu0Direct;
        }
    }

    const Core *coreOf(const VU1Interpreter &vu)
    {
        // The runtime's VU0 calls go to the direct runner's model.
        if (vu.unit() == VU1Interpreter::Unit::VU0 && g_vu0Direct != nullptr)
            return g_vu0Direct;
        return static_cast<const Core *>(const_cast<VU1Interpreter &>(vu).externalData());
    }
}

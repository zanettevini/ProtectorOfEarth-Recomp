// vu_core_runner.cpp: see vu_core_runner.h.

#include "vu/core/vu_core_runner.h"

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
    }

    void installRunner(bool vu1, bool vu0)
    {
        if (vu1)
            VU1Interpreter::setExternalRunner(VU1Interpreter::Unit::VU1, &kRunner);
        if (vu0)
            VU1Interpreter::setExternalRunner(VU1Interpreter::Unit::VU0, &kRunner);
    }

    const Core *coreOf(const VU1Interpreter &vu)
    {
        return static_cast<const Core *>(const_cast<VU1Interpreter &>(vu).externalData());
    }
}

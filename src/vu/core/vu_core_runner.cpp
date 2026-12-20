// vu_core_runner.cpp: see vu_core_runner.h.

#include "vu/core/vu_core_runner.h"
#include "runtime/ps2_vu0_state.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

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

        // BEN10_VU1_CAPTURE=<folder> (made if missing): VU1 workloads for
        // tools/vu1_replay, saved where the game runs, Windows included
        // (the gdb script of tools/vu1_replay needs Linux). At every
        // BEN10_VU1_CAPTURE_EVERY-th resume (257 by default) of a VU1
        // program, the code memory, the data memory and the registers (with
        // the TOP/ITOP of this resume) go to NNN_code.bin, NNN_data.bin and
        // NNN_state.bin, the files tools/vu1_replay reads; NNN goes round
        // 000-239, so the folder holds the last 240 when the game closes
        // (play the scene to check, then quit). They are the game's code
        // and data: keep them out of the repository (AGENTS.md s.2).
        // findings/66 s.4.
        void captureResume(const VU1Interpreter &vu, const uint8_t *code, uint32_t codeSize, const uint8_t *data,
                           uint32_t dataSize, uint32_t top, uint32_t itop)
        {
            static const char *const folder = std::getenv("BEN10_VU1_CAPTURE");
            if (folder == nullptr || folder[0] == '\0' || vu.unit() != VU1Interpreter::Unit::VU1 ||
                codeSize != 16384u || dataSize != 16384u)
                return;
            static const unsigned every = []
            {
                const char *v = std::getenv("BEN10_VU1_CAPTURE_EVERY");
                const long n = v ? std::strtol(v, nullptr, 10) : 0;
                return n > 0 ? static_cast<unsigned>(n) : 257u;
            }();
            static unsigned resumes = 0; // the VIF1 worker is the only caller
            static unsigned saved = 0;
            if (resumes++ % every != 0u)
                return;
            char prefix[32];
            std::snprintf(prefix, sizeof(prefix), "/%03u_", saved % 240u);
            ++saved;
            const std::string base = std::string(folder) + prefix;
            VU1State state = vu.state();
            state.top = top;
            state.itop = itop;
            const auto write = [&](const char *name, const void *bytes, size_t size)
            {
                if (std::FILE *f = std::fopen((base + name).c_str(), "wb"))
                {
                    std::fwrite(bytes, 1, size, f);
                    std::fclose(f);
                }
            };
            if (saved == 1u)
            {
                std::error_code ignored;
                std::filesystem::create_directories(folder, ignored);
            }
            write("code.bin", code, codeSize);
            write("data.bin", data, dataSize);
            write("state.bin", &state, sizeof(state));
            if (saved == 1u)
                std::fprintf(stderr, "[vu1-capture] saving every %u-th VU1 resume into %s (BEN10_VU1_CAPTURE)\n", every,
                             folder);
        }

        void runnerResume(VU1Interpreter &vu, uint8_t *vuCode, uint32_t codeSize, uint8_t *vuData, uint32_t dataSize,
                          GS &gs, PS2Memory *memory, uint32_t top, uint32_t itop, uint32_t maxCycles)
        {
            captureResume(vu, vuCode, codeSize, vuData, dataSize, top, itop);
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

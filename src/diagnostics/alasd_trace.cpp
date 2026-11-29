// alasd_trace.cpp: optional log of the commands the EE sends to the game's
// audio driver ALASD (findings/22).
//
// Why
//   The native audio work (decision D12) has to know which of ALASD's 17
//   commands the game really sends, how often, and with which arguments.
//
// How the EE talks to ALASD (findings/22 s.3)
//   SID 0x01212121, client data at 0x00234958. Two send buffers of 0x2000
//   bytes at 0x0027CB40 (index in 0x00234980, bytes used in 0x0023498C).
//   - Batched commands: FUN_001eb928(cmd, data, bytes) appends
//     (u16 cmd, u16 halfwords, payload) to the current buffer; the flush
//     FUN_001eb9f0(0x11, mode) sends it as RPC function 0x11.
//   - Direct commands: the arguments are copied raw to the buffer
//     (FUN_001eb840), then FUN_001eb9f0(fno, 0) sends RPC function fno.
//   The reply (0x340 bytes) lands at 0x00280B40; +0x34 is the result word.
//
// What this file does
//   Only when BEN10_TRACE_ALASD is set: it wraps FUN_001eb9f0, prints the
//   call (and each batched entry, up to a few per command number so the log
//   stays readable), calls the original unchanged, then prints the reply
//   words of direct calls. Without the variable nothing is installed.

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "game_overrides.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace ben10::alasd_trace
{
    namespace
    {
        constexpr uint32_t kFlush = 0x001EB9F0u;
        constexpr uint32_t kBufferIndex = 0x00234980u;
        constexpr uint32_t kBufferUsed = 0x0023498Cu;
        constexpr uint32_t kBuffers = 0x0027CB40u;
        constexpr uint32_t kReply = 0x00280B40u;
        constexpr uint32_t kBatch = 0x11u;
        constexpr int kEntriesShownPerCommand = 24;

        const char *const kNames[17] = {
            "Init", "Quit", "MemAlloc", "MemGetState", "MemSetDirection", "MemGetDirection",
            "MemRestore", "VoiceAlloc", "VoiceFree", "StreamAlloc", "StreamFree", "SetVoice",
            "SetReverb", "Transfer", "MasterVol", "BlockTrans", "BlockVol"};

        PS2Runtime::RecompiledFunction g_original = nullptr;
        std::array<int, 18> g_shown{};
        uint64_t g_flushes = 0;

        const char *nameOf(uint32_t fno)
        {
            return fno < 17u ? kNames[fno] : (fno == kBatch ? "Batch" : "?");
        }

        void dumpWords(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t address, uint32_t bytes)
        {
            for (uint32_t i = 0; i < bytes && i < 0x40u; i += 4u)
                std::fprintf(stderr, " %08X", READ32(address + i));
        }

        void tracedFlush(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t fno = getRegU32(ctx, 4);
            const uint32_t mode = getRegU32(ctx, 5);
            const uint32_t index = READ32(kBufferIndex);
            const uint32_t used = READ32(kBufferUsed);
            const uint32_t buffer = kBuffers + index * 0x2000u;
            ++g_flushes;

            if (fno == kBatch)
            {
                uint32_t counts[17] = {};
                for (uint32_t at = 0; at + 4u <= used;)
                {
                    const uint32_t cmd = READ16(buffer + at);
                    const uint32_t bytes = READ16(buffer + at + 2u) * 2u;
                    if (cmd < 17u)
                    {
                        ++counts[cmd];
                        if (g_shown[cmd] < kEntriesShownPerCommand)
                        {
                            ++g_shown[cmd];
                            std::fprintf(stderr, "[alasd] #%llu batch %s (%u) %u bytes:",
                                         static_cast<unsigned long long>(g_flushes), nameOf(cmd), cmd, bytes);
                            dumpWords(rdram, ctx, runtime, buffer + at + 4u, bytes);
                            std::fputc('\n', stderr);
                        }
                    }
                    at += 4u + bytes;
                }
                if (g_shown[17] < 200)
                {
                    ++g_shown[17];
                    std::fprintf(stderr, "[alasd] #%llu batch mode=%u bytes=%u:",
                                 static_cast<unsigned long long>(g_flushes), mode, used);
                    for (uint32_t c = 0; c < 17u; ++c)
                        if (counts[c] != 0u)
                            std::fprintf(stderr, " %s=%u", kNames[c], counts[c]);
                    std::fputc('\n', stderr);
                }
            }
            else
            {
                std::fprintf(stderr, "[alasd] #%llu call %s (%u) mode=%u bytes=%u:",
                             static_cast<unsigned long long>(g_flushes), nameOf(fno), fno, mode, used);
                dumpWords(rdram, ctx, runtime, buffer, used);
                std::fputc('\n', stderr);
            }

            g_original(rdram, ctx, runtime);

            if (fno != kBatch && mode == 0u)
                std::fprintf(stderr, "[alasd]   reply +0x34=%08X +0x38=%08X\n",
                             READ32(kReply + 0x34u), READ32(kReply + 0x38u));
        }

        void apply(PS2Runtime &runtime)
        {
            if (!std::getenv("BEN10_TRACE_ALASD"))
                return;
            g_original = runtime.lookupFunction(kFlush);
            if (!g_original)
            {
                std::fprintf(stderr, "[alasd] flush function not found, trace disabled\n");
                return;
            }
            runtime.replaceFunction(kFlush, &tracedFlush);
            std::fprintf(stderr, "[alasd] command trace on (BEN10_TRACE_ALASD)\n");
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("ALASD command trace (BEN10_TRACE_ALASD)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::alasd_trace::apply);

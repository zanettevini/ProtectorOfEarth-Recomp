// libsd_native.cpp: Sony's sound library libsd as native functions on the
// port's SPU2 model (decision D18 step 2, findings/23).
//
// Why
//   The game's sound driver ALASD (and CDARB, for audio streams) drive the
//   SPU2 only through libsd (findings/22 s.3-7). PS2Recomp has no SPU2, so
//   the interpreted LIBSD.IRX wrote registers that nothing read. Here the
//   same calls go to the port's SPU2 model (src/audio/spu2), which plays
//   them through the host's audio device.
//
// How it hooks in
//   Patch 0076 lets a program answer an IOP library's imports natively:
//   when an interpreted module (ALASD, CDARB) calls a libsd import, the
//   handler below runs instead of LIBSD.IRX's code. LIBSD.IRX itself is
//   still loaded (its start code is harmless); nothing calls into it.
//   BEN10_NATIVE_LIBSD=0 turns this off (back to the silent IRX).
//   BEN10_TRACE_LIBSD=1 logs the calls (the first ones of each kind);
//   BEN10_TRACE_LIBSD=all logs every call and every batch entry.
//   Before each call the SPU2 catches up with the IOP's clock
//   (spu2AdvanceTo, src/audio/spu2_device.h).
//
// The interface (Sony libsd 3.x as the game's LIBSD.IRX exports it; numbers
// and argument layouts as PS2SDK's libsd.h / libsd-common.h declare them)
//   ordinal  function                                arguments
//   4        sceSdInit(flag)                         0 = cold start
//   5/6      sceSdSetParam(entry, value) / Get       entry = core | voice << 1 | reg << 8
//   7/8      sceSdSetSwitch(entry, mask) / Get       reg 0x13-0x1B: PMON..VMIXER
//   9/10     sceSdSetAddr(entry, addr) / Get         reg 0x1C-0x1F core, 0x20-0x22 voice
//   11/12    sceSdSetCoreAttr(entry, value) / Get    entry = core | attribute (2,4,6,8,0xA)
//   15/16    sceSdProcBatch / ProcBatchEx            8-byte entries {u16 func, u16 entry, u32 value}
//   17/19    sceSdVoiceTrans / VoiceTransStatus      IOP RAM <-> SPU2 RAM
//   18/20    sceSdBlockTrans / BlockTransStatus      the PCM input (not modelled yet)
//   23-25    effect attributes, effect area clear    (reverb not modelled yet)
//   26/27    transfer / SPU2 interrupt handlers
// Voice parameter registers 0-7 (VOLL..VOLXR); core parameters 8 (MMIX) and
// 9-0x12 (MVOLL..MVOLXR, with bit 7 of the low byte set) map one to one to
// spu2::VoiceParam and spu2::CoreParam.
//
// ProcBatchEx: an entry whose voice field is 0x3E (all bits) is applied to
// every voice of the mask in the fourth argument, with the voice put in bits
// 1-5 (as LIBSD.IRX's .text+0x35E8 does; ALASD sends one list per voice this
// way, findings/22 s.7).

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "ps2x/iop/iop_native_imports.h"

#include "audio/spu2_device.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace ben10::libsd_native
{
    namespace
    {
        using ps2x::iop::NativeImportCall;
        using namespace ben10::audio;
        namespace sp = ben10::audio::spu2;

        constexpr uint32_t kIopRamMask = 0x001FFFFFu; // KSEG0/KSEG1 alias the 2 MB

        // BEN10_TRACE_LIBSD=1: the first kTracePerOrdinal calls of each kind;
        // =all: every call, and every entry of every batch.
        bool g_trace = false;
        bool g_traceAll = false;
        std::array<std::atomic<uint32_t>, 32> g_traceCounts{};
        constexpr uint32_t kTracePerOrdinal = 40;

        struct CoreRegs
        {
            uint32_t esa = 0, eea = 0, tsa = 0, irqa = 0;
            uint16_t spdifMode = 0;
            std::array<uint8_t, 16> effectAttr{}; // sceSdEffectAttr as the game wrote it
        };

        struct State
        {
            std::array<CoreRegs, 2> cores{};
            std::array<uint32_t, 2> transHandler{}, transArg{};
            uint32_t spu2Handler = 0, spu2Arg = 0;
            std::array<uint32_t, 2> transCallback{};
            uint32_t irqCallback = 0;
        };

        State &state()
        {
            static State s;
            return s;
        }

        int coreOf(uint32_t entry) { return static_cast<int>(entry & 1u); }
        int voiceOf(uint32_t entry) { return static_cast<int>((entry >> 1) & 0x1Fu); }
        uint32_t regOf(uint32_t entry) { return (entry >> 8) & 0xFFu; }

        void trace(uint32_t ordinal, const char *name, uint32_t a, uint32_t b, uint32_t c, uint32_t result)
        {
            if (!g_trace || ordinal >= g_traceCounts.size())
                return;
            if (g_traceCounts[ordinal].fetch_add(1, std::memory_order_relaxed) < kTracePerOrdinal || g_traceAll)
                std::fprintf(stderr, "[libsd] %s(0x%X, 0x%X, 0x%X) -> 0x%X\n", name, a, b, c, result);
        }

        // ------------------------------------------------- parameters

        void setParam(uint32_t entry, uint16_t value)
        {
            const uint32_t reg = regOf(entry);
            if (reg < 8u)
            {
                if (voiceOf(entry) < sp::kVoicesPerCore)
                    spu2Device()->setVoiceParam(coreOf(entry), voiceOf(entry), static_cast<sp::VoiceParam>(reg), value);
            }
            else if (reg <= 0x12u)
            {
                spu2Device()->setCoreParam(coreOf(entry), static_cast<sp::CoreParam>(reg - 8u), value);
            }
        }

        uint16_t getParam(uint32_t entry)
        {
            const uint32_t reg = regOf(entry);
            if (reg < 8u)
                return voiceOf(entry) < sp::kVoicesPerCore
                           ? spu2Device()->voiceParam(coreOf(entry), voiceOf(entry), static_cast<sp::VoiceParam>(reg))
                           : 0u;
            if (reg <= 0x12u)
                return spu2Device()->coreParam(coreOf(entry), static_cast<sp::CoreParam>(reg - 8u));
            return 0u;
        }

        void setSwitch(uint32_t entry, uint32_t value)
        {
            const uint32_t reg = regOf(entry);
            if (reg >= 0x13u && reg <= 0x1Bu)
                spu2Device()->setSwitch(coreOf(entry), static_cast<sp::Switch>(reg - 0x13u), value);
        }

        uint32_t getSwitch(uint32_t entry)
        {
            const uint32_t reg = regOf(entry);
            if (reg >= 0x13u && reg <= 0x1Bu)
                return spu2Device()->getSwitch(coreOf(entry), static_cast<sp::Switch>(reg - 0x13u));
            return 0u;
        }

        void setAddr(uint32_t entry, uint32_t value)
        {
            const uint32_t reg = regOf(entry);
            CoreRegs &core = state().cores[coreOf(entry)];
            switch (reg)
            {
            case 0x1Cu: core.esa = value; break;  // effect area start (reverb: not modelled)
            case 0x1Du: core.eea = value; break;  // effect area end
            case 0x1Eu: core.tsa = value; break;  // transfer start address (manual I/O)
            case 0x1Fu: core.irqa = value; break; // interrupt address (not modelled)
            case 0x20u:
            case 0x21u:
            case 0x22u:
                if (voiceOf(entry) < sp::kVoicesPerCore)
                    spu2Device()->setVoiceAddr(coreOf(entry), voiceOf(entry), static_cast<sp::VoiceAddr>(reg - 0x20u), value);
                break;
            default: break;
            }
        }

        uint32_t getAddr(uint32_t entry)
        {
            const uint32_t reg = regOf(entry);
            const CoreRegs &core = state().cores[coreOf(entry)];
            switch (reg)
            {
            case 0x1Cu: return core.esa;
            case 0x1Du: return core.eea;
            case 0x1Eu: return core.tsa;
            case 0x1Fu: return core.irqa;
            case 0x20u:
            case 0x21u:
            case 0x22u:
                return voiceOf(entry) < sp::kVoicesPerCore
                           ? spu2Device()->voiceAddr(coreOf(entry), voiceOf(entry), static_cast<sp::VoiceAddr>(reg - 0x20u))
                           : 0u;
            default: return 0u;
            }
        }

        // Core attributes (entry = core | attribute): the bits of the core's
        // ATTR register they stand for.
        void setCoreAttr(uint32_t entry, uint32_t value)
        {
            const int core = coreOf(entry);
            auto device = spu2Device();
            uint16_t attr = device->coreAttr(core);
            auto setBit = [&](int bit) { attr = static_cast<uint16_t>(value ? (attr | (1u << bit)) : (attr & ~(1u << bit))); };
            switch (entry & ~1u)
            {
            case 0x2u: setBit(7); break;  // SD_CORE_EFFECT_ENABLE
            case 0x4u: setBit(6); break;  // SD_CORE_IRQ_ENABLE
            case 0x6u: setBit(14); break; // SD_CORE_MUTE_ENABLE
            case 0x8u:                    // SD_CORE_NOISE_CLK (bits 8-13)
                attr = static_cast<uint16_t>((attr & ~0x3F00u) | ((value & 0x3Fu) << 8));
                break;
            case 0xAu: state().cores[core].spdifMode = static_cast<uint16_t>(value); break;
            default: break;
            }
            device->setCoreAttr(core, attr);
        }

        uint32_t getCoreAttr(uint32_t entry)
        {
            const int core = coreOf(entry);
            const uint16_t attr = spu2Device()->coreAttr(core);
            switch (entry & ~1u)
            {
            case 0x2u: return (attr >> 7) & 1u;
            case 0x4u: return (attr >> 6) & 1u;
            case 0x6u: return (attr >> 14) & 1u;
            case 0x8u: return (attr >> 8) & 0x3Fu;
            case 0xAu: return state().cores[core].spdifMode;
            default: return 0u;
            }
        }

        // ------------------------------------------------- batches

        int32_t procBatch(NativeImportCall &call, uint32_t batch, uint32_t rets, uint32_t count, uint32_t voices)
        {
            int32_t done = 0;
            auto writeRet = [&](uint32_t value) {
                if (rets)
                    (void)call.writeMemory((rets & kIopRamMask) + 4u * static_cast<uint32_t>(done), &value, 4);
            };
            for (uint32_t i = 0; i < count; ++i)
            {
                uint8_t raw[8] = {};
                if (!call.readMemory((batch & kIopRamMask) + 8u * i, raw, sizeof(raw)))
                    break;
                const uint32_t func = raw[0] | (raw[1] << 8);
                const uint32_t entry = raw[2] | (raw[3] << 8);
                const uint32_t value = raw[4] | (raw[5] << 8) | (raw[6] << 16) | (static_cast<uint32_t>(raw[7]) << 24);
                const bool allVoices = (entry & 0x3Eu) == 0x3Eu;
                if (g_traceAll)
                    std::fprintf(stderr, "[libsd]   batch func=0x%X entry=0x%04X value=0x%X voices=0x%X\n",
                                 func, entry, value, voices);
                uint32_t result = 0;
                switch (func)
                {
                case 0x01u: // SD_BATCH_SETPARAM
                case 0x03u: // SD_BATCH_SETADDR
                    if (!allVoices)
                    {
                        func == 0x01u ? setParam(entry, static_cast<uint16_t>(value)) : setAddr(entry, value);
                    }
                    else
                    {
                        for (uint32_t v = 0; v < 24u; ++v)
                        {
                            if (!(voices & (1u << v)))
                                continue;
                            const uint32_t one = (entry & 0xFFC1u) | (v << 1);
                            func == 0x01u ? setParam(one, static_cast<uint16_t>(value)) : setAddr(one, value);
                            ++done;
                        }
                        --done;
                    }
                    break;
                case 0x11u: // SD_BATCH_GETPARAM
                case 0x13u: // SD_BATCH_GETADDR
                    if (!allVoices)
                    {
                        result = func == 0x11u ? getParam(entry) : getAddr(entry);
                    }
                    else
                    {
                        for (uint32_t v = 0; v < 24u; ++v)
                        {
                            if (!(voices & (1u << v)))
                                continue;
                            const uint32_t one = (entry & 0xFFC1u) | (v << 1);
                            result = func == 0x11u ? getParam(one) : getAddr(one);
                            writeRet(result);
                            ++done;
                        }
                        --done;
                    }
                    break;
                case 0x02u: setSwitch(entry, value); break;            // SD_BATCH_SETSWITCH
                case 0x12u: result = getSwitch(entry); break;          // SD_BATCH_GETSWITCH
                case 0x04u: setCoreAttr(entry, value); break;          // SD_BATCH_SETCORE
                case 0x14u: result = getCoreAttr(entry); break;        // SD_BATCH_GETCORE
                case 0x05u:                                            // SD_BATCH_WRITEIOP: *(u32 *)value = entry
                    (void)call.writeMemory(value & kIopRamMask, &entry, 4);
                    break;
                default:
                    // 0x06/0x07 write to EE memory over SIF: not used by the game.
                    std::fprintf(stderr, "[libsd] batch function 0x%X not supported\n", func);
                    return -1 - done;
                }
                writeRet(result);
                ++done;
            }
            return done;
        }

        // ------------------------------------------------- transfers

        int32_t voiceTrans(NativeImportCall &call, uint32_t channel, uint32_t mode, uint32_t iopAddress,
                           uint32_t spuAddress, uint32_t size)
        {
            channel &= 1u;
            std::vector<uint8_t> data(size);
            switch (mode & 3u)
            {
            case 0u: // SD_TRANS_WRITE: IOP RAM -> SPU2 RAM
                if (size && !call.readMemory(iopAddress & kIopRamMask, data.data(), size))
                    return -1;
                if (size && !spu2Device()->writeRam(spuAddress, data.data(), size))
                    return -1;
                break;
            case 1u: // SD_TRANS_READ: SPU2 RAM -> IOP RAM
                if (size && !spu2Device()->readRam(spuAddress, data.data(), size))
                    return -1;
                if (size && !call.writeMemory(iopAddress & kIopRamMask, data.data(), size))
                    return -1;
                break;
            default: // SD_TRANS_STOP: nothing is ever in flight
                return 0;
            }
            // The copy is done at once; the completion handler runs a little
            // later, as the DMA interrupt would.
            const State &s = state();
            if (s.transHandler[channel])
                call.scheduleGuestCall(s.transHandler[channel], channel, s.transArg[channel], 2000u);
            else if (s.transCallback[channel])
                call.scheduleGuestCall(s.transCallback[channel], 0u, 0u, 2000u);
            return static_cast<int32_t>(size);
        }

        uint16_t note2Pitch(uint32_t centerNote, uint32_t centerFine, uint32_t note, int32_t fine)
        {
            // 0x1000 = the sample's own rate at centerNote; 12 notes an
            // octave, 128 fine steps a note.
            const double semis = (static_cast<double>(note) - centerNote) +
                                 (static_cast<double>(fine) - static_cast<double>(centerFine)) / 128.0;
            const double pitch = 4096.0 * std::pow(2.0, semis / 12.0);
            return static_cast<uint16_t>(std::min(pitch, 65535.0));
        }

        // ------------------------------------------------- dispatch

        bool handle(uint32_t ordinal, NativeImportCall &call)
        {
            // The chip first catches up with the IOP's clock, so this call
            // sees (and changes) it at the right moment (spu2_device.h).
            spu2AdvanceTo(call.cycles());
            const uint32_t a0 = call.argument(0), a1 = call.argument(1), a2 = call.argument(2), a3 = call.argument(3);
            uint32_t result = 0;
            switch (ordinal)
            {
            case 1u:
            case 3u: // _retonly
                break;
            case 2u: // sceSdQuit
                break;
            case 4u: // sceSdInit(flag): 0 = cold start (registers to their reset values)
                if ((a0 & 1u) == 0u)
                {
                    spu2Device()->reset();
                    state() = State{};
                }
                spu2StartOutput();
                trace(ordinal, "sceSdInit", a0, 0, 0, 0);
                break;
            case 5u: setParam(a0 & 0xFFFFu, static_cast<uint16_t>(a1)); trace(ordinal, "sceSdSetParam", a0, a1, 0, 0); break;
            case 6u: result = getParam(a0 & 0xFFFFu); trace(ordinal, "sceSdGetParam", a0, 0, 0, result); break;
            case 7u: setSwitch(a0 & 0xFFFFu, a1); trace(ordinal, "sceSdSetSwitch", a0, a1, 0, 0); break;
            case 8u: result = getSwitch(a0 & 0xFFFFu); trace(ordinal, "sceSdGetSwitch", a0, 0, 0, result); break;
            case 9u: setAddr(a0 & 0xFFFFu, a1); trace(ordinal, "sceSdSetAddr", a0, a1, 0, 0); break;
            case 10u: result = getAddr(a0 & 0xFFFFu); trace(ordinal, "sceSdGetAddr", a0, 0, 0, result); break;
            case 11u: setCoreAttr(a0 & 0xFFFFu, a1); trace(ordinal, "sceSdSetCoreAttr", a0, a1, 0, 0); break;
            case 12u: result = getCoreAttr(a0 & 0xFFFFu); trace(ordinal, "sceSdGetCoreAttr", a0, 0, 0, result); break;
            case 13u: result = note2Pitch(a0 & 0xFFFFu, a1 & 0xFFFFu, a2 & 0xFFFFu, static_cast<int16_t>(a3)); break;
            case 14u: result = 0u; break; // sceSdPitch2Note: not used by the game
            case 15u:
                result = static_cast<uint32_t>(procBatch(call, a0, a1, a2, 0u));
                trace(ordinal, "sceSdProcBatch", a0, a1, a2, result);
                break;
            case 16u:
                result = static_cast<uint32_t>(procBatch(call, a0, a1, a2, a3));
                trace(ordinal, "sceSdProcBatchEx", a0, a2, a3, result);
                break;
            case 17u:
                result = static_cast<uint32_t>(voiceTrans(call, a0, a1, a2, a3, call.argument(4)));
                trace(ordinal, "sceSdVoiceTrans", a0, a3, call.argument(4), result);
                break;
            case 18u: // sceSdBlockTrans: the cores' PCM input is not modelled yet
                trace(ordinal, "sceSdBlockTrans(not modelled)", a0, a1, a3, 0);
                result = 0u;
                break;
            case 19u: result = 1u; break; // sceSdVoiceTransStatus: always finished
            case 20u: result = 0u; break; // sceSdBlockTransStatus: nothing playing
            case 21u: // sceSdSetTransCallback(core, cb) -> previous
                result = state().transCallback[a0 & 1u];
                state().transCallback[a0 & 1u] = a1;
                break;
            case 22u: // sceSdSetIRQCallback(cb) -> previous
                result = state().irqCallback;
                state().irqCallback = a0;
                break;
            case 23u: // sceSdSetEffectAttr(core, attr*): kept for the reverb to come
            {
                auto &attr = state().cores[a0 & 1u].effectAttr;
                (void)call.readMemory(a1 & kIopRamMask, attr.data(), attr.size());
                trace(ordinal, "sceSdSetEffectAttr", a0, a1, 0, 0);
                break;
            }
            case 24u: // sceSdGetEffectAttr(core, attr*)
            {
                const auto &attr = state().cores[a0 & 1u].effectAttr;
                (void)call.writeMemory(a1 & kIopRamMask, attr.data(), attr.size());
                break;
            }
            case 25u: // sceSdClearEffectWorkArea(core, channel, mode): no effect area yet
                trace(ordinal, "sceSdClearEffectWorkArea", a0, a1, a2, 0);
                break;
            case 26u: // sceSdSetTransIntrHandler(channel, func, arg) -> previous
                result = state().transHandler[a0 & 1u];
                state().transHandler[a0 & 1u] = a1;
                state().transArg[a0 & 1u] = a2;
                trace(ordinal, "sceSdSetTransIntrHandler", a0, a1, a2, result);
                break;
            case 27u: // sceSdSetSpu2IntrHandler(func, arg) -> previous (no SPU2 interrupt yet)
                result = state().spu2Handler;
                state().spu2Handler = a0;
                state().spu2Arg = a1;
                break;
            default:
                std::fprintf(stderr, "[libsd] import %u not supported natively\n", ordinal);
                return false;
            }
            call.setResult(result);
            return true;
        }

        void apply(PS2Runtime &)
        {
            if (const char *v = std::getenv("BEN10_NATIVE_LIBSD"); v && v[0] == '0')
            {
                std::fprintf(stderr, "[libsd] native libsd off (BEN10_NATIVE_LIBSD=0): LIBSD.IRX runs, no sound\n");
                return;
            }
            if (const char *t = std::getenv("BEN10_TRACE_LIBSD"))
            {
                g_trace = true;
                g_traceAll = std::string_view(t) == "all";
            }
            ps2x::iop::registerNativeImportLibrary("libsd", &handle);
            std::fprintf(stderr, "[libsd] native libsd on the port's SPU2 model\n");
        }
    }
}

PS2_REGISTER_GAME_OVERRIDE("Native libsd on the SPU2 model", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::libsd_native::apply);

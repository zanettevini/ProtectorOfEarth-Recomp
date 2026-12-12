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
//   18/20    sceSdBlockTrans / BlockTransStatus      IOP RAM -> a core's PCM input
//   23-25    effect attributes, effect area clear    (the reverb presets, findings/24)
//   26/27    transfer / SPU2 interrupt handlers
// Voice parameter registers 0-7 (VOLL..VOLXR); core parameters 8 (MMIX) and
// 9-0x12 (MVOLL..MVOLXR, with bit 7 of the low byte set) map one to one to
// spu2::VoiceParam and spu2::CoreParam.
//
// sceSdBlockTrans(core, mode, buffer, size) in loop write mode (mode 0x10,
// the one the game uses, findings/25 s.5): the buffer is two halves played
// one after the other, forever. Each half is 0x800 bytes for 0x1000-byte
// buffers, in the SPU2's input layout: blocks of 0x200 bytes of left
// samples then 0x200 bytes of right samples (256 frames a block). When a
// half starts, its frames go into the core's input queue in the model and
// the transfer interrupt handler runs (the module refills the other half);
// sceSdBlockTransStatus returns the half in progress in bit 24, as libsd
// does. The half boundaries are timed native callbacks (patch 0082) at the
// SPU2's rate: one frame every 768 IOP cycles.
//
// ProcBatchEx: an entry whose voice field is 0x3E (all bits) is applied to
// every voice of the mask in the fourth argument, with the voice put in bits
// 1-5 (as LIBSD.IRX's .text+0x35E8 does; ALASD sends one list per voice this
// way, findings/22 s.7).

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "ps2x/iop/iop_native_imports.h"

#include "audio/spu2_device.h"
#include "iop/libsd_api.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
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
        bool g_enabled = false; // set by apply() unless BEN10_NATIVE_LIBSD=0
        std::array<std::atomic<uint32_t>, 32> g_traceCounts{};
        constexpr uint32_t kTracePerOrdinal = 40;

        struct CoreRegs
        {
            uint32_t tsa = 0, irqa = 0;
            uint16_t spdifMode = 0;
            // sceSdEffectAttr as libsd keeps it: {int core; int mode; short
            // depth_L, depth_R; int delay; int feedback} (20 bytes).
            uint32_t effectMode = 0;
            int16_t depthL = 0, depthR = 0;
            uint32_t delay = 0, feedback = 0;
        };

        // A looping sceSdBlockTrans in progress on one core.
        struct BlockTrans
        {
            bool active = false;
            uint32_t buffer = 0;     // IOP address of the whole buffer
            uint32_t size = 0;       // bytes (both halves)
            uint32_t half = 0;       // the half being played (bit 24 of the status)
            uint32_t generation = 0; // matches g_blockGeneration[core] while current
        };

        // Bumped on every start, stop and cold init, so the timed callbacks
        // of an older transfer find themselves stale and stop.
        std::array<uint32_t, 2> g_blockGeneration{};

        constexpr uint64_t kIopCyclesPerFrame = 768u; // 36.864 MHz / 48 kHz

        struct State
        {
            std::array<CoreRegs, 2> cores{};
            std::array<BlockTrans, 2> block{};
            std::array<uint32_t, 2> transHandler{}, transArg{};
            // A native IOP module's transfer interrupt handler
            // (ben10::libsd::setNativeTransIntrHandler); used instead of a
            // guest one when set. Setting either clears the other.
            std::array<std::function<void(NativeImportCall &, int)>, 2> nativeTransHandler{};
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
            case 0x1Cu: spu2Device()->setEffectStart(coreOf(entry), value); break; // effect area start
            case 0x1Du: spu2Device()->setEffectEnd(coreOf(entry), value); break;   // effect area end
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
            case 0x1Cu: return spu2Device()->effectStart(coreOf(entry));
            case 0x1Du: return spu2Device()->effectEnd(coreOf(entry));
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

        // ------------------------------------------------- reverb presets
        //
        // The ten effect modes (SD_EFFECT_MODE_OFF .. PIPE). The game's
        // LIBSD.IRX keeps them in its data as 17 words per mode: a register
        // mask (0 = all, the value of every entry) and 16 words = 32 halfwords
        // of register values; the 16 words are identical to PS2SDK's
        // iop/sound/libsd/src/effect.c EffectParams (checked word by word).
        // Halfword order (psx-spx PS1 names): dAPF1, dAPF2, vIIR, vCOMB1-4,
        // vWALL, vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2,
        // mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4,
        // mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2, vLIN, vRIN.
        constexpr uint32_t kEffectPresets[10][16] = {
            {0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00010001, 0x00000000, 0x00000000,
             0x00000000, 0x00010001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000},
            {0x005B007D, 0x54B86D80, 0x0000BED0, 0xBA800000, 0x53005800, 0x033304D6, 0x022703F0, 0x01EF0374,
             0x01B70336, 0x01B60335, 0x01B50334, 0x01B50334, 0x01B50334, 0x013601B4, 0x005C00B8, 0x80008000},
            {0x00250033, 0x4FA870F0, 0x4410BCE0, 0x9C00C0F0, 0x4EC05280, 0x031B03E4, 0x02AF03A4, 0x02660372,
             0x025D031C, 0x018E025C, 0x0135022F, 0x00B701D2, 0x00B5018F, 0x008000B4, 0x0026004C, 0x80008000},
            {0x007F00B1, 0x4FA870F0, 0x4510BCE0, 0xB4C0BEF0, 0x4EC05280, 0x076B0904, 0x065F0824, 0x061607A2,
             0x05ED076C, 0x042E05EC, 0x0305050F, 0x02B70462, 0x0265042F, 0x01B20264, 0x00800100, 0x80008000},
            {0x00A900E3, 0x4FA86F60, 0x4510BCE0, 0xA680BEF0, 0x52C05680, 0x0B580DFB, 0x0A3C0D09, 0x09730BD9,
             0x08DA0B59, 0x05E908D9, 0x04B007EC, 0x03D206EF, 0x031D05EA, 0x0238031C, 0x00AA0154, 0x80008000},
            {0x013901A5, 0x50006000, 0xB8004C00, 0xC000BC00, 0x5C006000, 0x11BB15BA, 0x10BD14C2, 0x0DC111BC,
             0x0DC311C0, 0x09C10DC0, 0x07C10BC4, 0x06CD0A00, 0x05C109C2, 0x041A05C0, 0x013A0274, 0x80008000},
            {0x0231033D, 0x50007E00, 0xB000B400, 0xB0004C00, 0x54006000, 0x1A311ED6, 0x183B1D14, 0x16B21BC2,
             0x15EF1A32, 0x105515EE, 0x0F2D1334, 0x0C5D11F6, 0x0AE11056, 0x07A20AE0, 0x02320464, 0x80008000},
            {0x00030003, 0x7FFF7FFF, 0x00000000, 0x81000000, 0x00000000, 0x0FFD1FFD, 0x00091009, 0x00000000,
             0x00091009, 0x1FFF1FFF, 0x1FFE1FFE, 0x1FFE1FFE, 0x1FFE1FFE, 0x10041008, 0x00040008, 0x80008000},
            {0x00030003, 0x7FFF7FFF, 0x00000000, 0x00000000, 0x00000000, 0x0FFD1FFD, 0x00091009, 0x00000000,
             0x00091009, 0x1FFF1FFF, 0x1FFE1FFE, 0x1FFE1FFE, 0x1FFE1FFE, 0x10041008, 0x00040008, 0x80008000},
            {0x00130017, 0x4FA870F0, 0x4510BCE0, 0x8500BEF0, 0x54C05F80, 0x02AF0371, 0x01DF02E5, 0x01D702B0,
             0x026A0358, 0x011E01D6, 0x00B1012D, 0x0059011F, 0x00E301A0, 0x00400058, 0x00140028, 0x80008000},
        };
        // Each mode's work area in units of 8 bytes (LIBSD.IRX's table just
        // before the presets; PS2SDK's EffectSizes << 1).
        constexpr uint32_t kEffectAreaUnits[10] = {0x2, 0x4D8, 0x3E8, 0x908, 0xDFC, 0x15BC, 0x1ED8, 0x3008, 0x3008, 0x780};

        // The work area of a mode: it ends at the core's EEA (LIBSD.IRX
        // .text+0x97C and +0xD08: start = EEA - (units * 8 - 1)).
        uint32_t effectAreaStart(int core, uint32_t mode)
        {
            return spu2Device()->effectEnd(core) - (kEffectAreaUnits[mode] * 8u - 1u);
        }

        int32_t clearEffectWorkArea(int core, uint32_t mode)
        {
            if (mode > 9u)
                return -100;
            if (mode == 0u)
                return 0; // "off" has no area to clear
            const uint32_t start = effectAreaStart(core, mode);
            const std::vector<uint8_t> zeros(kEffectAreaUnits[mode] * 8u, 0);
            (void)spu2Device()->writeRam(start, zeros.data(), zeros.size());
            return 0;
        }

        // sceSdSetEffectAttr as LIBSD.IRX .text+0xC2C does it: pick the
        // preset, adjust echo/delay by the attributes, set EVOL from the
        // depths, write the registers and the area start, optionally clear
        // the area (mode bit 0x100), with effects off while it changes.
        int32_t setEffectAttrRaw(int core, const uint8_t (&raw)[20])
        {
            auto word = [&](int at) { return raw[at] | (raw[at + 1] << 8) | (raw[at + 2] << 16) | (static_cast<uint32_t>(raw[at + 3]) << 24); };
            auto half = [&](int at) { return static_cast<int16_t>(raw[at] | (raw[at + 1] << 8)); };
            const uint32_t modeField = word(4);
            const bool clear = (modeField & 0x100u) != 0u;
            const uint32_t mode = modeField & 0xFFu;
            if (mode > 9u)
                return -100;

            CoreRegs &regs = state().cores[core];
            const uint32_t lastMode = regs.effectMode;
            regs.effectMode = mode;
            regs.depthL = half(8);
            regs.depthR = half(10);
            regs.delay = mode == 7u || mode == 8u ? word(12) : 0u;
            regs.feedback = mode == 7u || mode == 8u ? word(16) : 0u;

            uint16_t d[32];
            for (int i = 0; i < 16; ++i)
            {
                d[2 * i] = static_cast<uint16_t>(kEffectPresets[mode][i]);
                d[2 * i + 1] = static_cast<uint16_t>(kEffectPresets[mode][i] >> 16);
            }
            if (mode == 7u || mode == 8u)
            {
                // Echo and delay: the attribute's delay moves the reflection
                // addresses, its feedback becomes vWALL (both modes, as
                // LIBSD.IRX .text+0xF30 and PS2SDK do).
                const uint16_t delay = static_cast<uint16_t>((word(12) + 1u) << 5);
                d[10] = static_cast<uint16_t>((delay << 1) - d[0]);
                d[11] = static_cast<uint16_t>(delay - d[1]);
                d[16] = static_cast<uint16_t>(d[17] + delay);
                d[12] = static_cast<uint16_t>(d[13] + delay);
                d[27] = static_cast<uint16_t>(d[29] + delay);
                d[26] = static_cast<uint16_t>(d[28] + delay);
                const uint32_t fb = word(16);
                d[7] = static_cast<uint16_t>(((fb << 7) + fb) << 1);
            }

            // (One spu2Device() lock per statement: the lock is not recursive.)
            const uint16_t attr = spu2Device()->coreAttr(core);
            const bool wasOn = (attr & 0x80u) != 0u;
            if (wasOn)
                spu2Device()->setCoreAttr(core, static_cast<uint16_t>(attr & ~0x80u));
            if (wasOn && clear)
                (void)clearEffectWorkArea(core, lastMode);

            {
                auto device = spu2Device();
                device->setCoreParam(core, sp::CoreParam::EvolL, static_cast<uint16_t>(regs.depthL));
                device->setCoreParam(core, sp::CoreParam::EvolR, static_cast<uint16_t>(regs.depthR));
                // Address registers: preset value v is v * 4 words (libsd
                // writes v >> 14 and v << 2 to the register pair).
                auto words = [&](int i) { return static_cast<uint32_t>(d[i]) << 2; };
                sp::ReverbRegs r;
                r.apf1Size = words(0);
                r.apf2Size = words(1);
                r.iirVol = static_cast<int16_t>(d[2]);
                r.comb1Vol = static_cast<int16_t>(d[3]);
                r.comb2Vol = static_cast<int16_t>(d[4]);
                r.comb3Vol = static_cast<int16_t>(d[5]);
                r.comb4Vol = static_cast<int16_t>(d[6]);
                r.wallVol = static_cast<int16_t>(d[7]);
                r.apf1Vol = static_cast<int16_t>(d[8]);
                r.apf2Vol = static_cast<int16_t>(d[9]);
                r.sameLDst = words(10);
                r.sameRDst = words(11);
                r.comb1LSrc = words(12);
                r.comb1RSrc = words(13);
                r.comb2LSrc = words(14);
                r.comb2RSrc = words(15);
                r.sameLSrc = words(16);
                r.sameRSrc = words(17);
                r.diffLDst = words(18);
                r.diffRDst = words(19);
                r.comb3LSrc = words(20);
                r.comb3RSrc = words(21);
                r.comb4LSrc = words(22);
                r.comb4RSrc = words(23);
                r.diffLSrc = words(24);
                r.diffRSrc = words(25);
                r.apf1LDst = words(26);
                r.apf1RDst = words(27);
                r.apf2LDst = words(28);
                r.apf2RDst = words(29);
                r.inCoefL = static_cast<int16_t>(d[30]);
                r.inCoefR = static_cast<int16_t>(d[31]);
                device->setReverb(core, r);
            }
            const uint32_t areaStart = effectAreaStart(core, mode);
            spu2Device()->setEffectStart(core, areaStart);
            if (clear)
                (void)clearEffectWorkArea(core, mode);
            if (wasOn)
                spu2Device()->setCoreAttr(core, attr);
            return 0;
        }

        int32_t setEffectAttr(NativeImportCall &call, int core, uint32_t attrAddress)
        {
            uint8_t raw[20] = {};
            (void)call.readMemory(attrAddress & kIopRamMask, raw, sizeof(raw));
            return setEffectAttrRaw(core, raw);
        }

        // ------------------------------------------------- batches

        // readEntry(i, raw) fills the 8 bytes of entry i (false stops).
        template <typename ReadEntry>
        int32_t procBatchWith(NativeImportCall &call, ReadEntry readEntry, uint32_t rets, uint32_t count, uint32_t voices)
        {
            int32_t done = 0;
            auto writeRet = [&](uint32_t value) {
                if (rets)
                    (void)call.writeMemory((rets & kIopRamMask) + 4u * static_cast<uint32_t>(done), &value, 4);
            };
            for (uint32_t i = 0; i < count; ++i)
            {
                uint8_t raw[8] = {};
                if (!readEntry(i, raw))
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

        int32_t procBatch(NativeImportCall &call, uint32_t batch, uint32_t rets, uint32_t count, uint32_t voices)
        {
            return procBatchWith(
                call,
                [&](uint32_t i, uint8_t (&raw)[8]) {
                    return call.readMemory((batch & kIopRamMask) + 8u * i, raw, sizeof(raw));
                },
                rets, count, voices);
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
            if (const auto &native = s.nativeTransHandler[channel & 1u])
                call.scheduleNativeCall([native, channel](NativeImportCall &next)
                                        { native(next, static_cast<int>(channel & 1u)); },
                                        2000u);
            else if (s.transHandler[channel])
                call.scheduleGuestCall(s.transHandler[channel], channel, s.transArg[channel], 2000u);
            else if (s.transCallback[channel])
                call.scheduleGuestCall(s.transCallback[channel], 0u, 0u, 2000u);
            return static_cast<int32_t>(size);
        }

        // One half of a block transfer: reads it from IOP RAM (left/right
        // blocks of 0x200 bytes) into the core's input queue. Returns the
        // frames it holds.
        uint32_t queueBlockHalf(NativeImportCall &call, int core)
        {
            const BlockTrans &b = state().block[core];
            const uint32_t halfBytes = b.size / 2u;
            std::vector<uint8_t> raw(halfBytes);
            if (halfBytes == 0u || !call.readMemory((b.buffer + b.half * halfBytes) & kIopRamMask, raw.data(), halfBytes))
                return 0u;
            constexpr uint32_t kBlockBytes = 0x200u;   // one channel's block
            constexpr uint32_t kBlockFrames = kBlockBytes / 2u;
            std::vector<int16_t> left, right;
            for (uint32_t at = 0; at + 2u * kBlockBytes <= halfBytes; at += 2u * kBlockBytes)
            {
                for (uint32_t i = 0; i < kBlockFrames; ++i)
                {
                    left.push_back(static_cast<int16_t>(raw[at + 2u * i] | (raw[at + 2u * i + 1u] << 8)));
                    right.push_back(static_cast<int16_t>(raw[at + kBlockBytes + 2u * i] |
                                                         (raw[at + kBlockBytes + 2u * i + 1u] << 8)));
                }
            }
            (void)spu2Device()->pushInput(core, left.data(), right.data(), left.size());
            return static_cast<uint32_t>(left.size());
        }

        // A half boundary: the next half starts (its frames are queued), the
        // module's handler runs, and the following boundary is scheduled.
        void blockBoundary(NativeImportCall &call, int core, uint32_t generation)
        {
            if (generation != g_blockGeneration[core] || !state().block[core].active)
                return; // stopped or restarted since
            spu2AdvanceTo(call.cycles()); // the previous half has played out
            BlockTrans &b = state().block[core];
            b.half ^= 1u;
            const uint32_t frames = queueBlockHalf(call, core);
            const State &s = state();
            if (const auto &native = s.nativeTransHandler[core])
                call.scheduleNativeCall([native, core](NativeImportCall &next) { native(next, core); }, 0u);
            else if (s.transHandler[core])
                call.scheduleGuestCall(s.transHandler[core], static_cast<uint32_t>(core), s.transArg[core], 0u);
            else if (s.transCallback[core])
                call.scheduleGuestCall(s.transCallback[core], 0u, 0u, 0u);
            const uint64_t delay = std::max<uint64_t>(frames, 1u) * kIopCyclesPerFrame;
            call.scheduleNativeCall([core, generation](NativeImportCall &next) { blockBoundary(next, core, generation); },
                                    delay);
        }

        int32_t blockTrans(NativeImportCall &call, int core, uint32_t mode, uint32_t buffer, uint32_t size)
        {
            BlockTrans &b = state().block[core];
            switch (mode & 3u)
            {
            case 2u: // SD_TRANS_STOP: returns where the transfer was
            {
                const uint32_t position = b.active ? b.buffer + b.half * (b.size / 2u) : 0u;
                b = BlockTrans{};
                ++g_blockGeneration[core];
                spu2Device()->clearInput(core);
                return static_cast<int32_t>(position & 0xFFFFFFu);
            }
            case 0u: // SD_TRANS_WRITE: IOP RAM -> the core's PCM input
                break;
            default: // reading the cores' output back is not used by the game
                std::fprintf(stderr, "[libsd] sceSdBlockTrans mode 0x%X not supported\n", mode);
                return -1;
            }
            if ((mode & 0x10u) == 0u)
            {
                // One-shot mode: not used by the game; play it once anyway.
                std::fprintf(stderr, "[libsd] sceSdBlockTrans one-shot mode played as a single half\n");
            }
            ++g_blockGeneration[core];
            spu2Device()->clearInput(core);
            b.active = true;
            b.buffer = buffer;
            b.size = (mode & 0x10u) ? size : size * 2u; // one-shot: the whole buffer is "half 0"
            b.half = 0u;
            b.generation = g_blockGeneration[core];
            const uint32_t frames = queueBlockHalf(call, core);
            if ((mode & 0x10u) != 0u)
            {
                const uint32_t generation = b.generation;
                call.scheduleNativeCall([core, generation](NativeImportCall &next) { blockBoundary(next, core, generation); },
                                        std::max<uint64_t>(frames, 1u) * kIopCyclesPerFrame);
            }
            return 0;
        }

        uint32_t blockTransStatus(int core)
        {
            const BlockTrans &b = state().block[core];
            if (!b.active)
                return 0u;
            // Bit 24: the half in progress; low 24 bits: where its DMA is.
            return (b.half << 24) | ((b.buffer + b.half * (b.size / 2u)) & 0xFFFFFFu);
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
                    ++g_blockGeneration[0]; // block transfers stop
                    ++g_blockGeneration[1];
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
            case 18u: // sceSdBlockTrans(core, mode, buffer, size)
                result = static_cast<uint32_t>(blockTrans(call, static_cast<int>(a0 & 1u), a1, a2, a3));
                trace(ordinal, "sceSdBlockTrans", a0, a1, a3, result);
                break;
            case 19u: result = 1u; break; // sceSdVoiceTransStatus: always finished
            case 20u: // sceSdBlockTransStatus(core, flag)
                result = blockTransStatus(static_cast<int>(a0 & 1u));
                trace(ordinal, "sceSdBlockTransStatus", a0, a1, 0, result);
                break;
            case 21u: // sceSdSetTransCallback(core, cb) -> previous
                result = state().transCallback[a0 & 1u];
                state().transCallback[a0 & 1u] = a1;
                break;
            case 22u: // sceSdSetIRQCallback(cb) -> previous
                result = state().irqCallback;
                state().irqCallback = a0;
                break;
            case 23u: // sceSdSetEffectAttr(core, attr*)
            {
                result = static_cast<uint32_t>(setEffectAttr(call, static_cast<int>(a0 & 1u), a1));
                const CoreRegs &r = state().cores[a0 & 1u];
                if (g_trace)
                    std::fprintf(stderr, "[libsd] sceSdSetEffectAttr(core %u): mode %u depth %d/%d delay %u feedback %u -> %d\n",
                                 a0 & 1u, r.effectMode, r.depthL, r.depthR, r.delay, r.feedback,
                                 static_cast<int32_t>(result));
                break;
            }
            case 24u: // sceSdGetEffectAttr(core, attr*)
            {
                const CoreRegs &r = state().cores[a0 & 1u];
                uint8_t raw[20] = {};
                auto put32 = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) raw[at + i] = static_cast<uint8_t>(v >> (8 * i)); };
                put32(0, a0 & 1u);
                put32(4, r.effectMode);
                put32(8, static_cast<uint16_t>(r.depthL) | (static_cast<uint32_t>(static_cast<uint16_t>(r.depthR)) << 16));
                put32(12, r.delay);
                put32(16, r.feedback);
                (void)call.writeMemory(a1 & kIopRamMask, raw, sizeof(raw));
                break;
            }
            case 25u: // sceSdClearEffectWorkArea(core, channel, mode)
                result = static_cast<uint32_t>(clearEffectWorkArea(static_cast<int>(a0 & 1u), a2 & 0xFFu));
                trace(ordinal, "sceSdClearEffectWorkArea", a0, a1, a2, result);
                break;
            case 26u: // sceSdSetTransIntrHandler(channel, func, arg) -> previous
                result = state().transHandler[a0 & 1u];
                state().transHandler[a0 & 1u] = a1;
                state().transArg[a0 & 1u] = a2;
                state().nativeTransHandler[a0 & 1u] = nullptr;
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
            g_enabled = true;
            ps2x::iop::registerNativeImportLibrary("libsd", &handle);
            // No guest module imports libsd in the default native path: CDARB
            // and ALASD use port code, and interpreted fallbacks are served
            // by this import handler. Leave LIBSD.IRX only for explicit HLE.
            ps2x::iop::registerNativeModule("LIBSD.IRX");
            std::fprintf(stderr, "[libsd] native libsd on the port's SPU2 model\n");
        }
    }
}

// ---------------------------------------------------------------------------
// The C++ API for the port's own IOP code (libsd_api.h). Each function does
// what the import of the same name does in handle(): catch the SPU2 up with
// the IOP clock, act, trace with the same line.
namespace ben10::libsd
{
    using namespace ben10::libsd_native;

    bool enabled() { return g_enabled; }

    int32_t init(Context &ctx, uint32_t flag)
    {
        spu2AdvanceTo(ctx.cycles());
        if ((flag & 1u) == 0u)
        {
            spu2Device()->reset();
            state() = State{};
            ++g_blockGeneration[0];
            ++g_blockGeneration[1];
        }
        spu2StartOutput();
        trace(4u, "sceSdInit", flag, 0, 0, 0);
        return 0;
    }

    void setParam(Context &ctx, uint16_t entry, uint16_t value)
    {
        spu2AdvanceTo(ctx.cycles());
        libsd_native::setParam(entry, value);
        trace(5u, "sceSdSetParam", entry, value, 0, 0);
    }

    uint16_t getParam(Context &ctx, uint16_t entry)
    {
        spu2AdvanceTo(ctx.cycles());
        const uint16_t value = libsd_native::getParam(entry);
        trace(6u, "sceSdGetParam", entry, 0, 0, value);
        return value;
    }

    void setSwitch(Context &ctx, uint16_t entry, uint32_t value)
    {
        spu2AdvanceTo(ctx.cycles());
        libsd_native::setSwitch(entry, value);
        trace(7u, "sceSdSetSwitch", entry, value, 0, 0);
    }

    uint32_t getSwitch(Context &ctx, uint16_t entry)
    {
        spu2AdvanceTo(ctx.cycles());
        const uint32_t value = libsd_native::getSwitch(entry);
        trace(8u, "sceSdGetSwitch", entry, 0, 0, value);
        return value;
    }

    void setAddr(Context &ctx, uint16_t entry, uint32_t value)
    {
        spu2AdvanceTo(ctx.cycles());
        libsd_native::setAddr(entry, value);
        trace(9u, "sceSdSetAddr", entry, value, 0, 0);
    }

    uint32_t getAddr(Context &ctx, uint16_t entry)
    {
        spu2AdvanceTo(ctx.cycles());
        const uint32_t value = libsd_native::getAddr(entry);
        trace(10u, "sceSdGetAddr", entry, 0, 0, value);
        return value;
    }

    void setCoreAttr(Context &ctx, uint16_t entry, uint32_t value)
    {
        spu2AdvanceTo(ctx.cycles());
        libsd_native::setCoreAttr(entry, value);
        trace(11u, "sceSdSetCoreAttr", entry, value, 0, 0);
    }

    int32_t procBatchEx(Context &ctx, const BatchEntry *entries, uint32_t count, uint32_t voices)
    {
        spu2AdvanceTo(ctx.cycles());
        const int32_t done = procBatchWith(
            ctx,
            [&](uint32_t i, uint8_t (&raw)[8]) {
                const BatchEntry &e = entries[i];
                raw[0] = static_cast<uint8_t>(e.func);
                raw[1] = static_cast<uint8_t>(e.func >> 8);
                raw[2] = static_cast<uint8_t>(e.entry);
                raw[3] = static_cast<uint8_t>(e.entry >> 8);
                for (int b = 0; b < 4; ++b)
                    raw[4 + b] = static_cast<uint8_t>(e.value >> (8 * b));
                return true;
            },
            0u, count, voices);
        trace(16u, "sceSdProcBatchEx", 0u, count, voices, static_cast<uint32_t>(done));
        return done;
    }

    int32_t voiceTrans(Context &ctx, uint32_t channel, uint32_t mode, uint32_t iopAddress, uint32_t spuAddress,
                       uint32_t size)
    {
        spu2AdvanceTo(ctx.cycles());
        const int32_t result = libsd_native::voiceTrans(ctx, channel, mode, iopAddress, spuAddress, size);
        trace(17u, "sceSdVoiceTrans", channel, spuAddress, size, static_cast<uint32_t>(result));
        return result;
    }

    int32_t voiceTransStatus(Context &ctx, uint32_t channel, uint32_t flag)
    {
        (void)ctx;
        (void)channel;
        (void)flag;
        return 1; // the copy is done at once (handle(): ordinal 19)
    }

    int32_t blockTrans(Context &ctx, uint32_t channel, uint32_t mode, uint32_t iopAddress, uint32_t size)
    {
        spu2AdvanceTo(ctx.cycles());
        const int32_t result = libsd_native::blockTrans(ctx, static_cast<int>(channel & 1u), mode, iopAddress, size);
        trace(18u, "sceSdBlockTrans", channel, mode, size, static_cast<uint32_t>(result));
        return result;
    }

    uint32_t blockTransStatus(Context &ctx, uint32_t channel, uint32_t flag)
    {
        spu2AdvanceTo(ctx.cycles());
        const uint32_t result = libsd_native::blockTransStatus(static_cast<int>(channel & 1u));
        trace(20u, "sceSdBlockTransStatus", channel, flag, 0, result);
        return result;
    }

    int32_t setEffectAttr(Context &ctx, int core, const EffectAttr &attr)
    {
        spu2AdvanceTo(ctx.cycles());
        uint8_t raw[20] = {};
        auto put32 = [&](int at, uint32_t v) {
            for (int b = 0; b < 4; ++b)
                raw[at + b] = static_cast<uint8_t>(v >> (8 * b));
        };
        put32(0, attr.core);
        put32(4, attr.mode);
        put32(8, static_cast<uint16_t>(attr.depthL) | (static_cast<uint32_t>(static_cast<uint16_t>(attr.depthR)) << 16));
        put32(12, attr.delay);
        put32(16, attr.feedback);
        const int32_t result = setEffectAttrRaw(core & 1, raw);
        if (g_trace)
        {
            const CoreRegs &r = state().cores[core & 1];
            std::fprintf(stderr, "[libsd] sceSdSetEffectAttr(core %u): mode %u depth %d/%d delay %u feedback %u -> %d\n",
                         static_cast<uint32_t>(core & 1), r.effectMode, r.depthL, r.depthR, r.delay, r.feedback, result);
        }
        return result;
    }

    int32_t clearEffectWorkArea(Context &ctx, int core, uint32_t channel, uint32_t mode)
    {
        spu2AdvanceTo(ctx.cycles());
        const int32_t result = libsd_native::clearEffectWorkArea(core & 1, mode & 0xFFu);
        trace(25u, "sceSdClearEffectWorkArea", static_cast<uint32_t>(core), channel, mode, static_cast<uint32_t>(result));
        return result;
    }

    uint32_t setTransIntrHandler(Context &ctx, uint32_t channel, uint32_t function, uint32_t argument)
    {
        (void)ctx;
        State &s = state();
        const uint32_t previous = s.transHandler[channel & 1u];
        s.transHandler[channel & 1u] = function;
        s.transArg[channel & 1u] = argument;
        s.nativeTransHandler[channel & 1u] = nullptr;
        trace(26u, "sceSdSetTransIntrHandler", channel, function, argument, previous);
        return previous;
    }

    void setNativeTransIntrHandler(Context &ctx, uint32_t channel, NativeTransIntrHandler handler)
    {
        (void)ctx;
        State &s = state();
        const uint32_t previous = s.transHandler[channel & 1u];
        s.transHandler[channel & 1u] = 0u;
        s.transArg[channel & 1u] = 0u;
        s.nativeTransHandler[channel & 1u] = std::move(handler);
        // Traced as the guest call, with function 0: the trace of the native
        // module and the interpreted one differ only there.
        trace(26u, "sceSdSetTransIntrHandler", channel, 0u, 0u, previous);
    }
}

PS2_REGISTER_GAME_OVERRIDE("Native libsd on the SPU2 model", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::libsd_native::apply);

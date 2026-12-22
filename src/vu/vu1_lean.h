// vu1_lean.h: the helpers of the lean translated VU1 blocks (findings/56,
// the plan in findings/54 s.3).
//
// A translated block (findings/21 s.24) runs each body pair through
// Core::execPairWith, the VU model's own step: the hazard check, the
// operands read from and the results written to the Core's state, the
// exact FMAC model's checks with a branch each, a flag entry per FMAC
// result, the cycle step and its events. For the hot vertex loops that is
// about a hundred host instructions per VU pair (findings/54 s.2).
//
// A lean block runs the same body pairs from host locals instead, and only
// when it can do so with the same results:
// - the translator has checked at build time that no body pair waits for
//   an earlier body pair (every in-flight result it reads is due by its
//   issue cycle), so pair i issues at the entry cycle + i if nothing from
//   before the block makes it wait; the generated code checks that at entry
//   (the masked ready cycles of the exact body, Core::calculatePair-
//   ReadyCycleMasked), along with the state the lean code does not model
//   (a stop request, a PATH1 transfer stepping inside the body, an EFU
//   result or a store in flight, sticky Z/S flags not yet set);
// - VF, VI, ACC, I and Q live in locals; results are written to them, and
//   stores to VU memory are kept in a list, so the Core is not changed
//   while the body runs;
// - every FMAC result goes through the same arithmetic as the exact model's
//   fast path (findings/21 s.10, s.20), and the same test of whether a lane
//   qualifies for it; a lane that does not (an overflow, an underflow, a
//   product outside the safe range) sets `guard`, as does a load from an
//   address one of the body's stores wrote. With `guard` set at the end,
//   nothing is applied and the exact body runs from the same state;
// - MAC and clip flags are computed only for the results something reads:
//   a flag instruction in the body (the translator knows which result it
//   sees: the latest one due by its cycle), or the flag registers after the
//   body (the latest result due by then, and those still in flight);
// - at the end (commit) the locals go back to the state, the stores are
//   written in order, the flag results are applied or queued with the
//   cycles the exact model gives them, the FDIV result is committed or left
//   pending, and the cycle count moves on by the number of body pairs.
// The block's own code after the body (the ready cycles of the last writes,
// the branch pair and its delay slot) then runs as before.
//
// Everything here is inline and specialised on the instruction word at
// build time, like the exact executors (vu/core/vu_core_upper_inl.h,
// vu/core/vu_core_lower_inl.h), whose semantics each helper copies; the
// comments point to the exact code each one follows.

#pragma once

#include "vu/core/vu_core.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#if BEN10_VU_FMAC_SIMD
#define BEN10_VU1_LEAN 1
#include <emmintrin.h>
#if defined(__SSE4_1__)
#include <smmintrin.h>
#endif

namespace ben10::vu
{

struct NativeLean
{
    using Frame = Core::RunFrame;

    // ---- What a word is (shared with the translator) --------------------
    static constexpr uint32_t upperOp(uint32_t w) { return w & 0x3Fu; }
    static constexpr uint32_t upperSpecial(uint32_t w) { return (w & 0x3u) | ((w >> 4) & 0x7Cu); }
    static constexpr uint32_t lowerOpHi(uint32_t w) { return (w >> 25) & 0x7Fu; }
    static constexpr uint32_t lowerFunct(uint32_t w) { return w & 0x3Fu; }
    static constexpr uint32_t lowerFunct2(uint32_t w) { return (w & 0x3u) | ((w >> 4) & 0x7Cu); }

    // The kinds of upper word the lean code runs.
    enum UpperKind : uint8_t
    {
        kUpperNone,   // not supported
        kUpperNop,
        kUpperFmac,   // FMAC arithmetic: result to FD or ACC, a flag entry
        kUpperMinMax, // MAX/MINI (raw operands, vuRawMinMax4)
        kUpperFtoi,
        kUpperItof,
        kUpperAbs,
        kUpperClip,
    };
    // The second operand of an FMAC word.
    enum Source : uint8_t
    {
        kSrcFt,        // FT, four lanes
        kSrcBroadcast, // one lane of FT (op & 3)
        kSrcQ,
        kSrcI,
    };
    // The FMAC operation: result = FS op B, ACC + FS * B, ACC - FS * B;
    // OPMULA/OPMSUB (the cross product, crossOperands).
    enum Op : uint8_t
    {
        kOpAdd,
        kOpSub,
        kOpMul,
        kOpMadd,
        kOpMsub,
        kOpOpmula,
        kOpOpmsub,
    };
    struct UpperInfo
    {
        UpperKind kind = kUpperNone;
        Op op = kOpAdd;
        Source src = kSrcFt;
        bool toAcc = false; // the result goes to ACC (the *A forms)
        bool max = false;   // MAX (else MINI) for kUpperMinMax
        float scale = 1.0f; // FTOI/ITOF
    };
    // From the opcode tables of execUpperT (vu/core/vu_core_upper_inl.h).
    static constexpr UpperInfo upperInfo(uint32_t w)
    {
        UpperInfo u{};
        const uint32_t op = upperOp(w);
        const auto fmac = [&u](Op o, Source s, bool acc)
        {
            u.kind = kUpperFmac;
            u.op = o;
            u.src = s;
            u.toAcc = acc;
        };
        if (op < 0x3Cu)
        {
            switch (op)
            {
            case 0x00: case 0x01: case 0x02: case 0x03: fmac(kOpAdd, kSrcBroadcast, false); break;
            case 0x04: case 0x05: case 0x06: case 0x07: fmac(kOpSub, kSrcBroadcast, false); break;
            case 0x08: case 0x09: case 0x0A: case 0x0B: fmac(kOpMadd, kSrcBroadcast, false); break;
            case 0x0C: case 0x0D: case 0x0E: case 0x0F: fmac(kOpMsub, kSrcBroadcast, false); break;
            case 0x10: case 0x11: case 0x12: case 0x13: u.kind = kUpperMinMax; u.max = true; u.src = kSrcBroadcast; break;
            case 0x14: case 0x15: case 0x16: case 0x17: u.kind = kUpperMinMax; u.max = false; u.src = kSrcBroadcast; break;
            case 0x18: case 0x19: case 0x1A: case 0x1B: fmac(kOpMul, kSrcBroadcast, false); break;
            case 0x1C: fmac(kOpMul, kSrcQ, false); break;
            case 0x1D: u.kind = kUpperMinMax; u.max = true; u.src = kSrcI; break;
            case 0x1E: fmac(kOpMul, kSrcI, false); break;
            case 0x1F: u.kind = kUpperMinMax; u.max = false; u.src = kSrcI; break;
            case 0x20: fmac(kOpAdd, kSrcQ, false); break;
            case 0x21: fmac(kOpMadd, kSrcQ, false); break;
            case 0x22: fmac(kOpAdd, kSrcI, false); break;
            case 0x23: fmac(kOpMadd, kSrcI, false); break;
            case 0x24: fmac(kOpSub, kSrcQ, false); break;
            case 0x25: fmac(kOpMsub, kSrcQ, false); break;
            case 0x26: fmac(kOpSub, kSrcI, false); break;
            case 0x27: fmac(kOpMsub, kSrcI, false); break;
            case 0x28: fmac(kOpAdd, kSrcFt, false); break;
            case 0x29: fmac(kOpMadd, kSrcFt, false); break;
            case 0x2A: fmac(kOpMul, kSrcFt, false); break;
            case 0x2B: u.kind = kUpperMinMax; u.max = true; u.src = kSrcFt; break;
            case 0x2C: fmac(kOpSub, kSrcFt, false); break;
            case 0x2D: fmac(kOpMsub, kSrcFt, false); break;
            case 0x2E: fmac(kOpOpmsub, kSrcFt, false); break;
            case 0x2F: u.kind = kUpperMinMax; u.max = false; u.src = kSrcFt; break;
            default: break;
            }
            return u;
        }
        switch (upperSpecial(w))
        {
        case 0x00: case 0x01: case 0x02: case 0x03: fmac(kOpAdd, kSrcBroadcast, true); break;
        case 0x04: case 0x05: case 0x06: case 0x07: fmac(kOpSub, kSrcBroadcast, true); break;
        case 0x08: case 0x09: case 0x0A: case 0x0B: fmac(kOpMadd, kSrcBroadcast, true); break;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: fmac(kOpMsub, kSrcBroadcast, true); break;
        case 0x10: u.kind = kUpperItof; u.scale = 1.0f; break;
        case 0x11: u.kind = kUpperItof; u.scale = 16.0f; break;
        case 0x12: u.kind = kUpperItof; u.scale = 4096.0f; break;
        case 0x13: u.kind = kUpperItof; u.scale = 32768.0f; break;
        case 0x14: u.kind = kUpperFtoi; u.scale = 1.0f; break;
        case 0x15: u.kind = kUpperFtoi; u.scale = 16.0f; break;
        case 0x16: u.kind = kUpperFtoi; u.scale = 4096.0f; break;
        case 0x17: u.kind = kUpperFtoi; u.scale = 32768.0f; break;
        case 0x18: case 0x19: case 0x1A: case 0x1B: fmac(kOpMul, kSrcBroadcast, true); break;
        case 0x1C: fmac(kOpMul, kSrcQ, true); break;
        case 0x1D: u.kind = kUpperAbs; break;
        case 0x1E: fmac(kOpMul, kSrcI, true); break;
        case 0x1F: u.kind = kUpperClip; break;
        case 0x20: fmac(kOpAdd, kSrcQ, true); break;
        case 0x21: fmac(kOpMadd, kSrcQ, true); break;
        case 0x22: fmac(kOpAdd, kSrcI, true); break;
        case 0x23: fmac(kOpMadd, kSrcI, true); break;
        case 0x24: fmac(kOpSub, kSrcQ, true); break;
        case 0x25: fmac(kOpMsub, kSrcQ, true); break;
        case 0x26: fmac(kOpSub, kSrcI, true); break;
        case 0x27: fmac(kOpMsub, kSrcI, true); break;
        case 0x28: fmac(kOpAdd, kSrcFt, true); break;
        case 0x29: fmac(kOpMadd, kSrcFt, true); break;
        case 0x2A: fmac(kOpMul, kSrcFt, true); break;
        case 0x2C: fmac(kOpSub, kSrcFt, true); break;
        case 0x2D: fmac(kOpMsub, kSrcFt, true); break;
        case 0x2E: fmac(kOpOpmula, kSrcFt, true); break;
        case 0x2F: case 0x30: u.kind = kUpperNop; break;
        default: break;
        }
        return u;
    }
    // Whether the lean code runs this upper word. An FMAC word with an
    // empty DEST queues its flag entry through the general flag code
    // (fmacFlagsFast gives up on it): left to the exact body.
    static constexpr bool upperSupported(uint32_t w)
    {
        const UpperInfo u = upperInfo(w);
        if (u.kind == kUpperNone)
            return false;
        if (u.kind == kUpperFmac && ((w >> 21) & 0xFu) == 0u)
            return false;
        return true;
    }

    // The kinds of lower word the lean code runs.
    enum LowerKind : uint8_t
    {
        kLowerNone,
        kLowerNop,
        kLowerLq,
        kLowerSq,
        kLowerIlw,
        kLowerIsw,
        kLowerIaddiu,
        kLowerIsubiu,
        kLowerFceq,
        kLowerFcand,
        kLowerFcor,
        kLowerFmeq,
        kLowerFmand,
        kLowerFmor,
        kLowerFcget,
        kLowerIadd,
        kLowerIsub,
        kLowerIaddi,
        kLowerIand,
        kLowerIor,
        kLowerMove,
        kLowerMr32,
        kLowerLqi,
        kLowerSqi,
        kLowerDiv,
        kLowerSqrt,
        kLowerRsqrt,
        kLowerWaitq,
        kLowerMtir,
        kLowerMfir,
        kLowerXtop,  // VI[it] = TOP (the VIF1 double-buffer address), findings/61 s.9
        kLowerXitop, // VI[it] = ITOP
        kLowerFcset, // the clip flag = a 24-bit immediate, due like a CLIP (findings/68)
        kLowerXgkick,
    };
    // From the opcode tables of execLowerT (vu/core/vu_core_lower_inl.h).
    static constexpr LowerKind lowerKind(uint32_t w)
    {
        if (w == 0x00000000u || w == 0x8000033Cu)
            return kLowerNop;
        switch (lowerOpHi(w))
        {
        case 0x00: return kLowerLq;
        case 0x01: return kLowerSq;
        case 0x04: return kLowerIlw;
        case 0x05: return kLowerIsw;
        case 0x08: return kLowerIaddiu;
        case 0x09: return kLowerIsubiu;
        case 0x10: return kLowerFceq;
        case 0x11: return kLowerFcset;
        case 0x12: return kLowerFcand;
        case 0x13: return kLowerFcor;
        case 0x18: return kLowerFmeq;
        case 0x1A: return kLowerFmand;
        case 0x1B: return kLowerFmor;
        case 0x1C: return kLowerFcget;
        case 0x40:
            switch (lowerFunct(w))
            {
            case 0x30: return kLowerIadd;
            case 0x31: return kLowerIsub;
            case 0x32: return kLowerIaddi;
            case 0x34: return kLowerIand;
            case 0x35: return kLowerIor;
            case 0x3C: case 0x3D: case 0x3E: case 0x3F:
                switch (lowerFunct2(w))
                {
                case 0x30: return kLowerMove;
                case 0x31: return kLowerMr32;
                case 0x34: return kLowerLqi;
                case 0x35: return kLowerSqi;
                case 0x38: return kLowerDiv;
                case 0x39: return kLowerSqrt;
                case 0x3A: return kLowerRsqrt;
                case 0x3B: return kLowerWaitq;
                case 0x3C: return kLowerMtir;
                case 0x3D: return kLowerMfir;
                case 0x68: return kLowerXtop;
                case 0x69: return kLowerXitop;
                case 0x6C: return kLowerXgkick;
                default: return kLowerNone;
                }
            default: return kLowerNone;
            }
        default: return kLowerNone;
        }
    }
    static constexpr bool lowerReadsMac(LowerKind k) { return k == kLowerFmeq || k == kLowerFmand || k == kLowerFmor; }
    static constexpr bool lowerReadsClip(LowerKind k)
    {
        return k == kLowerFceq || k == kLowerFcand || k == kLowerFcor || k == kLowerFcget;
    }
    static constexpr bool lowerIsFdiv(LowerKind k) { return k == kLowerDiv || k == kLowerSqrt || k == kLowerRsqrt; }
    static constexpr bool lowerIsStore(LowerKind k) { return k == kLowerSq || k == kLowerIsw || k == kLowerSqi; }
    static constexpr bool lowerIsLoad(LowerKind k) { return k == kLowerLq || k == kLowerIlw || k == kLowerLqi; }
    // DIV and SQRT are due 7 cycles after issue, RSQRT 13 (queueQ).
    static constexpr uint32_t fdivLatency(LowerKind k) { return k == kLowerRsqrt ? 13u : 7u; }

    // ---- State access (the generated code is outside Core) ---------------
    static BEN10_VU_FORCEINLINE float *vf(Core &vu, uint32_t r) { return vu.m_state.vf[r]; }
    static BEN10_VU_FORCEINLINE int32_t *vi(Core &vu) { return vu.m_state.vi; }
    static BEN10_VU_FORCEINLINE float *acc(Core &vu) { return vu.m_state.acc; }
    static BEN10_VU_FORCEINLINE float &iReg(Core &vu) { return vu.m_state.i; }
    static BEN10_VU_FORCEINLINE float &qReg(Core &vu) { return vu.m_state.q; }
    static BEN10_VU_FORCEINLINE uint64_t cycle(const Core &vu) { return vu.m_cycle; }
    // XTOP and XITOP: the VIF1 TOP and ITOP the run started with, 10 bits
    // (the lower executor's rule). They do not change during a run.
    static BEN10_VU_FORCEINLINE int32_t top(const Core &vu) { return static_cast<int32_t>(vu.m_state.top & 0x3FFu); }
    static BEN10_VU_FORCEINLINE int32_t itop(const Core &vu) { return static_cast<int32_t>(vu.m_state.itop & 0x3FFu); }

    // Lean bodies off by default: with every exact check kept they measured
    // no faster than the exact bodies (findings/56 s.3). BEN10_VU1_LEAN=1
    // turns them on, for tests and measurements (read once).
    static BEN10_VU_FORCEINLINE bool enabled()
    {
        static const bool on = []
        {
            const char *v = std::getenv("BEN10_VU1_LEAN");
            return (v != nullptr && v[0] == '1') || fastMath();
        }();
        return on;
    }
    // The fast VU math option (BEN10_VU_FAST_MATH, "Fast VU Math" in PC
    // Settings; on by default since 2026-12-19, decision D22; 0 turns it
    // off; read once): the lean bodies run, and their
    // FMAC words skip the PS2's edge cases (findings/57): the operands are
    // used as they are, and a result is the host's IEEE result with the
    // PS2's range applied (largest finite value for an overflow, signed
    // zero for a denormal). The exact model can differ in the last bits of
    // some products and sums, with an infinity, NaN or denormal operand
    // loaded from memory, and in the overflow and underflow flags. Off:
    // exact results.
    static BEN10_VU_FORCEINLINE bool fastMath()
    {
        static const bool on = []
        {
            // On unless the variable says 0 (unset or empty: on).
            const char *v = std::getenv("BEN10_VU_FAST_MATH");
            return v == nullptr || v[0] != '0';
        }();
        return on;
    }
    // Whether the lean body may run from this state (besides the per-pair
    // ready cycles the generated code checks): no stop requested; no PATH1
    // step at the cycles the body's pair steps reach (entry + 1 .. entry +
    // kPairs); no EFU result or delayed store queued (their commits are
    // not modelled); the sticky Z and S status flags set already (so an
    // FMAC result, which in the fast path adds only Z/S sticky bits,
    // changes no sticky bit: the lean code does not track them), and at
    // most kMaxFlagEntries - 8 flag entries queued.
    template <uint32_t kPairs>
    static BEN10_VU_FORCEINLINE bool canEnter(const Core &vu)
    {
        // (a packet copied at its XGKICK needs no step before its last one,
        // and that one can wait for the commit: findings/68 s.4)
        return !vu.m_stopRequested && (vu.m_xgkick.eager || vu.m_xgkickNextCycle > vu.m_cycle + kPairs) && vu.m_efuValid == 0u &&
               vu.m_storeValid == 0u && (vu.m_flagStickyIssued & 0x3u) == 0x3u;
    }
    // Whether a loop body may run another pass from `next` on without
    // leaving its lean body (findings/68): within the cycle budget (as
    // blockCanEnterWithin) and with no PATH1 step up to `until`.
    static BEN10_VU_FORCEINLINE bool canLoop(const Core &vu, const Frame &frame, uint64_t next, uint64_t bound, uint64_t until)
    {
        return next + bound < frame.budgetEnd && (vu.m_xgkick.eager || vu.m_xgkickNextCycle > until);
    }
    // XGKICK at `cycle`: PATH1 must be free by then (checked at entry).
    static BEN10_VU_FORCEINLINE bool pathFree(const Core &vu, uint64_t cycle)
    {
        return !vu.m_xgkick.active || (vu.m_xgkick.eager && vu.m_xgkickNextCycle <= cycle);
    }
    static BEN10_VU_FORCEINLINE void kick(Core &vu, int32_t vi, uint64_t cycle)
    {
        if (vu.m_xgkick.active)
            vu.xgkickEvent();
        vu.m_cycle = cycle;
        vu.startXgkick(static_cast<uint32_t>(static_cast<uint16_t>(vi)));
    }
    // The ready cycle the exact body's pair computes for what was written
    // before the block (MaskedTiming, findings/21 s.32).
    template <const Core::DecodedInstructionPair &D, uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi,
              uint8_t kAcc>
    static BEN10_VU_FORCEINLINE uint64_t readyMasked(const Core &vu)
    {
        return vu.template calculatePairReadyCycleMasked<D, kU0, kU1, kL0, kL1, kVi, kAcc>();
    }

    // ---- Counters (Core::NativeCoverage, findings/56 s.3) -----------------
    static BEN10_VU_FORCEINLINE void countRun(Core &vu, uint32_t passes = 1u) { vu.m_runLeanBlocks += passes; }
    static BEN10_VU_FORCEINLINE void countRejected(Core &vu) { ++vu.m_runLeanRejected; }
    // guard: bit (i % 32) for body pair i. BEN10_VU1_LEAN_TRACE=1 prints the
    // first given-up bodies (block address, guard bits) to stderr.
    static BEN10_VU_FORCEINLINE void countGuard(Core &vu, uint32_t pc, uint32_t guard)
    {
        ++vu.m_runLeanGuard;
        static const bool trace = []
        {
            const char *v = std::getenv("BEN10_VU1_LEAN_TRACE");
            return v != nullptr && v[0] == '1';
        }();
        if (trace) [[unlikely]]
            traceGuard(pc, guard);
    }
    static void traceGuard(uint32_t pc, uint32_t guard)
    {
        static int printed = 0;
        if (printed < 200)
        {
            ++printed;
            std::fprintf(stderr, "[vu1 lean] given up: block 0x%04X, pairs 0x%08X\n", pc, guard);
        }
    }

    // ---- Lanes ------------------------------------------------------------
    // The lane mask of a DEST field (x = bit 3 = lane 0).
    template <uint32_t kDest>
    static BEN10_VU_FORCEINLINE __m128 destMask()
    {
        return _mm_castsi128_ps(_mm_set_epi32((kDest & 0x1u) ? -1 : 0, (kDest & 0x2u) ? -1 : 0, (kDest & 0x4u) ? -1 : 0,
                                              (kDest & 0x8u) ? -1 : 0));
    }
    // applyDest: the DEST lanes of r into dst.
    template <uint32_t kDest>
    static BEN10_VU_FORCEINLINE void write(__m128 &dst, __m128 r)
    {
        if constexpr ((kDest & 0xFu) == 0xFu)
            dst = r;
        else if constexpr ((kDest & 0xFu) != 0u)
        {
#if defined(__SSE4_1__)
            // Lane c of the blend mask = DEST bit 3 - c.
            constexpr int kBlend = static_cast<int>(((kDest >> 3) & 1u) | ((kDest >> 1) & 2u) | ((kDest << 1) & 4u) | ((kDest << 3) & 8u));
            dst = _mm_blend_ps(dst, r, kBlend);
#else
            const __m128 m = destMask<kDest>();
            dst = _mm_or_ps(_mm_and_ps(m, r), _mm_andnot_ps(m, dst));
#endif
        }
    }
    // normalizeOperands4: exponent 0 -> the signed zero, exponent 255 ->
    // the largest finite value with that sign, others unchanged.
    static BEN10_VU_FORCEINLINE __m128 norm(__m128 v)
    {
        const __m128i bits = _mm_castps_si128(v);
        const __m128i exponentMask = _mm_set1_epi32(0x7F800000);
        const __m128i exponent = _mm_and_si128(bits, exponentMask);
        const __m128i sign = _mm_and_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const __m128i isZero = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
        const __m128i isMax = _mm_cmpeq_epi32(exponent, exponentMask);
        __m128i r = _mm_or_si128(_mm_and_si128(isZero, sign), _mm_andnot_si128(isZero, bits));
        r = _mm_or_si128(_mm_and_si128(isMax, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF))), _mm_andnot_si128(isMax, r));
        return _mm_castsi128_ps(r);
    }
    // normalizeOperand.
    static BEN10_VU_FORCEINLINE float normScalar(float value)
    {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if (exponent == 0u)
            bits &= 0x80000000u;
        else if (exponent == 0xFFu)
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    static BEN10_VU_FORCEINLINE float lane(__m128 v, uint32_t c)
    {
        return _mm_cvtss_f32(splat(v, c));
    }
    // Lane c in all four lanes (c is a constant wherever this is inlined, so
    // it is one shuffle; through memory it was a store and a reload).
    static BEN10_VU_FORCEINLINE __m128 splat(__m128 v, uint32_t c)
    {
        switch (c & 3u)
        {
        case 0u:
            return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 0, 0, 0));
        case 1u:
            return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 1, 1));
        case 2u:
            return _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2));
        default:
            return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3));
        }
    }
    static BEN10_VU_FORCEINLINE uint32_t laneBits(__m128 v, uint32_t c)
    {
        return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(splat(v, c))));
    }
    // A movemask (lane c = bit c) as a DEST-ordered mask (x = bit 3).
    static BEN10_VU_FORCEINLINE uint32_t toDest(int movemask)
    {
        return ps2_vu1_fmac_detail::kReverse4[static_cast<uint32_t>(movemask) & 0xFu];
    }

    // ---- Upper words --------------------------------------------------------
    // An FMAC word (execUpperT's FMAC cases, then applyFmacDest /
    // applyFmacDestAcc and fmacFlagsFast). fsRaw/ftRaw/accRaw: the
    // registers as they are; q, i: the Q and I registers. kKnown: execUpperT's
    // kKnownNormal bits 0-2 (FS, FT or its broadcast lane, ACC known to be
    // normalised in the lanes used). Returns the result in all four lanes (the
    // caller writes the DEST lanes); sets guard when a DEST lane does not
    // qualify for the fast path. With kFlags, also the flag entry the exact
    // model would queue: mac, and status as appendFmacFlagEntry stores it.
    // kFast (the fast VU math option): the operands as they are, no
    // fast-path tests and no guard; the result is put in the PS2's range and
    // the flags come from it.
    //
    // fmacFast is the kFast copy. The PS2's range costs nothing there: the
    // run's MXCSR (VuRoundingScope: round toward zero, FTZ, DAZ) already
    // gives the largest finite value for an overflow and the signed zero for
    // a denormal, as long as the operands are finite. Only an operand not
    // known to be (loaded from VU memory, or from before the block) can be an
    // infinity or a NaN; then the result is clamped (findings/67).
    template <uint32_t W, uint8_t kKnown, bool kFlags>
    static BEN10_VU_FORCEINLINE __m128 fmacFast(__m128 fs, __m128 ft, __m128 acc, float q, float i, uint32_t *macOut,
                                                uint32_t *statusOut)
    {
        constexpr UpperInfo u = upperInfo(W);
        constexpr uint32_t kDest = (W >> 21) & 0xFu;
        constexpr bool kCross = u.op == kOpOpmula || u.op == kOpOpmsub;
        constexpr bool kReadsAcc = u.op == kOpMadd || u.op == kOpMsub || u.op == kOpOpmsub;
        constexpr bool kReadsFt = u.src == kSrcFt || u.src == kSrcBroadcast;
        constexpr bool kFinite =
            (kKnown & 0x1u) != 0u && (!kReadsFt || (kKnown & 0x2u) != 0u) && (!kReadsAcc || (kKnown & 0x4u) != 0u);
        __m128 b = ft;
        if constexpr (u.src == kSrcBroadcast)
            b = splat(ft, upperOp(W) & 3u);
        else if constexpr (u.src == kSrcQ)
            b = _mm_set1_ps(q);
        else if constexpr (u.src == kSrcI)
            b = _mm_set1_ps(i);
        __m128 r;
        if constexpr (kCross)
        {
            // crossOperands: FS.yzxw * FT.zxyw, w cleared.
            r = _mm_mul_ps(_mm_shuffle_ps(fs, fs, _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_ps(ft, ft, _MM_SHUFFLE(3, 1, 0, 2)));
            if constexpr (u.op == kOpOpmsub)
                r = _mm_sub_ps(acc, r);
            if constexpr ((kDest & 0x1u) != 0u)
                r = _mm_and_ps(r, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
        }
        else if constexpr (u.op == kOpAdd)
            r = _mm_add_ps(fs, b);
        else if constexpr (u.op == kOpSub)
            r = _mm_sub_ps(fs, b);
        else if constexpr (u.op == kOpMul)
            r = _mm_mul_ps(fs, b);
        else if constexpr (u.op == kOpMadd)
            r = _mm_add_ps(acc, _mm_mul_ps(fs, b));
        else
            r = _mm_sub_ps(acc, _mm_mul_ps(fs, b));
        if constexpr (!kFinite)
        {
            // minps and maxps return the second operand for a NaN.
            const __m128 most = _mm_set1_ps(std::numeric_limits<float>::max());
            const __m128 least = _mm_set1_ps(-std::numeric_limits<float>::max());
            r = _mm_max_ps(_mm_min_ps(r, most), least);
        }
        if constexpr (kFlags)
        {
            constexpr uint32_t kDestLanes = ps2_vu1_fmac_detail::kReverse4[kDest]; // movemask order
            const uint32_t zeroLanes = static_cast<uint32_t>(_mm_movemask_ps(_mm_cmpeq_ps(r, _mm_setzero_ps()))) & kDestLanes;
            const uint32_t signLanes = static_cast<uint32_t>(_mm_movemask_ps(r)) & kDestLanes;
            const uint32_t current = (zeroLanes != 0u ? 0x1u : 0u) | (signLanes != 0u ? 0x2u : 0u);
            *macOut = static_cast<uint32_t>(ps2_vu1_fmac_detail::kReverse4[zeroLanes]) |
                      (static_cast<uint32_t>(ps2_vu1_fmac_detail::kReverse4[signLanes]) << 4);
            *statusOut = current | (current << 6); // appendFmacFlagEntry
        }
        return r;
    }
    template <uint32_t W, uint8_t kKnown, bool kFlags, uint32_t kGuardBit = 1u, bool kFast = false>
    static BEN10_VU_FORCEINLINE __m128 fmac(uint32_t &guard, __m128 fsRaw, __m128 ftRaw, __m128 accRaw, float q, float i,
                                            uint32_t *macOut, uint32_t *statusOut)
    {
        constexpr UpperInfo u = upperInfo(W);
        static_assert(u.kind == kUpperFmac, "an FMAC word");
        constexpr uint32_t kDest = (W >> 21) & 0xFu;
        constexpr bool kCross = u.op == kOpOpmula || u.op == kOpOpmsub;
        // The lanes execUpperT keeps in its operand copies
        // (upperOperandLanes).
        constexpr uint32_t kLanes = kCross ? (((kDest & 0xEu) != 0u ? 0xEu : 0u) | (kDest & 0x1u)) : kDest;
        const __m128 keep = destMask<kLanes>();
        if constexpr (kFast)
            return fmacFast<W, kKnown, kFlags>(fsRaw, ftRaw, accRaw, q, i, macOut, statusOut);
        const __m128 vs = _mm_and_ps(keep, (kKnown & 0x1u) ? fsRaw : norm(fsRaw));
        __m128 vt = _mm_setzero_ps();
        if constexpr (u.src == kSrcFt)
            vt = _mm_and_ps(keep, (kKnown & 0x2u) ? ftRaw : norm(ftRaw));
        __m128 va = _mm_setzero_ps();
        if constexpr (u.op == kOpMadd || u.op == kOpMsub || u.op == kOpOpmsub)
            va = _mm_and_ps(keep, (kKnown & 0x4u) ? accRaw : norm(accRaw));
        // The second operand, four lanes.
        __m128 b = vt;
        if constexpr (u.src == kSrcBroadcast)
        {
            const float raw = lane(ftRaw, upperOp(W) & 3u);
            b = _mm_set1_ps((kKnown & 0x2u) ? raw : normScalar(raw)); // BEN10_VU_BROADCAST_FT
        }
        else if constexpr (u.src == kSrcQ)
            b = _mm_set1_ps(normScalar(q));
        else if constexpr (u.src == kSrcI)
            b = _mm_set1_ps(normScalar(i));
        // The product operands (applyFmacDest's opLeft/opRight) and the
        // result, as the executor computes them.
        __m128 left = vs;
        __m128 right = b;
        __m128 r;
        if constexpr (kCross)
        {
            // crossOperands: left = FS.yzxw, right = FT.zxyw, w cleared.
            left = _mm_shuffle_ps(vs, vs, _MM_SHUFFLE(3, 0, 2, 1));
            right = _mm_shuffle_ps(vt, vt, _MM_SHUFFLE(3, 1, 0, 2));
            __m128 p = _mm_mul_ps(left, right);
            if constexpr (u.op == kOpOpmsub)
                p = _mm_sub_ps(va, p);
            r = _mm_and_ps(p, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
        }
        else if constexpr (u.op == kOpAdd)
            r = _mm_add_ps(vs, b);
        else if constexpr (u.op == kOpSub)
            r = _mm_sub_ps(vs, b);
        else if constexpr (u.op == kOpMul)
            r = _mm_mul_ps(vs, b);
        else if constexpr (u.op == kOpMadd)
            r = _mm_add_ps(va, _mm_mul_ps(vs, b));
        else
            r = _mm_sub_ps(va, _mm_mul_ps(vs, b));

        // fmacFlagsFast, with applyFmacDest's second tries folded in:
        // - a product-sum word (isProductSum): range, product range, or a
        //   zero result with a zero product operand;
        // - a plain product (isPlainProduct): range, or a zero result with a
        //   zero operand (the second try, operands = true);
        // - an add or subtract: range, or a zero result (zeroSum).
        constexpr bool kProductSum = ps2_vu1_fmac_detail::isProductSum(W);
        constexpr bool kPlainProduct = !kProductSum && ps2_vu1_fmac_detail::isPlainProduct(W);
        constexpr uint32_t kDestLanes = ps2_vu1_fmac_detail::kReverse4[kDest]; // movemask order
        const __m128i rBits = _mm_castps_si128(r);
        const __m128i exponentLow = _mm_set1_epi32(0xFF);
        const __m128i e = _mm_and_si128(_mm_srli_epi32(rBits, 23), exponentLow);
        __m128i fast = _mm_cmpgt_epi32(_mm_add_epi32(_mm_and_si128(rBits, _mm_set1_epi32(0x7F800000)), _mm_set1_epi32(3 << 23)),
                                       _mm_set1_epi32((5 << 23) | 0x7FFFFF));
        const __m128i resultZero = _mm_cmpeq_epi32(_mm_and_si128(rBits, _mm_set1_epi32(0x7FFFFFFF)), _mm_setzero_si128());
        __m128i zeroLanesV = _mm_setzero_si128();
        uint32_t extraSticky = 0u;
        if constexpr (kProductSum || kPlainProduct)
        {
            const __m128 zero = _mm_setzero_ps();
            const __m128 zeroOperand = _mm_or_ps(_mm_cmpeq_ps(left, zero), _mm_cmpeq_ps(right, zero));
            const __m128i zeroResult = _mm_and_si128(resultZero, _mm_castps_si128(zeroOperand));
            if constexpr (kProductSum)
            {
                const __m128 product = _mm_mul_ps(left, right);
                const __m128i pe = _mm_and_si128(_mm_srli_epi32(_mm_castps_si128(product), 23), exponentLow);
                const __m128i safe = _mm_and_si128(_mm_cmplt_epi32(pe, _mm_set1_epi32(254)),
                                                   _mm_cmplt_epi32(pe, _mm_add_epi32(e, _mm_set1_epi32(21))));
                const __m128i productFast = _mm_or_si128(_mm_castps_si128(zeroOperand), _mm_cmpgt_epi32(pe, _mm_set1_epi32(1)));
                fast = _mm_or_si128(_mm_and_si128(fast, _mm_and_si128(safe, productFast)), zeroResult);
                if constexpr (kFlags)
                {
                    if ((static_cast<uint32_t>(_mm_movemask_ps(zeroOperand)) & kDestLanes) != 0u)
                        extraSticky |= 0x1u;
                    if ((static_cast<uint32_t>(_mm_movemask_ps(product)) & kDestLanes) != 0u)
                        extraSticky |= 0x2u;
                }
            }
            else
                fast = _mm_or_si128(fast, zeroResult);
            zeroLanesV = zeroResult;
        }
        else
        {
            fast = _mm_or_si128(fast, resultZero);
            zeroLanesV = resultZero;
        }
        if ((static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(fast))) & kDestLanes) != kDestLanes)
            guard |= kGuardBit;
        if constexpr (kFlags)
        {
            const uint32_t zeroLanes = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(zeroLanesV))) & kDestLanes;
            const uint32_t signLanes = static_cast<uint32_t>(_mm_movemask_ps(r)) & kDestLanes;
            const uint32_t current = (zeroLanes != 0u ? 0x1u : 0u) | (signLanes != 0u ? 0x2u : 0u);
            *macOut = static_cast<uint32_t>(ps2_vu1_fmac_detail::kReverse4[zeroLanes]) |
                      (static_cast<uint32_t>(ps2_vu1_fmac_detail::kReverse4[signLanes]) << 4);
            *statusOut = current | ((current | extraSticky) << 6); // appendFmacFlagEntry
        }
        return r;
    }
    // MAX/MINI (vuRawMinMax4 on the raw registers; MAXi/MINIi take I raw).
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE __m128 minMax(__m128 fsRaw, __m128 ftRaw, float i)
    {
        constexpr UpperInfo u = upperInfo(W);
        // MAX of a register with itself: the games' upper-word move.
        if constexpr (u.src == kSrcFt && ((W >> 11) & 0x1Fu) == ((W >> 16) & 0x1Fu))
            return fsRaw;
        const __m128i ia = _mm_castps_si128(fsRaw);
        __m128i ib;
        if constexpr (u.src == kSrcBroadcast)
            ib = _mm_castps_si128(_mm_set1_ps(lane(ftRaw, upperOp(W) & 3u)));
        else if constexpr (u.src == kSrcI)
            ib = _mm_castps_si128(_mm_set1_ps(i));
        else
            ib = _mm_castps_si128(ftRaw);
        const __m128i gt = _mm_cmpgt_epi32(ia, ib);
#if defined(__SSE4_1__)
        // The larger as integers, except that two negative values compare
        // the other way round: the sign bit of gt ^ (ia & ib) picks FS for MAX.
        const __m128 pick = _mm_castsi128_ps(_mm_xor_si128(gt, _mm_and_si128(ia, ib)));
        const __m128 a = _mm_castsi128_ps(ia);
        const __m128 b = _mm_castsi128_ps(ib);
        return u.max ? _mm_blendv_ps(b, a, pick) : _mm_blendv_ps(a, b, pick);
#endif
        const __m128i hi = _mm_or_si128(_mm_and_si128(gt, ia), _mm_andnot_si128(gt, ib));
        const __m128i lo = _mm_or_si128(_mm_and_si128(gt, ib), _mm_andnot_si128(gt, ia));
        const __m128i bothNegative = _mm_srai_epi32(_mm_and_si128(ia, ib), 31);
        const __m128i want = u.max ? hi : lo;
        const __m128i other = u.max ? lo : hi;
        return _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(bothNegative, other), _mm_andnot_si128(bothNegative, want)));
    }
    // FTOIn: vuFloatToInt4 of FS normalised in the DEST lanes (others
    // cleared, as execUpperT's operand copy).
    template <uint32_t W, uint8_t kKnown>
    static BEN10_VU_FORCEINLINE __m128 ftoi(__m128 fsRaw)
    {
        constexpr UpperInfo u = upperInfo(W);
        constexpr uint32_t kDest = (W >> 21) & 0xFu;
        const __m128 vs = _mm_and_ps(destMask<kDest>(), (kKnown & 0x1u) ? fsRaw : norm(fsRaw));
        const __m128 scaled = _mm_mul_ps(vs, _mm_set1_ps(u.scale));
        const __m128i truncated = _mm_cvttps_epi32(scaled);
        const __m128i high = _mm_castps_si128(_mm_cmpge_ps(scaled, _mm_set1_ps(2147483648.0f)));
        return _mm_castsi128_ps(_mm_or_si128(_mm_andnot_si128(high, truncated), _mm_and_si128(high, _mm_set1_epi32(0x7FFFFFFF))));
    }
    // ITOFn: the raw lanes as integers, converted, divided by 2^n.
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE __m128 itof(__m128 fsRaw)
    {
        constexpr UpperInfo u = upperInfo(W);
        const __m128 f = _mm_cvtepi32_ps(_mm_castps_si128(fsRaw));
        if constexpr (u.scale == 1.0f)
            return f;
        else
            return _mm_div_ps(f, _mm_set1_ps(u.scale));
    }
    // ABS: fabs of FS normalised in all four lanes (ABS is not lanewise:
    // upperOperandLanes keeps them all).
    template <uint8_t kKnown>
    static BEN10_VU_FORCEINLINE __m128 abs(__m128 fsRaw)
    {
        const __m128 vs = (kKnown & 0x1u) ? fsRaw : norm(fsRaw);
        return _mm_andnot_ps(_mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(0x80000000u))), vs);
    }
    // CLIP: the six judgement bits (execUpperT's CLIP case, raw registers).
    static BEN10_VU_FORCEINLINE uint32_t clipBits(__m128 fsRaw, __m128 ftRaw)
    {
        const uint32_t wBits = laneBits(ftRaw, 3u);
        const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
        const __m128i bits = _mm_castps_si128(fsRaw);
        const __m128i limits = _mm_set1_epi32(limit);
        const __m128i negated = _mm_xor_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const uint32_t above = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(bits, limits)))) & 7u;
        const uint32_t below = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(negated, limits)))) & 7u;
        // Bit c to bit 2c.
        constexpr uint8_t kSpread[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
        return static_cast<uint32_t>(kSpread[above]) | (static_cast<uint32_t>(kSpread[below]) << 1);
    }

    // ---- Lower words ----------------------------------------------------------
    // A store kept until the commit (storeOrQueue<true>).
    // (only `valid` is initialised: zeroing the rest of every store at entry
    // cost a quarter of a lean body)
    struct Store
    {
        uint32_t address;
        __m128i words;
        bool valid = false;
    };
    static constexpr int16_t imm11(uint32_t w) { return static_cast<int16_t>(static_cast<int32_t>(w << 21) >> 21); }
    // LQ/ILW/SQ/ISW: the address of (base + imm) qwords, as the executor
    // wraps it; valid when the qword is inside VU memory.
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE uint32_t offsetAddress(int32_t base, uint32_t dataSize)
    {
        return (static_cast<uint32_t>(static_cast<int32_t>(base + imm11(W))) * 16u) & (dataSize - 1u);
    }
    static BEN10_VU_FORCEINLINE uint32_t postAddress(int32_t base, uint32_t dataSize)
    {
        return (static_cast<uint32_t>(static_cast<uint16_t>(base)) * 16u) & (dataSize - 1u);
    }
    // A load from a qword a store of this body wrote (stores are qword
    // aligned, so only the same address overlaps): left to the exact body.
    static BEN10_VU_FORCEINLINE void checkStore(uint32_t &guard, const Store &s, uint32_t address, uint32_t bit)
    {
        guard |= (s.valid && s.address == address) ? bit : 0u;
    }
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE void lq(__m128 &dst, uint32_t address, const Frame &f)
    {
        if (address + 16u <= f.dataSize)
            write<(W >> 21) & 0xFu>(dst, _mm_loadu_ps(reinterpret_cast<const float *>(f.vuData + address)));
    }
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE void ilw(int32_t &dst, uint32_t address, const Frame &f)
    {
        constexpr uint32_t kDest = (W >> 21) & 0xFu;
        constexpr uint32_t kComp = (kDest & 0x8u) ? 0u : (kDest & 0x4u) ? 1u : (kDest & 0x2u) ? 2u : 3u;
        if (address + 16u <= f.dataSize)
        {
            uint32_t v;
            std::memcpy(&v, f.vuData + address + kComp * 4u, 4);
            dst = static_cast<int32_t>(static_cast<int16_t>(v & 0xFFFFu));
        }
    }
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE void sq(Store &s, __m128 v, uint32_t address, const Frame &f)
    {
        if (address + 16u <= f.dataSize)
        {
            s.words = _mm_castps_si128(v);
            s.address = address;
            s.valid = true;
        }
    }
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE void isw(Store &s, int32_t v, uint32_t address, const Frame &f)
    {
        if (address + 16u <= f.dataSize)
        {
            const uint32_t val = static_cast<uint32_t>(static_cast<uint16_t>(v & 0xFFFF));
            s.words = _mm_set1_epi32(static_cast<int32_t>(val));
            s.address = address;
            s.valid = true;
        }
    }
    // The same stores straight to VU memory, at their pair (the fast copy of
    // a lean body, which never gives up; findings/68).
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE void sqNow(Core &vu, __m128 v, uint32_t address, const Frame &f, uint64_t cycle)
    {
        constexpr uint32_t kDest = (W >> 21) & 0xFu;
        if constexpr (kDest != 0u)
        {
            if (address + 16u <= f.dataSize)
            {
                float *p = reinterpret_cast<float *>(f.vuData + address);
                if constexpr (kDest != 0xFu)
                {
                    __m128 all = _mm_loadu_ps(p);
                    write<kDest>(all, v);
                    v = all;
                }
                _mm_storeu_ps(p, v);
                vu.storeForPath1(address, cycle);
            }
        }
    }
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE void iswNow(Core &vu, int32_t v, uint32_t address, const Frame &f, uint64_t cycle)
    {
        sqNow<W>(vu, _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint16_t>(v & 0xFFFF))))),
                 address, f, cycle);
    }
    // A VI write as execPairWith leaves it (16 bits, sign-extended).
    static BEN10_VU_FORCEINLINE int32_t vi16(int32_t v) { return static_cast<int16_t>(v); }
    // IADDIU/ISUBIU's 15-bit immediate, as the executor builds it.
    static constexpr int16_t imm15(uint32_t w)
    {
        return static_cast<int16_t>(static_cast<int16_t>(w & 0x7FFu) | ((w >> 10) & 0x7800u));
    }
    static constexpr int16_t imm5(uint32_t w) { return static_cast<int16_t>(static_cast<int32_t>((w >> 6) & 0x1Fu) << 27 >> 27); }
    // MR32: xyzw <- yzwx.
    static BEN10_VU_FORCEINLINE __m128 mr32(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 3, 2, 1)); }
    // MFIR: the VI register sign-extended from 16 bits, in all lanes.
    static BEN10_VU_FORCEINLINE __m128 mfir(int32_t v)
    {
        return _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(static_cast<int16_t>(v & 0xFFFF))));
    }
    // MTIR: the low 16 bits of one lane, sign-extended.
    static BEN10_VU_FORCEINLINE int32_t mtir(__m128 v, uint32_t comp)
    {
        return static_cast<int32_t>(static_cast<int16_t>(laneBits(v, comp) & 0xFFFFu));
    }
    // DIV/SQRT/RSQRT: the result and its I/D status bits (execLowerT, then
    // queueQ's normalizeResult).
    struct FdivResult
    {
        float value = 0.0f;
        uint32_t statusDi = 0u;
    };
    static BEN10_VU_FORCEINLINE float normResult(const Core &vu, float v)
    {
        uint32_t ignored = 0u;
        return vu.normalizeResult(v, ignored);
    }
    template <uint32_t W>
    static BEN10_VU_FORCEINLINE FdivResult fdiv(const Core &vu, __m128 fsRaw, __m128 ftRaw)
    {
        constexpr LowerKind k = lowerKind(W);
        const uint32_t fsf = (W >> 21) & 0x3u;
        const uint32_t ftf = (W >> 23) & 0x3u;
        FdivResult out{};
        if constexpr (k == kLowerDiv)
        {
            const float num = normScalar(lane(fsRaw, fsf));
            const float den = normScalar(lane(ftRaw, ftf));
            float result = 0.0f;
            if (den == 0.0f)
            {
                out.statusDi = num == 0.0f ? 0x10u : 0x20u;
                result = std::signbit(num) != std::signbit(den) ? -std::numeric_limits<float>::max()
                                                               : std::numeric_limits<float>::max();
            }
            else
                result = num / den;
            result = normResult(vu, result);
            out.value = normResult(vu, result);
        }
        else if constexpr (k == kLowerSqrt)
        {
            const float val = normScalar(lane(ftRaw, ftf));
            out.statusDi = val < 0.0f ? 0x10u : 0u;
            out.value = normResult(vu, std::sqrt(std::fabs(val)));
        }
        else
        {
            const float num = normScalar(lane(fsRaw, fsf));
            const float radicand = normScalar(lane(ftRaw, ftf));
            const float den = std::sqrt(std::fabs(radicand));
            out.statusDi = radicand < 0.0f ? 0x10u : 0u;
            float result = 0.0f;
            if (den != 0.0f)
                result = num / den;
            else
            {
                out.statusDi = num == 0.0f ? 0x10u : 0x20u;
                result = std::signbit(num) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
            }
            result = normResult(vu, result);
            out.value = normResult(vu, result);
        }
        out.statusDi &= 0x30u;
        return out;
    }

    // ---- Flags from before the block ----------------------------------------
    // The MAC and clip registers as materializeFlags would leave them at
    // `at`, without changing the queue (a flag read in the body that sees no
    // result of the body).
    static BEN10_VU_FORCEINLINE uint32_t macAt(const Core &vu, uint64_t at)
    {
        uint32_t mac = vu.m_state.mac;
        for (uint32_t n = 0; n < vu.m_flagCount; ++n)
        {
            const Core::FlagPipelineEntry &e = vu.m_flagPipeline[(vu.m_flagHead + n) & (Core::kMaxFlagEntries - 1u)];
            if (e.readyCycle > at)
                break;
            if ((e.writes & Core::kFlagWritesMac) != 0u)
                mac = e.mac;
        }
        return mac;
    }
    static BEN10_VU_FORCEINLINE uint32_t clipAt(const Core &vu, uint64_t at)
    {
        uint32_t clip = vu.m_state.clip;
        for (uint32_t n = 0; n < vu.m_flagCount; ++n)
        {
            const Core::FlagPipelineEntry &e = vu.m_flagPipeline[(vu.m_flagHead + n) & (Core::kMaxFlagEntries - 1u)];
            if (e.readyCycle > at)
                break;
            if ((e.writes & Core::kFlagWritesClip) != 0u)
                clip = e.clip;
        }
        return clip;
    }
    static BEN10_VU_FORCEINLINE uint32_t workingClip(const Core &vu) { return vu.m_workingClip; }
    struct FdivState
    {
        uint64_t readyCycle = 0;
        float value = 0.0f;
        uint32_t statusDi = 0u;
        bool valid = false;
    };
    static BEN10_VU_FORCEINLINE FdivState fdivState(const Core &vu)
    {
        return {vu.m_fdiv.readyCycle, vu.m_fdiv.value, vu.m_fdiv.statusDi, vu.m_fdiv.valid};
    }

    // ---- Commit -----------------------------------------------------------------
    // The cycle after the body, and the flag entries queued before the block
    // applied (all due by then: the body has at least 4 pairs).
    static BEN10_VU_FORCEINLINE void commitBegin(Core &vu, uint64_t endCycle)
    {
        vu.m_cycle = endCycle;
        vu.materializeFlags();
    }
    // storeOrQueue<true>.
    // (kDest is the store word's; the address was checked against the size of
    // the same memory when the store was made)
    template <uint32_t kDest>
    static BEN10_VU_FORCEINLINE void commitStore(Core &vu, const Store &s, uint64_t cycle)
    {
        if (s.valid)
        {
            float *p = reinterpret_cast<float *>(vu.m_activeVuData + s.address);
            const __m128 v = _mm_castsi128_ps(s.words);
            if constexpr ((kDest & 0xFu) == 0xFu)
                _mm_storeu_ps(p, v);
            else if constexpr ((kDest & 0xFu) != 0u)
            {
                __m128 all = _mm_loadu_ps(p);
                write<kDest>(all, v);
                _mm_storeu_ps(p, all);
            }
            vu.storeForPath1(s.address, cycle);
        }
    }
    // An FMAC result due by the end of the body: applied as materializeFlags
    // applies it (only the latest one matters: each replaces MAC and the
    // current status bits, and their sticky bits are set already).
    static BEN10_VU_FORCEINLINE void applyFmacFlags(Core &vu, uint32_t mac, uint32_t status)
    {
        vu.m_state.mac = mac;
        vu.m_state.status = (vu.m_state.status & 0xFF0u) | status;
    }
    static BEN10_VU_FORCEINLINE void applyClip(Core &vu, uint32_t clip) { vu.m_state.clip = clip; }
    // A result still in flight at the end of the body: queued as
    // appendFmacFlagEntry / queueClip would have queued it at its issue.
    static BEN10_VU_FORCEINLINE void queueFmacFlags(Core &vu, uint64_t readyCycle, uint32_t mac, uint32_t status)
    {
        Core::FlagPipelineEntry &e = vu.m_flagPipeline[(vu.m_flagHead + vu.m_flagCount) & (Core::kMaxFlagEntries - 1u)];
        ++vu.m_flagCount;
        e.readyCycle = readyCycle;
        e.mac = mac;
        e.status = status;
        e.writes = Core::kFlagWritesFmac;
    }
    static BEN10_VU_FORCEINLINE void queueClip(Core &vu, uint64_t readyCycle, uint32_t clip)
    {
        Core::FlagPipelineEntry &e = vu.m_flagPipeline[(vu.m_flagHead + vu.m_flagCount) & (Core::kMaxFlagEntries - 1u)];
        ++vu.m_flagCount;
        e = {};
        e.readyCycle = readyCycle;
        e.clip = clip;
        e.writes = Core::kFlagWritesClip;
    }
    static BEN10_VU_FORCEINLINE void setWorkingClip(Core &vu, uint32_t clip) { vu.m_workingClip = clip; }
    // An FDIV result due by the end of the body: committed as
    // commitReadyPipelines commits it (the flag entries it applies first
    // change other status bits than the I/D ones it writes).
    static BEN10_VU_FORCEINLINE void commitQ(Core &vu, float value, uint32_t statusDi)
    {
        vu.m_state.q = value;
        const uint32_t currentDi = statusDi & 0x30u;
        vu.m_state.status = (vu.m_state.status & 0xFCFu) | currentDi | (currentDi << 6);
        vu.m_fdiv.valid = false;
    }
    // The Q results the passes before the last one took (findings/68): the
    // last of them, and the sticky I/D bits of all.
    static BEN10_VU_FORCEINLINE void commitLoopQ(Core &vu, float value, uint32_t statusDi, uint32_t stickyDi)
    {
        commitQ(vu, value, statusDi);
        vu.m_state.status |= (stickyDi & 0x30u) << 6;
    }
    // One still in flight: queueQ.
    static BEN10_VU_FORCEINLINE void pendQ(Core &vu, uint64_t readyCycle, float value, uint32_t statusDi)
    {
        vu.m_fdiv.valid = true;
        vu.m_fdiv.readyCycle = readyCycle;
        vu.m_fdiv.value = value;
        vu.m_fdiv.statusDi = statusDi & 0x30u;
    }
    // The pipeline events from here on: only the FDIV result can be queued
    // (canEnter, noQueuedWrites), and PATH1's next step is unchanged.
    static BEN10_VU_FORCEINLINE void commitEnd(Core &vu, uint32_t lastUpper)
    {
        // PATH1's steps due during the lean body.
        while (vu.m_xgkickNextCycle <= vu.m_cycle) [[unlikely]]
        {
            const uint64_t now = vu.m_cycle;
            vu.m_cycle = vu.m_xgkickNextCycle;
            vu.xgkickEvent();
            vu.m_cycle = now;
        }
        vu.m_nextCommitCycle = vu.m_fdiv.valid ? vu.m_fdiv.readyCycle : UINT64_MAX;
        vu.m_nextEventCycle = std::min(vu.m_nextCommitCycle, vu.m_xgkickNextCycle);
        vu.m_currentUpperInstruction = lastUpper;
        // The first body pair resets the VI branch backup (findings/21 s.34).
        vu.m_viBranchBackupValid = false;
    }
    static BEN10_VU_FORCEINLINE void recordBranchVi(Core &vu, uint8_t reg, int32_t oldValue)
    {
        vu.recordViWriteForBranch(reg, oldValue);
    }
};

} // namespace ben10::vu

#else
#define BEN10_VU1_LEAN 0
#endif

// Imported from PS2Recomp (include/runtime/ps2_vu1_upper_inl.h, as patched by
// patches/ps2recomp/0001-0074) by tools/vu_core_import (findings/21 s.35):
// the port's own VU model, GPL-3.0. Changed here from now on.
#ifndef BEN10_VU_CORE_UPPER_INL_H
#define BEN10_VU_CORE_UPPER_INL_H

// The VU upper (FMAC) executor, inline: included by vu/core/vu_core.h.
// Moved from src/lib/vu/ps2_vu1_upper.cpp. It is a template on the
// instruction: execUpperT<false, 0>(word) is the interpreter (any word at run
// time, what execUpper runs); execUpperT<true, W>(W) runs the word W known at
// build time (translated VU1 code). Every opcode case is under
// `if constexpr (BEN10_VU_UPPER_CASE(...))`, true for every case in the
// interpreter and only for W's own case otherwise, so a translated word
// instantiates only its own code: no compiler has to drop the other cases
// after inlining them (MSVC did not, findings/21 s.6), and the fields and the
// dest mask are constants.

#include <initializer_list>

#include <cmath>
#include <cstring>
#include <limits>
namespace ben10::vu
{

namespace ps2_vu1_upper_detail
{
    constexpr bool valueIn(uint32_t value, std::initializer_list<uint32_t> values)
    {
        for (uint32_t v : values)
            if (v == value)
                return true;
        return false;
    }
    // Bits 5:0 select the opcode; ops 0x3C-0x3F use the special selector.
    constexpr uint32_t upperOp(uint32_t word) { return word & 0x3Fu; }
    constexpr uint32_t upperSpecialOp(uint32_t word) { return (word & 0x3u) | ((word >> 4) & 0x7Cu); }
    // OPMULA/OPMSUB: the product operands (left = FS.yzxw, right =
    // FT.zxyw) and the result, left * right in x, y and z (subtracted from
    // ACC with acc), 0 in w. Four lanes at a time: written lane by lane,
    // the three-lane result was stored in pieces and read back whole by the
    // flag code, a store-forwarding stall on x86 (findings/55).
    inline void crossOperands(const float *vs, const float *vt, float *left, float *right, float *result,
                              const float *acc)
    {
#if BEN10_VU_FMAC_SIMD
        const __m128 a = _mm_loadu_ps(vs);
        const __m128 b = _mm_loadu_ps(vt);
        const __m128 l = _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1));
        const __m128 r = _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2));
        __m128 p = _mm_mul_ps(l, r);
        if (acc)
            p = _mm_sub_ps(_mm_loadu_ps(acc), p);
        p = _mm_and_ps(p, _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
        _mm_storeu_ps(left, l);
        _mm_storeu_ps(right, r);
        _mm_storeu_ps(result, p);
#else
        left[0] = vs[1];
        left[1] = vs[2];
        left[2] = vs[0];
        left[3] = vs[3];
        right[0] = vt[2];
        right[1] = vt[0];
        right[2] = vt[1];
        right[3] = vt[3];
        for (int c = 0; c < 3; c++)
            result[c] = acc ? acc[c] - left[c] * right[c] : left[c] * right[c];
        result[3] = 0.0f;
#endif
    }
    // Whether each lane of the word's result is computed from the same lane
    // of FS, FT and ACC only (FT's broadcast lane, Q and I are read on
    // their own): the FMAC arithmetic words but OPMULA/OPMSUB, and FTOI.
    // Not MAX/MINI, ITOF, ABS or CLIP (they read their operands raw).
    constexpr bool upperLanewise(uint32_t word)
    {
        const uint32_t op = upperOp(word);
        if (op < 0x3Cu)
            return op <= 0x2Du && !(op >= 0x10u && op <= 0x17u) && op != 0x1Du && op != 0x1Fu && op != 0x2Bu;
        const uint32_t special = upperSpecialOp(word);
        return special <= 0x2Du && !(special >= 0x10u && special <= 0x13u) && special != 0x1Du && special != 0x1Fu &&
               special != 0x2Bu;
    }
    // The lanes (x = bit 3) of the operand copies execUpperT keeps for a word
    // known at build time: DEST for a lanewise word, all four otherwise.
    // OPMULA/OPMSUB read x, y and z of both operands for any of x, y, z in
    // DEST, and w for w.
    constexpr uint8_t upperOperandLanes(bool known, uint32_t word)
    {
        const uint8_t dest = static_cast<uint8_t>((word >> 21) & 0xFu);
        if (!known)
            return 0xFu;
        if (upperLanewise(word))
            return dest;
        if (upperOp(word) == 0x2Eu || (upperOp(word) >= 0x3Cu && upperSpecialOp(word) == 0x2Eu))
            return static_cast<uint8_t>(((dest & 0xEu) != 0u ? 0xEu : 0u) | (dest & 0x1u));
        return 0xFu;
    }
    inline int32_t vuFloatToInt(float value, float scale)
    {
        const double scaled = static_cast<double>(value) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }
    // vuFloatToInt on four normalised lanes at once (findings/21 s.36). The
    // scale is a power of two (1, 16, 4096, 32768), so value * scale is exact
    // in float as in double unless it overflows to infinity; a product of at
    // least 2^31 (the first float at or above 2147483647) gives INT32_MAX,
    // and cvttps2dq gives INT32_MIN for -2^31 and below, as the clamp does,
    // and truncates the rest as the cast does. The operands are normalised
    // (no NaN).
    inline void vuFloatToInt4(const float *value, float scale, float *out)
    {
#if BEN10_VU_FMAC_SIMD
        const __m128 scaled = _mm_mul_ps(_mm_loadu_ps(value), _mm_set1_ps(scale));
        const __m128i truncated = _mm_cvttps_epi32(scaled);
        const __m128i high = _mm_castps_si128(_mm_cmpge_ps(scaled, _mm_set1_ps(2147483648.0f)));
        const __m128i r = _mm_or_si128(_mm_andnot_si128(high, truncated), _mm_and_si128(high, _mm_set1_epi32(0x7FFFFFFF)));
        _mm_storeu_ps(out, _mm_castsi128_ps(r));
#else
        for (int c = 0; c < 4; c++)
        {
            const int32_t iv = vuFloatToInt(value[c], scale);
            std::memcpy(&out[c], &iv, 4);
        }
#endif
    }

    // MAX/MINI compare the raw 32-bit patterns, as sign-magnitude numbers
    // (the order of IEEE floats), and return one operand unchanged. They do
    // not flush denormals to zero like the arithmetic ops: games use
    // "MAX.xyzw vfA, vfB, vfB" as a plain move of integer data (Ben 10 copies
    // its VIF-unpacked vertex colours, small integers whose bit patterns are
    // denormal floats, into the GIF packet that way; flushing them made every
    // textured model black).
    inline float vuRawMax(float a, float b)
    {
        int32_t ia, ib;
        std::memcpy(&ia, &a, 4);
        std::memcpy(&ib, &b, 4);
        const int32_t r = (ia < 0 && ib < 0) ? (ia < ib ? ia : ib) : (ia > ib ? ia : ib);
        float out;
        std::memcpy(&out, &r, 4);
        return out;
    }

    inline float vuRawMin(float a, float b)
    {
        int32_t ia, ib;
        std::memcpy(&ia, &a, 4);
        std::memcpy(&ib, &b, 4);
        const int32_t r = (ia < 0 && ib < 0) ? (ia > ib ? ia : ib) : (ia < ib ? ia : ib);
        float out;
        std::memcpy(&out, &r, 4);
        return out;
    }
}

namespace ps2_vu1_upper_detail
{
    // vuRawMax/vuRawMin on four lanes (b: FT's lanes, or one value in all
    // four), the result written with one 16-byte store: built lane by lane,
    // applyDest's 16-byte read of it was a store-forwarding stall
    // (findings/55).
    template <bool kMax>
    inline void vuRawMinMax4(const float *a, const float *b, float bc, bool broadcastB, float *out)
    {
#if BEN10_VU_FMAC_SIMD
        const __m128i ia = _mm_castps_si128(_mm_loadu_ps(a));
        const __m128i ib = _mm_castps_si128(broadcastB ? _mm_set1_ps(bc) : _mm_loadu_ps(b));
        const __m128i gt = _mm_cmpgt_epi32(ia, ib);
        const __m128i hi = _mm_or_si128(_mm_and_si128(gt, ia), _mm_andnot_si128(gt, ib)); // the larger
        const __m128i lo = _mm_or_si128(_mm_and_si128(gt, ib), _mm_andnot_si128(gt, ia)); // the smaller
        // Both negative: the order of the patterns is reversed.
        const __m128i bothNegative = _mm_srai_epi32(_mm_and_si128(ia, ib), 31);
        const __m128i want = kMax ? hi : lo;
        const __m128i other = kMax ? lo : hi;
        _mm_storeu_ps(out, _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(bothNegative, other), _mm_andnot_si128(bothNegative, want))));
#else
        for (int c = 0; c < 4; c++)
            out[c] = kMax ? vuRawMax(a[c], broadcastB ? bc : b[c]) : vuRawMin(a[c], broadcastB ? bc : b[c]);
#endif
    }
}

// True when the case with these opcodes is to be compiled: always in the
// interpreter (kConst false), only the known word's own case otherwise.
#define BEN10_VU_UPPER_CASE(...) \
    (!kConst || ps2_vu1_upper_detail::valueIn(ps2_vu1_upper_detail::upperOp(kInstr), {__VA_ARGS__}))
// The broadcast lane of FT, normalised (as is when kKnownNormal says so).
#define BEN10_VU_BROADCAST_FT(lane) \
    (((kKnownNormal & 0x2u) != 0u) ? m_state.vf[ft][(lane) & 3u] : broadcast(m_state.vf[ft], (lane)))
#define BEN10_VU_UPPER_SPECIAL_CASE(...) \
    (!kConst || ps2_vu1_upper_detail::valueIn(ps2_vu1_upper_detail::upperSpecialOp(kInstr), {__VA_ARGS__}))

// ============================================================================
// Upper instructions (FMAC pipeline)
// ============================================================================
template <bool kConst, uint32_t kInstr, uint8_t kKnownNormal>
BEN10_VU_FORCEINLINE void Core::execUpperT(uint32_t instrArg)
{
    using namespace ps2_vu1_upper_detail;
    const uint32_t instr = kConst ? kInstr : instrArg;
    // The flag entry may be left out (bit 3), may not (bit 4), or the
    // member says (findings/21 s.34).
    constexpr int kElideMode = (kKnownNormal & 0x8u) != 0u ? 1 : ((kKnownNormal & 0x10u) != 0u ? 0 : -1);
    m_currentUpperInstruction = instr;
    // Fields (written out here: the short helpers of src/lib/vu/ps2_vu1_detail.h
    // would clash with macros of the same names in other headers).
    uint8_t dest = static_cast<uint8_t>((instr >> 21) & 0xFu);
    uint8_t ft = static_cast<uint8_t>((instr >> 16) & 0x1Fu);
    uint8_t fs = static_cast<uint8_t>((instr >> 11) & 0x1Fu);
    uint8_t fd = static_cast<uint8_t>((instr >> 6) & 0x1Fu);
    uint8_t op = instr & 0x3F;

    float *vd = m_state.vf[fd];
    float normalizedVs[4];
    float normalizedVt[4];
    float normalizedAcc[4];
    // The same as normalizeOperand per lane, four lanes at a time; an
    // operand known to be normalised already (kKnownNormal: in the lanes
    // the instruction writes, the only ones its result and flags use) is
    // copied as it is.
    // A word known at build time whose lanes are independent
    // (upperLanewise) keeps only its DEST lanes and clears the others: their
    // results and flags are never used (applyDest, fmacFlagsFast and the
    // per-lane code take DEST lanes only), but the host computes all four,
    // and a lane left by FTOI or an integer move (a denormal as a float)
    // costs a microcode assist in the multiply on many x86 CPUs, and failed
    // the normalisation's fast check (findings/55).
    constexpr uint8_t kLanes = upperOperandLanes(kConst, kInstr);
    if constexpr ((kKnownNormal & 0x1u) != 0u)
        ps2_vu1_fmac_detail::copyLanes4<kLanes>(m_state.vf[fs], normalizedVs);
    else
        ps2_vu1_fmac_detail::normalizeOperandLanes4<kLanes>(m_state.vf[fs], normalizedVs);
    if constexpr ((kKnownNormal & 0x2u) != 0u)
        ps2_vu1_fmac_detail::copyLanes4<kLanes>(m_state.vf[ft], normalizedVt);
    else
        ps2_vu1_fmac_detail::normalizeOperandLanes4<kLanes>(m_state.vf[ft], normalizedVt);
    if constexpr ((kKnownNormal & 0x4u) != 0u)
        ps2_vu1_fmac_detail::copyLanes4<kLanes>(m_state.acc, normalizedAcc);
    else
        ps2_vu1_fmac_detail::normalizeOperandLanes4<kLanes>(m_state.acc, normalizedAcc);
    const float *vs = normalizedVs;
    const float *vt = normalizedVt;
    const float *acc = normalizedAcc;
    const float q = normalizeOperand(m_state.q);
    const float i = normalizeOperand(m_state.i);
    float result[4];

    // Upper opcode decoding (bits 5:0 of upper word)
    switch (op)
    {
    case 0x00:
    case 0x01:
    case 0x02:
    case 0x03: // ADDbc
        if constexpr (BEN10_VU_UPPER_CASE(0x00, 0x01, 0x02, 0x03))
        {
            float bc = BEN10_VU_BROADCAST_FT(op & 3);
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] + bc;
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x04:
    case 0x05:
    case 0x06:
    case 0x07: // SUBbc
        if constexpr (BEN10_VU_UPPER_CASE(0x04, 0x05, 0x06, 0x07))
        {
            float bc = BEN10_VU_BROADCAST_FT(op & 3);
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] - bc;
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x08:
    case 0x09:
    case 0x0A:
    case 0x0B: // MADDbc
        if constexpr (BEN10_VU_UPPER_CASE(0x08, 0x09, 0x0A, 0x0B))
        {
            float bc = BEN10_VU_BROADCAST_FT(op & 3);
            const float ops[4] = {bc, bc, bc, bc}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] + vs[c] * bc;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x0C:
    case 0x0D:
    case 0x0E:
    case 0x0F: // MSUBbc
        if constexpr (BEN10_VU_UPPER_CASE(0x0C, 0x0D, 0x0E, 0x0F))
        {
            float bc = BEN10_VU_BROADCAST_FT(op & 3);
            const float ops[4] = {bc, bc, bc, bc}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] - vs[c] * bc;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x10:
    case 0x11:
    case 0x12:
    case 0x13: // MAXbc
        if constexpr (BEN10_VU_UPPER_CASE(0x10, 0x11, 0x12, 0x13))
        {
            // Raw operands, not the normalised copies (see vuRawMax).
            const float bc = m_state.vf[ft][op & 3];
            vuRawMinMax4<true>(m_state.vf[fs], nullptr, bc, true, result);
            applyDest(vd, result, dest);
            return;
        }
        return;
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17: // MINIbc
        if constexpr (BEN10_VU_UPPER_CASE(0x14, 0x15, 0x16, 0x17))
        {
            const float bc = m_state.vf[ft][op & 3];
            vuRawMinMax4<false>(m_state.vf[fs], nullptr, bc, true, result);
            applyDest(vd, result, dest);
            return;
        }
        return;
    case 0x18:
    case 0x19:
    case 0x1A:
    case 0x1B: // MULbc
        if constexpr (BEN10_VU_UPPER_CASE(0x18, 0x19, 0x1A, 0x1B))
        {
            float bc = BEN10_VU_BROADCAST_FT(op & 3);
            const float ops[4] = {bc, bc, bc, bc}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] * bc;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x1C: // MULq
        if constexpr (BEN10_VU_UPPER_CASE(0x1C))
        {
            const float ops[4] = {q, q, q, q}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] * q;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x1D: // MAXi
        if constexpr (BEN10_VU_UPPER_CASE(0x1D))
        {
            vuRawMinMax4<true>(m_state.vf[fs], nullptr, m_state.i, true, result);
            applyDest(vd, result, dest);
            return;
        }
        return;
    case 0x1E: // MULi
        if constexpr (BEN10_VU_UPPER_CASE(0x1E))
        {
            const float ops[4] = {i, i, i, i}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] * i;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x1F: // MINIi
        if constexpr (BEN10_VU_UPPER_CASE(0x1F))
        {
            vuRawMinMax4<false>(m_state.vf[fs], nullptr, m_state.i, true, result);
            applyDest(vd, result, dest);
            return;
        }
        return;
    case 0x20: // ADDq
        if constexpr (BEN10_VU_UPPER_CASE(0x20))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] + q;
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x21: // MADDq
        if constexpr (BEN10_VU_UPPER_CASE(0x21))
        {
            const float ops[4] = {q, q, q, q}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] + vs[c] * q;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x22: // ADDi
        if constexpr (BEN10_VU_UPPER_CASE(0x22))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] + i;
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x23: // MADDi
        if constexpr (BEN10_VU_UPPER_CASE(0x23))
        {
            const float ops[4] = {i, i, i, i}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] + vs[c] * i;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x24: // SUBq
        if constexpr (BEN10_VU_UPPER_CASE(0x24))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] - q;
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x25: // MSUBq
        if constexpr (BEN10_VU_UPPER_CASE(0x25))
        {
            const float ops[4] = {q, q, q, q}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] - vs[c] * q;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x26: // SUBi
        if constexpr (BEN10_VU_UPPER_CASE(0x26))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] - i;
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x27: // MSUBi
        if constexpr (BEN10_VU_UPPER_CASE(0x27))
        {
            const float ops[4] = {i, i, i, i}; // the product operands (applyFmacDest)
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] - vs[c] * i;
            applyFmacDest(vd, result, dest, vs, ops, kElideMode, instr);
            return;
        }
        return;
    case 0x28: // ADD
        if constexpr (BEN10_VU_UPPER_CASE(0x28))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] + vt[c];
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x29: // MADD
        if constexpr (BEN10_VU_UPPER_CASE(0x29))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] + vs[c] * vt[c];
            applyFmacDest(vd, result, dest, vs, vt, kElideMode, instr);
            return;
        }
        return;
    case 0x2A: // MUL
        if constexpr (BEN10_VU_UPPER_CASE(0x2A))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] * vt[c];
            applyFmacDest(vd, result, dest, vs, vt, kElideMode, instr);
            return;
        }
        return;
    case 0x2B: // MAX
        if constexpr (BEN10_VU_UPPER_CASE(0x2B))
        {
            vuRawMinMax4<true>(m_state.vf[fs], m_state.vf[ft], 0.0f, false, result);
            applyDest(vd, result, dest);
            return;
        }
        return;
    case 0x2C: // SUB
        if constexpr (BEN10_VU_UPPER_CASE(0x2C))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = vs[c] - vt[c];
            applyFmacDest(vd, result, dest, nullptr, nullptr, kElideMode, instr);
            return;
        }
        return;
    case 0x2D: // MSUB
        if constexpr (BEN10_VU_UPPER_CASE(0x2D))
        {
            BEN10_VU_UNROLL_LANES
            for (int c = 0; c < 4; c++)
                result[c] = acc[c] - vs[c] * vt[c];
            applyFmacDest(vd, result, dest, vs, vt, kElideMode, instr);
            return;
        }
        return;
    case 0x2E: // OPMSUB
        if constexpr (BEN10_VU_UPPER_CASE(0x2E))
        {
            float opLeft[4]; // as fmacProductOperands4
            float opRight[4];
            crossOperands(vs, vt, opLeft, opRight, result, acc);
            applyFmacDest(vd, result, dest, opLeft, opRight, kElideMode, instr);
            return;
        }
        return;
    case 0x2F: // MINI
        if constexpr (BEN10_VU_UPPER_CASE(0x2F))
        {
            vuRawMinMax4<false>(m_state.vf[fs], m_state.vf[ft], 0.0f, false, result);
            applyDest(vd, result, dest);
            return;

        // Upper special group (low op 0x3C..0x3F).
        // Like lower1 special, the real selector is not just bits 5:0.  Dobie decodes:
        //   op = (instr & 0x3) | ((instr >> 4) & 0x7C)
        // Several instructions in this group also use FT as the destination, not FD.
        }
        return;
    case 0x3C:
    case 0x3D:
    case 0x3E:
    case 0x3F:
        if constexpr (BEN10_VU_UPPER_CASE(0x3C, 0x3D, 0x3E, 0x3F))
        {
            const uint8_t specialOp = static_cast<uint8_t>((instr & 0x3u) | ((instr >> 4) & 0x7Cu));
            float *vtDest = m_state.vf[ft];

            switch (specialOp)
            {
            case 0x00:
            case 0x01:
            case 0x02:
            case 0x03: // ADDAbc
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x00, 0x01, 0x02, 0x03))
                {
                    float bc = BEN10_VU_BROADCAST_FT(specialOp & 3);
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] + bc;
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x04:
            case 0x05:
            case 0x06:
            case 0x07: // SUBAbc
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x04, 0x05, 0x06, 0x07))
                {
                    float bc = BEN10_VU_BROADCAST_FT(specialOp & 3);
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] - bc;
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x08:
            case 0x09:
            case 0x0A:
            case 0x0B: // MADDAbc
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x08, 0x09, 0x0A, 0x0B))
                {
                    float bc = BEN10_VU_BROADCAST_FT(specialOp & 3);
                    const float ops[4] = {bc, bc, bc, bc}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] + vs[c] * bc;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x0C:
            case 0x0D:
            case 0x0E:
            case 0x0F: // MSUBAbc
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x0C, 0x0D, 0x0E, 0x0F))
                {
                    float bc = BEN10_VU_BROADCAST_FT(specialOp & 3);
                    const float ops[4] = {bc, bc, bc, bc}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] - vs[c] * bc;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x10: // ITOF0
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x10))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                    {
                        int32_t iv;
                        std::memcpy(&iv, &m_state.vf[fs][c], 4);
                        result[c] = static_cast<float>(iv);
                    }
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x11: // ITOF4
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x11))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                    {
                        int32_t iv;
                        std::memcpy(&iv, &m_state.vf[fs][c], 4);
                        result[c] = static_cast<float>(iv) / 16.0f;
                    }
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x12: // ITOF12
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x12))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                    {
                        int32_t iv;
                        std::memcpy(&iv, &m_state.vf[fs][c], 4);
                        result[c] = static_cast<float>(iv) / 4096.0f;
                    }
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x13: // ITOF15
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x13))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                    {
                        int32_t iv;
                        std::memcpy(&iv, &m_state.vf[fs][c], 4);
                        result[c] = static_cast<float>(iv) / 32768.0f;
                    }
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x14: // FTOI0
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x14))
                {
                    vuFloatToInt4(vs, 1.0f, result);
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x15: // FTOI4
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x15))
                {
                    vuFloatToInt4(vs, 16.0f, result);
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x16: // FTOI12
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x16))
                {
                    vuFloatToInt4(vs, 4096.0f, result);
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x17: // FTOI15
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x17))
                {
                    vuFloatToInt4(vs, 32768.0f, result);
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x18:
            case 0x19:
            case 0x1A:
            case 0x1B: // MULAbc
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x18, 0x19, 0x1A, 0x1B))
                {
                    float bc = BEN10_VU_BROADCAST_FT(specialOp & 3);
                    const float ops[4] = {bc, bc, bc, bc}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] * bc;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x1C: // MULAq
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x1C))
                {
                    const float ops[4] = {q, q, q, q}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] * q;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x1D: // ABS
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x1D))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = std::fabs(vs[c]);
                    applyDest(vtDest, result, dest);
                    return;
                }
                return;
            case 0x1E: // MULAi
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x1E))
                {
                    const float ops[4] = {i, i, i, i}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] * i;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x1F: // CLIP
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x1F))
                {
                    uint32_t wBits = 0u;
                    std::memcpy(&wBits, &m_state.vf[ft][3], sizeof(wBits));
                    const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;

                    const auto exceedsClipPlane = [limit](float value, uint32_t signMask)
                    {
                        uint32_t bits = 0u;
                        std::memcpy(&bits, &value, sizeof(bits));
                        bits ^= signMask;
                        int32_t orderedBits = 0;
                        std::memcpy(&orderedBits, &bits, sizeof(orderedBits));
                        return orderedBits > limit;
                    };

                    uint32_t flags = 0u;
                    if (exceedsClipPlane(m_state.vf[fs][0], 0x00000000u))
                        flags |= 0x01u;
                    if (exceedsClipPlane(m_state.vf[fs][0], 0x80000000u))
                        flags |= 0x02u;
                    if (exceedsClipPlane(m_state.vf[fs][1], 0x00000000u))
                        flags |= 0x04u;
                    if (exceedsClipPlane(m_state.vf[fs][1], 0x80000000u))
                        flags |= 0x08u;
                    if (exceedsClipPlane(m_state.vf[fs][2], 0x00000000u))
                        flags |= 0x10u;
                    if (exceedsClipPlane(m_state.vf[fs][2], 0x80000000u))
                        flags |= 0x20u;
                    queueClip(flags);
                    return;
                }
                return;
            case 0x20: // ADDAq
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x20))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] + q;
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x21: // MADDAq
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x21))
                {
                    const float ops[4] = {q, q, q, q}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] + vs[c] * q;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x22: // ADDAi
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x22))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] + i;
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x23: // MADDAi
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x23))
                {
                    const float ops[4] = {i, i, i, i}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] + vs[c] * i;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x24: // SUBAq
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x24))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] - q;
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x25: // MSUBAq
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x25))
                {
                    const float ops[4] = {q, q, q, q}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] - vs[c] * q;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x26: // SUBAi
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x26))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] - i;
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x27: // MSUBAi
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x27))
                {
                    const float ops[4] = {i, i, i, i}; // the product operands (applyFmacDest)
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] - vs[c] * i;
                    applyFmacDestAcc(result, dest, vs, ops, kElideMode, instr);
                    return;
                }
                return;
            case 0x28: // ADDA
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x28))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] + vt[c];
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x29: // MADDA
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x29))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] + vs[c] * vt[c];
                    applyFmacDestAcc(result, dest, vs, vt, kElideMode, instr);
                    return;
                }
                return;
            case 0x2A: // MULA
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x2A))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] * vt[c];
                    applyFmacDestAcc(result, dest, vs, vt, kElideMode, instr);
                    return;
                }
                return;
            case 0x2C: // SUBA
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x2C))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = vs[c] - vt[c];
                    applyFmacDestAcc(result, dest, nullptr, nullptr, kElideMode, instr);
                    return;
                }
                return;
            case 0x2D: // MSUBA
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x2D))
                {
                    BEN10_VU_UNROLL_LANES
                    for (int c = 0; c < 4; c++)
                        result[c] = acc[c] - vs[c] * vt[c];
                    applyFmacDestAcc(result, dest, vs, vt, kElideMode, instr);
                    return;
                }
                return;
            case 0x2E: // OPMULA
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x2E))
                {
                    float opLeft[4]; // as fmacProductOperands4
                    float opRight[4];
                    crossOperands(vs, vt, opLeft, opRight, result, nullptr);
                    applyFmacDestAcc(result, dest, opLeft, opRight, kElideMode, instr);
                    return;
                }
                return;
            case 0x2F:
            case 0x30: // NOP
                if constexpr (BEN10_VU_UPPER_SPECIAL_CASE(0x2F, 0x30))
                {
                    return;
                }
                return;
            default:
                reportReservedInstruction(true, instr);
                return;
            }
        }
        return;

    case 0x30:
    case 0x31:
    case 0x32:
    case 0x33:
    default:
        reportReservedInstruction(true, instr);
        return;
    }
}

#undef BEN10_VU_UPPER_CASE
#undef BEN10_VU_UPPER_SPECIAL_CASE
#undef BEN10_VU_BROADCAST_FT

BEN10_VU_FORCEINLINE void Core::execUpper(uint32_t instr)
{
    execUpperT<false, 0u>(instr);
}


} // namespace ben10::vu
#endif

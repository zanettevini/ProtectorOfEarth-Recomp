// Imported from PS2Recomp (include/runtime/ps2_vu1_fmac_inl.h, as patched by
// patches/ps2recomp/0001-0074) by tools/vu_core_import (findings/21 s.35):
// the port's own VU model, GPL-3.0. Changed here from now on.
#ifndef BEN10_VU_CORE_FMAC_INL_H
#define BEN10_VU_CORE_FMAC_INL_H

// The FMAC result and flag helpers of the VU interpreter, inline: included
// by vu/core/vu_core.h so that execUpper inlined with a constant
// instruction (translated VU1 code) folds through them too. Moved unchanged
// from src/lib/vu/ps2_vu1_core.cpp; field extractions and the lane masks
// are written out (the short helper names clash with macros elsewhere).

#include <cmath>
#include <cstring>
#include <limits>

// SSE2 (every x86-64 compiler): the four-lane fast path of the FMAC flags
// below. Other targets use the per-lane code only.
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#define BEN10_VU_FMAC_SIMD 1
#include <emmintrin.h>
namespace ben10::vu
{
#else
#define BEN10_VU_FMAC_SIMD 0
#endif

namespace ps2_vu1_fmac_detail
{
    inline uint32_t exponentOf(float value)
    {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        return (bits >> 23) & 0xFFu;
    }

    // Whether the upper word computes ACC +/- a product (MADD, MSUB,
    // OPMSUB and their ACC/bc/q/i forms): their result is rounded twice in
    // float (product, then sum), once in the exact model.
    constexpr bool isProductSum(uint32_t upper)
    {
        const uint32_t op = upper & 0x3Fu;
        const uint32_t special = op >= 0x3Cu ? ((upper & 3u) | ((upper >> 4) & 0x7Cu)) : 0xFFu;
        return (op >= 0x08u && op <= 0x0Fu) ||
               op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u ||
               op == 0x29u || op == 0x2Du || op == 0x2Eu ||
               (special >= 0x08u && special <= 0x0Fu) ||
               special == 0x21u || special == 0x23u || special == 0x25u ||
               special == 0x27u || special == 0x29u || special == 0x2Du;
    }

    // Whether the upper word is a plain product (MUL, MULA and their bc/q/i
    // forms, OPMULA): its exact result is zero exactly when an operand is.
    constexpr bool isPlainProduct(uint32_t upper)
    {
        const uint32_t op = upper & 0x3Fu;
        const uint32_t special = op >= 0x3Cu ? ((upper & 3u) | ((upper >> 4) & 0x7Cu)) : 0xFFu;
        const auto product = [](uint32_t o)
        { return (o >= 0x18u && o <= 0x1Cu) || o == 0x1Eu || o == 0x2Au; };
        return product(op) || (special != 0xFFu && (product(special) || special == 0x2Eu));
    }

    // A dest mask (x = bit 3 ... w = bit 0) with its bits reversed: lane
    // order (x = bit 0), as _mm_movemask_ps returns it, and back.
    // Core::normalizeOperand on four lanes: exponent 0 becomes a
    // signed zero, exponent 255 the largest finite value with its sign.
    inline void normalizeOperands4(const float *in, float *out)
    {
#if BEN10_VU_FMAC_SIMD
        const __m128i bits = _mm_castps_si128(_mm_loadu_ps(in));
        const __m128i exponentMask = _mm_set1_epi32(0x7F800000);
        const __m128i exponent = _mm_and_si128(bits, exponentMask);
        // Common case: no lane with exponent 0 or 255, nothing to change. One
        // compare (findings/21 s.36): exponent + 2^23 is above 2^23 exactly
        // for exponents 1-254 (0 gives 2^23, 255 wraps to INT32_MIN).
        const __m128i normal = _mm_cmpgt_epi32(_mm_add_epi32(exponent, _mm_set1_epi32(0x00800000)), _mm_set1_epi32(0x00800000));
        if (_mm_movemask_ps(_mm_castsi128_ps(normal)) == 0xF) [[likely]]
        {
            _mm_storeu_ps(out, _mm_castsi128_ps(bits));
            return;
        }
        const __m128i sign = _mm_and_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
        const __m128i isZero = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
        const __m128i isMax = _mm_cmpeq_epi32(exponent, exponentMask);
        __m128i r = _mm_or_si128(_mm_and_si128(isZero, sign), _mm_andnot_si128(isZero, bits));
        r = _mm_or_si128(_mm_and_si128(isMax, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF))), _mm_andnot_si128(isMax, r));
        _mm_storeu_ps(out, _mm_castsi128_ps(r));
#else
        for (uint32_t component = 0; component < 4u; ++component)
        {
            uint32_t b = 0;
            std::memcpy(&b, &in[component], 4);
            const uint32_t exponent = (b >> 23) & 0xFFu;
            if (exponent == 0u)
                b &= 0x80000000u;
            else if (exponent == 0xFFu)
                b = (b & 0x80000000u) | 0x7F7FFFFFu;
            std::memcpy(&out[component], &b, 4);
        }
#endif
    }

    // normalizeOperands4 for the lanes in kLanes (x = bit 3), the other
    // lanes cleared to +0; the fast check looks at those lanes only.
    template <uint8_t kLanes>
    inline void normalizeOperandLanes4(const float *in, float *out)
    {
        if constexpr (kLanes == 0xFu)
            normalizeOperands4(in, out);
        else
        {
#if BEN10_VU_FMAC_SIMD
            const __m128i keep = _mm_set_epi32((kLanes & 0x1u) ? -1 : 0, (kLanes & 0x2u) ? -1 : 0,
                                               (kLanes & 0x4u) ? -1 : 0, (kLanes & 0x8u) ? -1 : 0);
            const __m128i bits = _mm_and_si128(_mm_castps_si128(_mm_loadu_ps(in)), keep);
            const __m128i exponentMask = _mm_set1_epi32(0x7F800000);
            const __m128i exponent = _mm_and_si128(bits, exponentMask);
            // As normalizeOperands4; a cleared lane (exponent 0) is a zero
            // already.
            const __m128i normal = _mm_cmpgt_epi32(_mm_add_epi32(exponent, _mm_set1_epi32(0x00800000)), _mm_set1_epi32(0x00800000));
            constexpr int kMovemask = ((kLanes & 0x8u) ? 1 : 0) | ((kLanes & 0x4u) ? 2 : 0) | ((kLanes & 0x2u) ? 4 : 0) |
                                      ((kLanes & 0x1u) ? 8 : 0);
            if ((_mm_movemask_ps(_mm_castsi128_ps(normal)) & kMovemask) == kMovemask) [[likely]]
            {
                _mm_storeu_ps(out, _mm_castsi128_ps(bits));
                return;
            }
            const __m128i sign = _mm_and_si128(bits, _mm_set1_epi32(static_cast<int>(0x80000000u)));
            const __m128i isZero = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
            const __m128i isMax = _mm_cmpeq_epi32(exponent, exponentMask);
            __m128i r = _mm_or_si128(_mm_and_si128(isZero, sign), _mm_andnot_si128(isZero, bits));
            r = _mm_or_si128(_mm_and_si128(isMax, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF))), _mm_andnot_si128(isMax, r));
            _mm_storeu_ps(out, _mm_castsi128_ps(r));
#else
            normalizeOperands4(in, out);
            for (uint32_t component = 0; component < 4u; ++component)
                if ((kLanes & (0x8u >> component)) == 0u)
                    out[component] = 0.0f;
#endif
        }
    }
    // The lanes in kLanes as they are, the others cleared to +0.
    template <uint8_t kLanes>
    inline void copyLanes4(const float *in, float *out)
    {
        if constexpr (kLanes == 0xFu)
            std::memcpy(out, in, 16);
        else
        {
#if BEN10_VU_FMAC_SIMD
            const __m128i keep = _mm_set_epi32((kLanes & 0x1u) ? -1 : 0, (kLanes & 0x2u) ? -1 : 0,
                                               (kLanes & 0x4u) ? -1 : 0, (kLanes & 0x8u) ? -1 : 0);
            _mm_storeu_ps(out, _mm_castsi128_ps(_mm_and_si128(_mm_castps_si128(_mm_loadu_ps(in)), keep)));
#else
            for (uint32_t component = 0; component < 4u; ++component)
                out[component] = (kLanes & (0x8u >> component)) != 0u ? in[component] : 0.0f;
#endif
        }
    }

    constexpr uint8_t kReverse4[16] = {0x0u, 0x8u, 0x4u, 0xCu, 0x2u, 0xAu, 0x6u, 0xEu,
                                       0x1u, 0x9u, 0x5u, 0xDu, 0x3u, 0xBu, 0x7u, 0xFu};
}

BEN10_VU_FORCEINLINE float Core::broadcast(const float *vf, uint8_t bc)
{
    return normalizeOperand(vf[bc & 3u]);
}

BEN10_VU_FORCEINLINE float Core::normalizeResult(float value, uint32_t &laneFlags) const
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const uint32_t sign = bits & 0x80000000u;
    const uint32_t magnitude = bits & 0x7FFFFFFFu;
    const uint32_t exponent = (bits >> 23) & 0xFFu;

    laneFlags = sign != 0u ? 0x2u : 0u;
    if (magnitude == 0u)
    {
        laneFlags |= 0x1u;
    }
    else if (exponent == 0u)
    {
        laneFlags |= 0x5u;
        bits = sign;
    }
    else if (exponent == 0xFFu)
    {
        laneFlags |= 0x8u;
        bits = sign | 0x7F7FFFFFu;
    }

    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

BEN10_VU_FORCEINLINE void Core::applyDest(float *dst, const float *result, uint8_t dest)
{
#if BEN10_VU_FMAC_SIMD
    // One 16-byte store, the other lanes kept: a register written lane by
    // lane and then read whole by the next instruction (a load of 16 bytes
    // after smaller stores) is a store-forwarding stall on x86
    // (findings/55).
    if (dest == 0u)
        return;
    const __m128i keep = _mm_set_epi32((dest & 0x1u) ? -1 : 0, (dest & 0x2u) ? -1 : 0, (dest & 0x4u) ? -1 : 0,
                                       (dest & 0x8u) ? -1 : 0);
    const __m128i r = _mm_castps_si128(_mm_loadu_ps(result));
    const __m128i d = _mm_castps_si128(_mm_loadu_ps(dst));
    _mm_storeu_ps(dst, _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(keep, r), _mm_andnot_si128(keep, d))));
    return;
#endif
    if (dest & 0x8u)
        dst[0] = result[0];
    if (dest & 0x4u)
        dst[1] = result[1];
    if (dest & 0x2u)
        dst[2] = result[2];
    if (dest & 0x1u)
        dst[3] = result[3];
}

BEN10_VU_FORCEINLINE void Core::applyDestAcc(const float *result, uint8_t dest)
{
    applyDest(m_state.acc, result, dest);
}

BEN10_VU_FMAC_INLINE void Core::normalizeFmacResult(float *result, uint8_t dest,
                                         uint8_t laneFlags[4],
                                         const float *productLeft, const float *productRight)
{
    BEN10_VU_UNROLL_LANES
    for (uint32_t component = 0; component < 4u; ++component)
    {
        laneFlags[component] = 0u;
        if ((dest & static_cast<uint8_t>(1u << (3u - component))) == 0u)
            continue;

        // Fast path, exact (findings/21 s.10). The exact model only changes
        // the float result when the exact value is zero, above FLT_MAX or
        // below FLT_MIN; otherwise the flags are just its sign. With the
        // float result's exponent in 3..252 (|r| in [2^-124, 2^126)):
        // - one operation (ADD, SUB, MUL...): the exact value is within one
        //   ulp of r, so it is nonzero, has r's sign and is in range;
        // - ACC +/- product: also the rounded product p is off by at most
        //   one ulp(p); with p not overflowed (exponent <= 253) and at most
        //   2^20 times |r|, the exact value is within |r|/4 of r.
        // This holds for any rounding mode and with a fused multiply-add.
        if (const uint32_t exponent = ps2_vu1_fmac_detail::exponentOf(result[component]);
            exponent >= 3u && exponent <= 252u)
        {
            bool safe = true;
            if (ps2_vu1_fmac_detail::isProductSum(m_currentUpperInstruction))
            {
                float left = 0.0f;
                float right = 0.0f;
                if (productLeft)
                {
                    left = productLeft[component];
                    right = productRight[component];
                }
                else
                    fmacProductOperands(component, left, right);
                const uint32_t productExponent = ps2_vu1_fmac_detail::exponentOf(left * right);
                safe = productExponent <= 253u && productExponent <= exponent + 20u;
            }
            if (safe)
            {
                laneFlags[component] = std::signbit(result[component]) ? 0x2u : 0u;
                continue;
            }
        }

        long double exactResult = 0.0L;
        if (calculateFmacExactResult(component, exactResult))
        {
            laneFlags[component] = normalizeFmacExactResult(result[component], exactResult);
            continue;
        }

        uint32_t flags = 0u;
        result[component] = normalizeResult(result[component], flags);
        laneFlags[component] = static_cast<uint8_t>(flags);
    }
}

BEN10_VU_FMAC_INLINE bool Core::calculateFmacExactResult(uint32_t component,
                                               long double &result) const
{
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t special = op >= 0x3Cu
                                ? static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu))
                                : 0xFFu;
    const uint8_t fs = static_cast<uint8_t>((upper >> 11) & 0x1Fu);
    const uint8_t ft = static_cast<uint8_t>((upper >> 16) & 0x1Fu);

    const auto operand = [this](float value)
    {
        return static_cast<long double>(normalizeOperand(value));
    };
    const auto vs = [&](uint32_t lane)
    {
        return operand(m_state.vf[fs][lane]);
    };
    const auto vt = [&](uint32_t lane)
    {
        return operand(m_state.vf[ft][lane]);
    };
    const auto acc = [&](uint32_t lane)
    {
        return operand(m_state.acc[lane]);
    };

    const long double q = operand(m_state.q);
    const long double i = operand(m_state.i);

    if (op < 0x3Cu)
    {
        if (op <= 0x03u)
            result = vs(component) + vt(op & 3u);
        else if (op <= 0x07u)
            result = vs(component) - vt(op & 3u);
        else if (op <= 0x0Bu)
            result = acc(component) + vs(component) * vt(op & 3u);
        else if (op <= 0x0Fu)
            result = acc(component) - vs(component) * vt(op & 3u);
        else if (op >= 0x18u && op <= 0x1Bu)
            result = vs(component) * vt(op & 3u);
        else
        {
            switch (op)
            {
            case 0x1Cu:
                result = vs(component) * q;
                break;
            case 0x1Eu:
                result = vs(component) * i;
                break;
            case 0x20u:
                result = vs(component) + q;
                break;
            case 0x21u:
                result = acc(component) + vs(component) * q;
                break;
            case 0x22u:
                result = vs(component) + i;
                break;
            case 0x23u:
                result = acc(component) + vs(component) * i;
                break;
            case 0x24u:
                result = vs(component) - q;
                break;
            case 0x25u:
                result = acc(component) - vs(component) * q;
                break;
            case 0x26u:
                result = vs(component) - i;
                break;
            case 0x27u:
                result = acc(component) - vs(component) * i;
                break;
            case 0x28u:
                result = vs(component) + vt(component);
                break;
            case 0x29u:
                result = acc(component) + vs(component) * vt(component);
                break;
            case 0x2Au:
                result = vs(component) * vt(component);
                break;
            case 0x2Cu:
                result = vs(component) - vt(component);
                break;
            case 0x2Du:
                result = acc(component) - vs(component) * vt(component);
                break;
            case 0x2Eu:
            {
                static constexpr uint8_t left[4] = {1u, 2u, 0u, 3u};
                static constexpr uint8_t right[4] = {2u, 0u, 1u, 3u};
                result = component == 3u
                             ? 0.0L
                             : acc(component) - vs(left[component]) * vt(right[component]);
                break;
            }
            default:
                return false;
            }
        }
        return true;
    }

    if (special <= 0x03u)
        result = vs(component) + vt(special & 3u);
    else if (special <= 0x07u)
        result = vs(component) - vt(special & 3u);
    else if (special <= 0x0Bu)
        result = acc(component) + vs(component) * vt(special & 3u);
    else if (special <= 0x0Fu)
        result = acc(component) - vs(component) * vt(special & 3u);
    else if (special >= 0x18u && special <= 0x1Bu)
        result = vs(component) * vt(special & 3u);
    else
    {
        switch (special)
        {
        case 0x1Cu:
            result = vs(component) * q;
            break;
        case 0x1Eu:
            result = vs(component) * i;
            break;
        case 0x20u:
            result = vs(component) + q;
            break;
        case 0x21u:
            result = acc(component) + vs(component) * q;
            break;
        case 0x22u:
            result = vs(component) + i;
            break;
        case 0x23u:
            result = acc(component) + vs(component) * i;
            break;
        case 0x24u:
            result = vs(component) - q;
            break;
        case 0x25u:
            result = acc(component) - vs(component) * q;
            break;
        case 0x26u:
            result = vs(component) - i;
            break;
        case 0x27u:
            result = acc(component) - vs(component) * i;
            break;
        case 0x28u:
            result = vs(component) + vt(component);
            break;
        case 0x29u:
            result = acc(component) + vs(component) * vt(component);
            break;
        case 0x2Au:
            result = vs(component) * vt(component);
            break;
        case 0x2Cu:
            result = vs(component) - vt(component);
            break;
        case 0x2Du:
            result = acc(component) - vs(component) * vt(component);
            break;
        case 0x2Eu:
        {
            static constexpr uint8_t left[4] = {1u, 2u, 0u, 3u};
            static constexpr uint8_t right[4] = {2u, 0u, 1u, 3u};
            result = component == 3u
                         ? 0.0L
                         : vs(left[component]) * vt(right[component]);
            break;
        }
        default:
            return false;
        }
    }
    return true;
}

BEN10_VU_FMAC_INLINE uint8_t Core::normalizeFmacExactResult(float &value,
                                                  long double exactResult) const
{
    const bool negative = std::signbit(exactResult);
    const long double magnitude = std::fabs(exactResult);
    const long double maximum = static_cast<long double>(std::numeric_limits<float>::max());
    const long double minimum = static_cast<long double>(std::numeric_limits<float>::min());
    uint8_t flags = negative ? 0x2u : 0u;

    uint32_t bits = negative ? 0x80000000u : 0u;
    if (magnitude == 0.0L)
    {
        flags |= 0x1u;
        std::memcpy(&value, &bits, sizeof(value));
    }
    else if (magnitude > maximum)
    {
        flags |= 0x8u;
        bits |= 0x7F7FFFFFu;
        std::memcpy(&value, &bits, sizeof(value));
    }
    else if (magnitude < minimum)
    {
        flags |= 0x5u;
        std::memcpy(&value, &bits, sizeof(value));
    }

    return flags;
}

// The two operands of lane `component`'s product, normalised, for a
// product-sum upper instruction (MADD/MSUB/OPMSUB forms).
BEN10_VU_FMAC_INLINE void Core::fmacProductOperands(uint32_t component, float &left, float &right) const
{
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t special = op >= 0x3Cu ? static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu)) : 0xFFu;
    const uint8_t fs = static_cast<uint8_t>((upper >> 11) & 0x1Fu);
    const uint8_t ft = static_cast<uint8_t>((upper >> 16) & 0x1Fu);
    static constexpr uint8_t crossLeft[4] = {1u, 2u, 0u, 3u};
    static constexpr uint8_t crossRight[4] = {2u, 0u, 1u, 3u};
    const uint8_t leftComponent = op == 0x2Eu ? crossLeft[component] : static_cast<uint8_t>(component);
    left = normalizeOperand(m_state.vf[fs][leftComponent]);
    if ((op >= 0x08u && op <= 0x0Fu) || (special >= 0x08u && special <= 0x0Fu))
    {
        right = normalizeOperand(m_state.vf[ft][(op >= 0x08u && op <= 0x0Fu ? op : special) & 3u]);
    }
    else if (op == 0x21u || op == 0x25u || special == 0x21u || special == 0x25u)
    {
        right = normalizeOperand(m_state.q);
    }
    else if (op == 0x23u || op == 0x27u || special == 0x23u || special == 0x27u)
    {
        right = normalizeOperand(m_state.i);
    }
    else if (op == 0x2Eu)
    {
        right = normalizeOperand(m_state.vf[ft][crossRight[component]]);
    }
    else
    {
        right = normalizeOperand(m_state.vf[ft][component]);
    }
}

BEN10_VU_FMAC_INLINE uint32_t Core::calculateFmacProductSticky(uint8_t dest, const float *productLeft,
                                                                      const float *productRight) const
{
    if (!ps2_vu1_fmac_detail::isProductSum(m_currentUpperInstruction))
        return 0u;

    uint32_t extraSticky = 0u;
    BEN10_VU_UNROLL_LANES
    for (uint32_t component = 0; component < 4u; ++component)
    {
        if ((dest & static_cast<uint8_t>(1u << (3u - component))) == 0u)
            continue;
        float left = 0.0f;
        float right = 0.0f;
        if (productLeft)
        {
            left = productLeft[component];
            right = productRight[component];
        }
        else
            fmacProductOperands(component, left, right);

        float product = left * right;
        uint8_t productFlags = 0u;
        // Fast path, exact (findings/21 s.10): a zero operand makes the exact
        // product a signed zero, which the float product is too; a float
        // product with exponent 2..253 is within one ulp of the exact one,
        // so that is nonzero, has its sign and is in range.
        const uint32_t productExponent = ps2_vu1_fmac_detail::exponentOf(product);
        if (left == 0.0f || right == 0.0f)
            productFlags = static_cast<uint8_t>(0x1u | (std::signbit(product) ? 0x2u : 0u));
        else if (productExponent >= 2u && productExponent <= 253u)
            productFlags = std::signbit(product) ? 0x2u : 0u;
        else
        {
            const long double exactProduct = static_cast<long double>(left) * static_cast<long double>(right);
            productFlags = normalizeFmacExactResult(product, exactProduct);
        }
        // Product-sum instructions report Z/S/U/O from the add/subtract result
        // as current flags, while every product condition accumulates into the
        // corresponding sticky flag.
        extraSticky |= productFlags & 0xFu;
    }
    return extraSticky;
}

BEN10_VU_FMAC_INLINE void Core::updateFmacFlags(const uint8_t laneFlags[4], uint8_t dest,
                                     uint32_t extraSticky)
{
    if (dest == 0u)
        return;

    uint32_t mac = 0u;
    uint32_t status = 0u;
    BEN10_VU_UNROLL_LANES
    for (uint32_t component = 0; component < 4u; ++component)
    {
        const uint8_t lane = static_cast<uint8_t>(1u << (3u - component));
        if ((dest & lane) == 0u)
            continue;

        const uint32_t flags = laneFlags[component];
        if ((flags & 0x1u) != 0u)
            mac |= lane;
        if ((flags & 0x2u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 4;
        if ((flags & 0x4u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 8;
        if ((flags & 0x8u) != 0u)
            mac |= static_cast<uint32_t>(lane) << 12;
        status |= flags;
    }

    appendFmacFlagEntry(mac, status, extraSticky);
}

// The common case of normalizeFmacResult + calculateFmacProductSticky +
// updateFmacFlags for all four lanes at once (findings/21 s.20, s.23). A
// written lane qualifies when it takes the per-lane fast paths there
// (result exponent 3..252; for a product-sum also a product exponent of at
// most 253, at most exponent + 20, and either 2 or more or a zero operand):
// its flags are its sign. With `operands` (the product operands are in
// productLeft/productRight; product-sum and plain-product words only), a
// lane whose result is a signed zero and which has a zero product operand
// qualifies too: the exact product is then a signed zero, so the exact
// result (the product, or ACC minus/plus it) is that same signed zero, and
// the exact model gives Z plus its sign. If every written lane qualifies,
// this appends the same flag entry (MAC Z and S, status Z and S, sticky Z/S
// of the products) and returns true; otherwise it changes nothing and
// returns false, and the per-lane code runs.
BEN10_VU_FMAC_INLINE bool Core::fmacFlagsFast(const float *result, uint8_t dest, bool productSum, bool operands,
                                                      const float *productLeft, const float *productRight, int elideMode,
                                                      bool zeroSum)
{
#if BEN10_VU_FMAC_SIMD
    if (dest == 0u)
        return false; // no flag entry at all: left to the general code
    const uint32_t destLanes = ps2_vu1_fmac_detail::kReverse4[dest & 0xFu];
    const __m128i exponentLow = _mm_set1_epi32(0xFF);
    const __m128 r = _mm_loadu_ps(result);
    const __m128i rBits = _mm_castps_si128(r);
    const __m128i e = _mm_and_si128(_mm_srli_epi32(rBits, 23), exponentLow);
    // 3 <= e <= 252, with one compare on the exponent bits in place
    // (findings/21 s.36): adding 3 to the exponent field sends 253-255 past
    // bit 30 into the sign, and 0-2 stay at 5 or below.
    __m128i fast = _mm_cmpgt_epi32(_mm_add_epi32(_mm_and_si128(rBits, _mm_set1_epi32(0x7F800000)), _mm_set1_epi32(3 << 23)),
                                   _mm_set1_epi32((5 << 23) | 0x7FFFFF));
    uint32_t extraSticky = 0u;
    uint32_t zeroLanes = 0u;
    if (operands)
    {
        const __m128 left = _mm_loadu_ps(productLeft);
        const __m128 right = _mm_loadu_ps(productRight);
        const __m128 zero = _mm_setzero_ps();
        const __m128 zeroOperand = _mm_or_ps(_mm_cmpeq_ps(left, zero), _mm_cmpeq_ps(right, zero));
        // the result is +0 or -0
        const __m128i resultZero = _mm_cmpeq_epi32(_mm_and_si128(rBits, _mm_set1_epi32(0x7FFFFFFF)), _mm_setzero_si128());
        const __m128i zeroResult = _mm_and_si128(resultZero, _mm_castps_si128(zeroOperand));
        if (productSum)
        {
            const __m128 product = _mm_mul_ps(left, right);
            const __m128i pe = _mm_and_si128(_mm_srli_epi32(_mm_castps_si128(product), 23), exponentLow);
            // pe <= 253 and pe <= e + 20
            const __m128i safe = _mm_and_si128(_mm_cmplt_epi32(pe, _mm_set1_epi32(254)),
                                               _mm_cmplt_epi32(pe, _mm_add_epi32(e, _mm_set1_epi32(21))));
            // the product's own flags without the exact model: a zero
            // operand, or an exponent of 2 or more (253 at most: above)
            const __m128i productFast = _mm_or_si128(_mm_castps_si128(zeroOperand), _mm_cmpgt_epi32(pe, _mm_set1_epi32(1)));
            fast = _mm_or_si128(_mm_and_si128(fast, _mm_and_si128(safe, productFast)), zeroResult);
            if ((static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(fast))) & destLanes) != destLanes)
                return false;
            if ((static_cast<uint32_t>(_mm_movemask_ps(zeroOperand)) & destLanes) != 0u)
                extraSticky |= 0x1u;
            if ((static_cast<uint32_t>(_mm_movemask_ps(product)) & destLanes) != 0u)
                extraSticky |= 0x2u;
        }
        else
        {
            fast = _mm_or_si128(fast, zeroResult);
            if ((static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(fast))) & destLanes) != destLanes)
                return false;
        }
        zeroLanes = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(zeroResult))) & destLanes;
    }
    else
    {
        if (zeroSum)
        {
            // A sum or difference of two normalised operands (no
            // denormals: normalizeOperand) is zero only when the exact
            // value is zero: a nonzero difference smaller than FLT_MIN is
            // a multiple of 2^-149 and so a denormal, never a zero, in any
            // rounding mode (no flush-to-zero on the host). Its sign is
            // the exact value's: +0 unless both operands are -0, as
            // calculateFmacExactResult computes it in the same mode. The
            // slow path gives Z and that sign, and the same result bits
            // (findings/52 s.4). Effects often add a vector to its
            // negation (a lane going to zero), which took the slow path.
            const __m128i resultZero = _mm_cmpeq_epi32(_mm_and_si128(rBits, _mm_set1_epi32(0x7FFFFFFF)), _mm_setzero_si128());
            fast = _mm_or_si128(fast, resultZero);
            zeroLanes = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(resultZero))) & destLanes;
        }
        if ((static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(fast))) & destLanes) != destLanes)
            return false;
    }

    // Every lane qualifies: the result adds no U or O flag, only Z and S
    // (its own, and the products'). In a translated block that marked this
    // instruction (m_flagElide: no flag instruction reads its MAC or status
    // before a later FMAC result replaces them), nothing is queued when Z and
    // S are already sticky: the entry would change nothing anyone sees
    // (findings/20 s.28).
    if ((elideMode < 0 ? m_flagElide : elideMode != 0) && (m_flagStickyIssued & 0x3u) == 0x3u)
        return true;

    // Each lane's flags: its sign (S), and Z for the zero lanes. MAC holds
    // Z in bits 3:0 and S in bits 7:4, x the highest of each.
    const uint32_t signLanes = static_cast<uint32_t>(_mm_movemask_ps(r)) & destLanes;
    appendFmacFlagEntry(static_cast<uint32_t>(ps2_vu1_fmac_detail::kReverse4[zeroLanes]) |
                            (static_cast<uint32_t>(ps2_vu1_fmac_detail::kReverse4[signLanes]) << 4),
                        (zeroLanes != 0u ? 0x1u : 0u) | (signLanes != 0u ? 0x2u : 0u), extraSticky);
    return true;
#else
    (void)result;
    (void)dest;
    (void)productSum;
    (void)operands;
    (void)productLeft;
    (void)productRight;
    (void)elideMode;
    return false;
#endif
}

// The product operands of a product-sum or plain-product instruction for all
// lanes, read four lanes at a time (for product-sum words what
// fmacProductOperands gives per lane).
BEN10_VU_FMAC_INLINE void Core::fmacProductOperands4(float *left, float *right) const
{
    const uint32_t upper = m_currentUpperInstruction;
    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t special = op >= 0x3Cu ? static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu)) : 0xFFu;
    const uint8_t fs = static_cast<uint8_t>((upper >> 11) & 0x1Fu);
    const uint8_t ft = static_cast<uint8_t>((upper >> 16) & 0x1Fu);
    float vs[4];
    ps2_vu1_fmac_detail::normalizeOperands4(m_state.vf[fs], vs);
    if (op == 0x2Eu || special == 0x2Eu)
    {
        // OPMSUB / OPMULA: left = vs.yzxw, right = vt.zxyw
        float vt[4];
        ps2_vu1_fmac_detail::normalizeOperands4(m_state.vf[ft], vt);
        left[0] = vs[1];
        left[1] = vs[2];
        left[2] = vs[0];
        left[3] = vs[3];
        right[0] = vt[2];
        right[1] = vt[0];
        right[2] = vt[1];
        right[3] = vt[3];
        return;
    }
    std::memcpy(left, vs, sizeof(vs));
    float broadcastValue = 0.0f;
    bool broadcastRight = true;
    const auto bcForm = [](uint32_t o)
    { return (o >= 0x08u && o <= 0x0Fu) || (o >= 0x18u && o <= 0x1Bu); };
    const auto qForm = [](uint32_t o)
    { return o == 0x1Cu || o == 0x21u || o == 0x25u; };
    const auto iForm = [](uint32_t o)
    { return o == 0x1Eu || o == 0x23u || o == 0x27u; };
    if (bcForm(op) || (special != 0xFFu && bcForm(special)))
        broadcastValue = normalizeOperand(m_state.vf[ft][(bcForm(op) ? op : special) & 3u]);
    else if (qForm(op) || (special != 0xFFu && qForm(special)))
        broadcastValue = normalizeOperand(m_state.q);
    else if (iForm(op) || (special != 0xFFu && iForm(special)))
        broadcastValue = normalizeOperand(m_state.i);
    else
        broadcastRight = false;
    if (broadcastRight)
    {
        right[0] = broadcastValue;
        right[1] = broadcastValue;
        right[2] = broadcastValue;
        right[3] = broadcastValue;
    }
    else
        ps2_vu1_fmac_detail::normalizeOperands4(m_state.vf[ft], right);
}

BEN10_VU_NOINLINE void Core::applyFmacSlow(float *result, uint8_t dest, bool productSum,
                                                   const float *left, const float *right)
{
    uint8_t laneFlags[4]{};
    normalizeFmacResult(result, dest, laneFlags, productSum ? left : nullptr, productSum ? right : nullptr);
    updateFmacFlags(laneFlags, dest, calculateFmacProductSticky(dest, productSum ? left : nullptr, productSum ? right : nullptr));
}

BEN10_VU_FMAC_INLINE void Core::applyFmacDest(float *dst, float *result, uint8_t dest, const float *opLeft,
                                                       const float *opRight, int elideMode, uint32_t word)
{
    // The product operands of a product-sum instruction, read once for the
    // fast-path check and the sticky flags (the registers do not change in
    // between; findings/21 s.17). For a plain product they are read only if
    // a lane is outside the plain range, for the zero-result case
    // (findings/21 s.23). Given by the executor (opLeft/opRight), they are
    // not read again (findings/21 s.32).
    // (filled only when read: below, or by fmacProductOperands4)
    float left[4];
    float right[4];
    const float *pl = left;
    const float *pr = right;
    const bool productSum = ps2_vu1_fmac_detail::isProductSum(word);
    if (productSum)
    {
        if (opLeft)
        {
            pl = opLeft;
            pr = opRight;
        }
        else
            fmacProductOperands4(left, right);
    }
    if (!fmacFlagsFast(result, dest, productSum, productSum, pl, pr, elideMode)) [[unlikely]]
    {
        bool done = false;
        if (ps2_vu1_fmac_detail::isPlainProduct(word))
        {
            if (opLeft)
            {
                pl = opLeft;
                pr = opRight;
            }
            else
                fmacProductOperands4(left, right);
            done = fmacFlagsFast(result, dest, false, true, pl, pr, elideMode);
        }
        else if (!productSum)
            done = fmacFlagsFast(result, dest, false, false, nullptr, nullptr, elideMode, true);
        if (!done)
            applyFmacSlow(result, dest, productSum, pl, pr);
    }
    applyDest(dst, result, dest);
}

BEN10_VU_FMAC_INLINE void Core::applyFmacDestAcc(float *result, uint8_t dest, const float *opLeft, const float *opRight,
                                                          int elideMode, uint32_t word)
{
    // (filled only when read: below, or by fmacProductOperands4)
    float left[4];
    float right[4];
    const float *pl = left;
    const float *pr = right;
    const bool productSum = ps2_vu1_fmac_detail::isProductSum(word);
    if (productSum)
    {
        if (opLeft)
        {
            pl = opLeft;
            pr = opRight;
        }
        else
            fmacProductOperands4(left, right);
    }
    if (!fmacFlagsFast(result, dest, productSum, productSum, pl, pr, elideMode)) [[unlikely]]
    {
        bool done = false;
        if (ps2_vu1_fmac_detail::isPlainProduct(word))
        {
            if (opLeft)
            {
                pl = opLeft;
                pr = opRight;
            }
            else
                fmacProductOperands4(left, right);
            done = fmacFlagsFast(result, dest, false, true, pl, pr, elideMode);
        }
        else if (!productSum)
            done = fmacFlagsFast(result, dest, false, false, nullptr, nullptr, elideMode, true);
        if (!done)
            applyFmacSlow(result, dest, productSum, pl, pr);
    }
    applyDestAcc(result, dest);
}


} // namespace ben10::vu
#endif

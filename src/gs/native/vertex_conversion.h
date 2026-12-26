// vertex_conversion.h: the GS frontend's vertices as the native renderer's shader reads them (native_frame.h).
//
// It runs for every vertex of every primitive the game draws (about 45,000 a
// VBlank in a level), on the GS front end's thread, so neighbouring fields
// are moved together: X with Y, the colour with S, T and Q, U with V. The
// values are those of the plain field by field conversion to the last bit;
// that one is the answer key in tests/runtime/test_vertex_conversion.cpp.

#pragma once

#include "native_frame.h" // same folder: the tests have no src/ include path

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <smmintrin.h>

namespace ben10::native
{
    class VertexConversion
    {
    public:
        // XYOFFSET (1/16 pixels) and the ZBUF's PSM.
        VertexConversion(uint32_t ofx, uint32_t ofy, uint32_t zpsm)
            : m_offset(_mm_setr_ps(static_cast<float>(ofx) / 16.0f, static_cast<float>(ofy) / 16.0f, 0.0f, 0.0f)),
              m_largestDepth(largestDepth(zpsm))
        {
        }

        void convert(Vertex &out, const GSVertex &in) const
        {
            static_assert(offsetof(GSVertex, y) == offsetof(GSVertex, x) + 4u);
            static_assert(offsetof(GSVertex, g) == offsetof(GSVertex, r) + 1u &&
                          offsetof(GSVertex, b) == offsetof(GSVertex, r) + 2u &&
                          offsetof(GSVertex, a) == offsetof(GSVertex, r) + 3u &&
                          offsetof(GSVertex, q) == offsetof(GSVertex, r) + 4u &&
                          offsetof(GSVertex, s) == offsetof(GSVertex, r) + 8u &&
                          offsetof(GSVertex, t) == offsetof(GSVertex, r) + 12u);
            static_assert(offsetof(GSVertex, v) == offsetof(GSVertex, u) + 2u);
            static_assert(offsetof(Vertex, y) == offsetof(Vertex, x) + 4u);
            static_assert(offsetof(Vertex, s) == offsetof(Vertex, rgba) + 4u &&
                          offsetof(Vertex, t) == offsetof(Vertex, rgba) + 8u &&
                          offsetof(Vertex, q) == offsetof(Vertex, rgba) + 12u);
            static_assert(offsetof(Vertex, v) == offsetof(Vertex, u) + 4u);
            const auto *from = reinterpret_cast<const char *>(&in);
            auto *to = reinterpret_cast<char *>(&out);

            const __m128 xy =
                _mm_loadl_pi(_mm_setzero_ps(), reinterpret_cast<const __m64 *>(from + offsetof(GSVertex, x)));
            _mm_storel_pi(reinterpret_cast<__m64 *>(to + offsetof(Vertex, x)), _mm_sub_ps(xy, m_offset));
            // Z * 2^-32: exact in a float for Z24 and Z16 (24 bits of
            // mantissa), the same unit for every depth format. `z` is one of
            // the GS's integers.
            const double z = std::clamp(in.z, 0.0, m_largestDepth);
            out.depth = static_cast<float>(static_cast<double>(static_cast<int64_t>(z)) * (1.0 / 4294967296.0));
            // R, G, B, A (one value, R in the low byte), Q, S, T become
            // RGBA, S, T, Q.
            const __m128i colour = _mm_loadu_si128(reinterpret_cast<const __m128i *>(from + offsetof(GSVertex, r)));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(to + offsetof(Vertex, rgba)),
                             _mm_shuffle_epi32(colour, _MM_SHUFFLE(1, 3, 2, 0)));
            // UV registers hold 1/16 texels (GS manual 7.1 "UV").
            int32_t uv = 0;
            std::memcpy(&uv, from + offsetof(GSVertex, u), sizeof(uv));
            const __m128 texels = _mm_cvtepi32_ps(_mm_cvtepu16_epi32(_mm_cvtsi32_si128(uv)));
            _mm_storel_pi(reinterpret_cast<__m64 *>(to + offsetof(Vertex, u)),
                          _mm_mul_ps(texels, _mm_set1_ps(1.0f / 16.0f)));
        }

    private:
        // GS manual 7.2, ZBUF PSM: Z32 0x30, Z24 0x31, Z16 0x32, Z16S 0x3A.
        static double largestDepth(uint32_t zpsm)
        {
            return (zpsm == 0x30u) ? 4294967295.0 : (zpsm == 0x31u) ? 16777215.0 : 65535.0;
        }

        __m128 m_offset; // pixels
        double m_largestDepth;
    };
}

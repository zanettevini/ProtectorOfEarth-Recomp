// test_vertex_conversion.cpp: the GS frontend's vertices as the native
// renderer's (src/gs/native/vertex_conversion.h) and the comparison of two
// draws' states (DrawKey::drawsAs, native_frame.h; findings/80).
//
// Where the expected values come from: the conversion as it was written
// first, one field at a time, from native_frame.h's description.

#include "../../src/gs/native/vertex_conversion.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>
#include <random>

namespace
{
    using ben10::native::DrawKey;
    using ben10::native::Vertex;
    using ben10::native::VertexConversion;

    Vertex fieldByField(const GSVertex &in, uint32_t ofx, uint32_t ofy, uint32_t zpsm)
    {
        const double zmax = (zpsm == 0x30u) ? 4294967295.0 : (zpsm == 0x31u) ? 16777215.0 : 65535.0;
        Vertex out;
        out.x = in.x - static_cast<float>(ofx) / 16.0f;
        out.y = in.y - static_cast<float>(ofy) / 16.0f;
        const auto z = static_cast<uint64_t>(std::clamp(in.z, 0.0, zmax));
        out.depth = static_cast<float>(static_cast<double>(z) * (1.0 / 4294967296.0));
        out.rgba = uint32_t(in.r) | (uint32_t(in.g) << 8) | (uint32_t(in.b) << 16) | (uint32_t(in.a) << 24);
        // Bits, not values: an x87 or a compiler may quieten a NaN on the way.
        std::memcpy(&out.s, &in.s, 4);
        std::memcpy(&out.t, &in.t, 4);
        std::memcpy(&out.q, &in.q, 4);
        out.u = static_cast<float>(in.u) / 16.0f;
        out.v = static_cast<float>(in.v) / 16.0f;
        return out;
    }

    TEST(VertexConversion, SameBitsAsFieldByField)
    {
        std::mt19937_64 random(80);
        const uint32_t kPsms[] = {0x30u, 0x31u, 0x32u, 0x3Au};
        // S, T, Q as they may come from the VU: any bits, and the ones that
        // conversions get wrong.
        const uint32_t kFloats[] = {0u,          0x80000000u, 1u,          0x807FFFFFu, 0x00800000u, 0x3F800000u,
                                    0x7F7FFFFFu, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u, 0xFFFFFFFFu};
        const double kDepths[] = {0.0, 1.0, 65534.0, 65535.0, 65536.0, 16777215.0, 16777216.0, 4294967295.0, 4294967296.0};
        for (int i = 0; i < 200000; ++i)
        {
            const auto pickFloat = [&]() {
                const uint64_t r = random();
                return std::bit_cast<float>((r & 1u) ? kFloats[(r >> 1) % std::size(kFloats)] : uint32_t(r >> 32));
            };
            GSVertex in;
            in.x = static_cast<float>(random() & 0xFFFFu) / 16.0f;
            in.y = static_cast<float>(random() & 0xFFFFu) / 16.0f;
            const uint64_t r = random();
            // As the frontend stores a depth: a 32-bit value through a float.
            in.z = (r & 7u) == 0u ? kDepths[(r >> 8) % std::size(kDepths)]
                                  : static_cast<double>(static_cast<float>(uint32_t(r >> 32) >> ((r >> 3) % 24u)));
            in.r = uint8_t(random());
            in.g = uint8_t(random());
            in.b = uint8_t(random());
            in.a = uint8_t(random());
            in.s = pickFloat();
            in.t = pickFloat();
            in.q = pickFloat();
            in.u = uint16_t(random());
            in.v = uint16_t(random());
            const uint32_t ofx = uint32_t(random() & 0xFFFFu), ofy = uint32_t(random() & 0xFFFFu);
            const uint32_t zpsm = kPsms[random() & 3u];
            const Vertex expected = fieldByField(in, ofx, ofy, zpsm);
            Vertex got;
            VertexConversion(ofx, ofy, zpsm).convert(got, in);
            ASSERT_EQ(std::memcmp(&expected, &got, sizeof(Vertex)), 0) << "vertex " << i;
        }
    }

    TEST(DrawKey, DrawsAsLooksAtEveryByteButTheClutSerial)
    {
        const DrawKey key;
        for (size_t at = 0; at < sizeof(DrawKey); ++at)
        {
            DrawKey other;
            reinterpret_cast<unsigned char *>(&other)[at] ^= 1u;
            const bool serial = at >= offsetof(DrawKey, clutSerial) && at < offsetof(DrawKey, clutSerial) + 4u;
            EXPECT_EQ(key.drawsAs(other), serial) << "byte " << at;
            EXPECT_EQ(other.drawsAs(key), serial) << "byte " << at;
            EXPECT_FALSE(key == other);
        }
        EXPECT_TRUE(key.drawsAs(key));
    }
}

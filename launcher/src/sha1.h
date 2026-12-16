// sha1.h: SHA-1, to check the player's disc (the executable's hash).
//
// The launcher identifies the supported release of the game (USA, 1.01) by
// the SHA-1 of its executable, SLUS_216.61, read from the player's disc
// image (decision D20). SHA-1 is enough to tell versions apart; nothing
// here is about security. Straight from FIPS 180-4.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace launcher
{

class Sha1
{
public:
    void update(const void *data, size_t size)
    {
        const auto *p = static_cast<const uint8_t *>(data);
        m_length += size;
        while (size > 0)
        {
            const size_t n = std::min(size, sizeof(m_block) - m_used);
            for (size_t i = 0; i < n; ++i)
                m_block[m_used + i] = p[i];
            m_used += n;
            p += n;
            size -= n;
            if (m_used == sizeof(m_block))
            {
                compress();
                m_used = 0;
            }
        }
    }

    // The digest as 40 lowercase hex digits.
    std::string hex()
    {
        const uint64_t bits = m_length * 8u;
        const uint8_t one = 0x80;
        update(&one, 1);
        const uint8_t zero = 0;
        while (m_used != 56)
            update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i)
            len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
        update(len, 8);
        std::string out;
        char buf[9];
        for (uint32_t h : m_h)
        {
            std::snprintf(buf, sizeof(buf), "%08x", h);
            out += buf;
        }
        return out;
    }

private:
    static uint32_t rol(uint32_t v, int s) { return (v << s) | (v >> (32 - s)); }

    void compress()
    {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(m_block[4 * i]) << 24) | (uint32_t(m_block[4 * i + 1]) << 16) |
                   (uint32_t(m_block[4 * i + 2]) << 8) | uint32_t(m_block[4 * i + 3]);
        for (int i = 16; i < 80; ++i)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = m_h[0], b = m_h[1], c = m_h[2], d = m_h[3], e = m_h[4];
        for (int i = 0; i < 80; ++i)
        {
            uint32_t f, k;
            if (i < 20)
            {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            }
            else if (i < 40)
            {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            }
            else if (i < 60)
            {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            }
            else
            {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            const uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30);
            b = a;
            a = t;
        }
        m_h[0] += a;
        m_h[1] += b;
        m_h[2] += c;
        m_h[3] += d;
        m_h[4] += e;
    }

    std::array<uint32_t, 5> m_h{0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint8_t m_block[64]{};
    size_t m_used = 0;
    uint64_t m_length = 0;
};

} // namespace launcher

// sha256.h: SHA-256 and HMAC-SHA-256, for the game logs' seals
// (log_seal.h). Straight from FIPS 180-4 and RFC 2104.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace launcher
{

class Sha256
{
public:
    using Digest = std::array<uint8_t, 32>;

    void update(const void *data, size_t size)
    {
        const auto *p = static_cast<const uint8_t *>(data);
        m_length += size;
        while (size > 0)
        {
            const size_t n = size < sizeof(m_block) - m_used ? size : sizeof(m_block) - m_used;
            for (size_t i = 0; i < n; ++i)
                m_block[m_used + i] = p[i];
            m_used += n;
            p += n;
            size -= n;
            if (m_used == sizeof(m_block))
            {
                compress(m_block);
                m_used = 0;
            }
        }
    }

    Digest finish()
    {
        const uint64_t bits = m_length * 8u;
        const uint8_t one = 0x80;
        update(&one, 1);
        const uint8_t zero = 0;
        while (m_used != 56)
            update(&zero, 1);
        uint8_t length[8];
        for (int i = 0; i < 8; ++i)
            length[i] = uint8_t(bits >> (56 - 8 * i));
        update(length, 8);
        Digest out{};
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j)
                out[size_t(i * 4 + j)] = uint8_t(m_h[i] >> (24 - 8 * j));
        return out;
    }

    static std::string hex(const Digest &d)
    {
        static const char *digits = "0123456789abcdef";
        std::string s;
        for (uint8_t b : d)
        {
            s.push_back(digits[b >> 4]);
            s.push_back(digits[b & 15]);
        }
        return s;
    }

private:
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void compress(const uint8_t *block)
    {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = uint32_t(block[i * 4]) << 24 | uint32_t(block[i * 4 + 1]) << 16 | uint32_t(block[i * 4 + 2]) << 8 |
                   uint32_t(block[i * 4 + 3]);
        for (int i = 16; i < 64; ++i)
        {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = m_h[0], b = m_h[1], c = m_h[2], d = m_h[3], e = m_h[4], f = m_h[5], g = m_h[6], h = m_h[7];
        for (int i = 0; i < 64; ++i)
        {
            const uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        m_h[0] += a;
        m_h[1] += b;
        m_h[2] += c;
        m_h[3] += d;
        m_h[4] += e;
        m_h[5] += f;
        m_h[6] += g;
        m_h[7] += h;
    }

    uint32_t m_h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t m_block[64] = {};
    size_t m_used = 0;
    uint64_t m_length = 0;
};

// HMAC-SHA-256 (RFC 2104) over data given in pieces: start with the key,
// update() with the message, finish().
class HmacSha256
{
public:
    explicit HmacSha256(const std::string &key)
    {
        uint8_t block[64] = {};
        if (key.size() > 64)
        {
            Sha256 h;
            h.update(key.data(), key.size());
            const Sha256::Digest d = h.finish();
            for (size_t i = 0; i < d.size(); ++i)
                block[i] = d[i];
        }
        else
        {
            for (size_t i = 0; i < key.size(); ++i)
                block[i] = uint8_t(key[i]);
        }
        uint8_t inner[64];
        for (int i = 0; i < 64; ++i)
        {
            inner[i] = block[i] ^ 0x36;
            m_outerKey[i] = block[i] ^ 0x5c;
        }
        m_inner.update(inner, sizeof(inner));
    }

    void update(const void *data, size_t size) { m_inner.update(data, size); }

    Sha256::Digest finish()
    {
        const Sha256::Digest innerDigest = m_inner.finish();
        Sha256 outer;
        outer.update(m_outerKey, sizeof(m_outerKey));
        outer.update(innerDigest.data(), innerDigest.size());
        return outer.finish();
    }

private:
    Sha256 m_inner;
    uint8_t m_outerKey[64];
};

} // namespace launcher

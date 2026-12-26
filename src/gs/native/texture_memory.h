// texture_memory.h: which parts of GS memory a texture is made from, and whether they changed (findings/79).
//
// WHY
//   The game sends the same textures to GS memory again and again, and also
//   uses the same pages for one texture after another. The native renderer
//   keeps decoded textures; before each use it must know whether their GS
//   memory is still what it was.
//
// WHAT IS HERE
//   Plain logic without Vulkan, tested in tests/runtime/test_texture_memory.cpp:
//     - forEachPageRun: the 8 KB pages an image covers;
//     - PageWrites: when each page last changed, so that most checks are a
//       few comparisons;
//     - hashContent: the contents of the pages that did change, as one number.
//
// FORMATS (GS manual 8, and PS2Recomp's ps2_gs_memory.h, whose addresses
// these are): GS memory is 512 pages of 8 KB. A page holds 64x32 pixels of
// 32 and 24 bits (also PSMT8H and PSMT4H*, which live in the top byte of
// 32-bit pixels), 64x64 of 16 bits, 128x64 of 8 bits, 128x128 of 4 bits.
// A buffer has BW * 64 pixels in a row of pages and starts at any of the 32
// blocks of a page; when that is not the first, each page of the image
// reaches into the next one.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ben10::native
{
    constexpr uint32_t kGsPages = 512u;
    constexpr uint32_t kGsPageBytes = 8192u;

    // Calls visit(first, count) for every run of pages that holds pixels of
    // the `w` x `h` image at (x, y) of a buffer, a run per row of pages.
    // Runs lie inside GS memory: what passes its end goes on at page 0, as
    // the writes and reads do. A page can be visited twice.
    template <typename Visit>
    void forEachPageRun(uint32_t psm, uint32_t block, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        Visit &&visit)
    {
        if (w == 0u || h == 0u)
            return;
        uint32_t pageWidth = 64u, pageHeight = 32u;
        switch (psm)
        {
        case 0x02u: case 0x0Au: case 0x32u: case 0x3Au: pageHeight = 64u; break;  // PSMCT16(S), PSMZ16(S)
        case 0x13u: pageWidth = 128u; pageHeight = 64u; break;                    // PSMT8
        case 0x14u: pageWidth = 128u; pageHeight = 128u; break;                   // PSMT4
        default: break;
        }
        const uint32_t pagesPerRow = bw * 64u / pageWidth; // 0 for PSMT8 and PSMT4 with BW 1, as in ps2_gs_memory.h
        const uint32_t firstColumn = x / pageWidth;
        uint32_t count = (x + w - 1u) / pageWidth - firstColumn + 1u + (block % 32u != 0u ? 1u : 0u);
        if (count > kGsPages)
            count = kGsPages;
        for (uint32_t row = y / pageHeight; row <= (y + h - 1u) / pageHeight; ++row)
        {
            const uint32_t first = (block / 32u + row * pagesPerRow + firstColumn) % kGsPages;
            const uint32_t beforeEnd = count < kGsPages - first ? count : kGsPages - first;
            visit(first, beforeEnd);
            if (beforeEnd != count)
                visit(0u, count - beforeEnd);
        }
    }

    // A number for each page that grows whenever its contents may have
    // changed. Something made from pages is good as long as newest() of them
    // is not above the value now() had when it was made.
    class PageWrites
    {
    public:
        void mark(uint32_t first, uint32_t count)
        {
            ++m_now;
            for (uint32_t page = first; page < first + count && page < kGsPages; ++page)
                m_pages[page] = m_now;
        }
        void markAll() { mark(0u, kGsPages); }
        uint64_t now() const { return m_now; }
        uint64_t newest(uint32_t first, uint32_t count) const
        {
            uint64_t newest = 0u;
            for (uint32_t page = first; page < first + count && page < kGsPages; ++page)
                newest = m_pages[page] > newest ? m_pages[page] : newest;
            return newest;
        }

    private:
        std::array<uint64_t, kGsPages> m_pages{};
        uint64_t m_now = 0u;
    };

    // A 64-bit hash of whole 64-byte pieces (`bytes` is rounded down to
    // them), `seed` being the hash of what came before. Eight lanes side by
    // side, so the multiplications do not wait for each other. In a lane
    // every step is a bijection of the lane's value: two buffers that differ
    // in one 8-byte word never have the same lanes. The shift brings the
    // high bits down again; without it (plain FNV-1a over words, as before)
    // two words that differ only in their top bit cancelled each other.
    inline uint64_t hashContent(const void *data, size_t bytes, uint64_t seed)
    {
        constexpr uint64_t kMultiplier = 0x9E3779B97F4A7C15ull; // 2^64 / the golden ratio, odd
        const auto step = [](uint64_t lane, uint64_t word) {
            lane = (lane ^ word) * kMultiplier;
            return lane ^ (lane >> 32);
        };
        uint64_t lanes[8];
        for (uint64_t i = 0; i < 8u; ++i)
            lanes[i] = seed + (i + 1u) * 0xD6E8FEB86659FD93ull;
        const auto *in = static_cast<const uint8_t *>(data);
        for (const uint8_t *const end = in + bytes / 64u * 64u; in != end; in += 64)
        {
            uint64_t words[8];
            std::memcpy(words, in, sizeof(words));
            lanes[0] = step(lanes[0], words[0]);
            lanes[1] = step(lanes[1], words[1]);
            lanes[2] = step(lanes[2], words[2]);
            lanes[3] = step(lanes[3], words[3]);
            lanes[4] = step(lanes[4], words[4]);
            lanes[5] = step(lanes[5], words[5]);
            lanes[6] = step(lanes[6], words[6]);
            lanes[7] = step(lanes[7], words[7]);
        }
        uint64_t hash = step(seed, bytes);
        for (const uint64_t lane : lanes)
            hash = step(hash, lane);
        return hash;
    }
}

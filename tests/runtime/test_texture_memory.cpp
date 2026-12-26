// test_texture_memory.cpp: uploads a row or a block at a time, and how the
// native renderer knows that a texture's GS memory changed (findings/79).
//
// Where the expected values come from: PS2Recomp's per-pixel functions
// (GSMem::Write* and ReadTexture, ps2_gs_memory.h), which were how every
// upload and texture read was made before patch 0126. The whole 4 MB are
// compared after every write.

#include "../../src/gs/native/texture_memory.h"

#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ps2_gs_memory.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <random>
#include <set>
#include <vector>

namespace
{
    using namespace ben10::native;

    constexpr uint32_t kVramBytes = 4u << 20;

    struct Format
    {
        uint32_t psm;
        uint32_t bits; // of a pixel in a transfer
        void (*write)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    };
    const Format kFormats[] = {
        {0x00u, 32u, GSMem::WriteCT32}, {0x01u, 24u, GSMem::WriteCT24}, {0x02u, 16u, GSMem::WriteCT16},
        {0x0Au, 16u, GSMem::WriteCT16S}, {0x13u, 8u, GSMem::WriteP8}, {0x14u, 4u, GSMem::WriteP4},
        {0x1Bu, 8u, GSMem::WriteP8H}, {0x24u, 4u, GSMem::WriteP4HL}, {0x2Cu, 4u, GSMem::WriteP4HH},
        {0x30u, 32u, GSMem::WriteZ32}, {0x31u, 24u, GSMem::WriteZ24}, {0x32u, 16u, GSMem::WriteZ16},
        {0x3Au, 16u, GSMem::WriteZ16S},
    };

    struct Image
    {
        uint32_t block, bw, x, y, w, h;
        size_t bytes(const Format &f) const { return (size_t(w) * h * f.bits + 7u) / 8u; }
    };

    // The shapes the block writers treat differently.
    const Image kImages[] = {
        {0x2000u, 4u, 0u, 0u, 256u, 128u}, // whole blocks
        {0x2005u, 4u, 0u, 0u, 128u, 64u},  // from the middle of a page
        {0x2000u, 4u, 5u, 3u, 90u, 41u},   // edges on every side (an odd first pixel)
        {0x2000u, 4u, 6u, 3u, 90u, 41u},   // the same from an even one
        {0x2000u, 1u, 0u, 0u, 256u, 160u}, // wider than its buffer: later rows of pages win
        {0x3FF3u, 2u, 0u, 0u, 128u, 128u}, // past the end of memory
        {0x2000u, 1u, 0u, 0u, 16u, 16u},   // palettes
        {0x2000u, 1u, 0u, 0u, 8u, 2u},
        {0x2000u, 4u, 0u, 0u, 2u, 1u},
    };

    uint32_t pixelOf(const std::vector<uint8_t> &data, uint32_t bits, size_t i)
    {
        if (bits == 4u)
            return (data[i / 2u] >> ((i & 1u) * 4u)) & 0x0Fu;
        uint32_t v = 0;
        for (uint32_t b = 0; b < bits / 8u; ++b)
            v |= uint32_t(data[i * (bits / 8u) + b]) << (8u * b);
        return v;
    }

    std::vector<uint8_t> randomBytes(size_t count, uint32_t seed)
    {
        std::mt19937 rng(seed);
        std::vector<uint8_t> out(count);
        for (uint8_t &b : out)
            b = uint8_t(rng());
        return out;
    }

    void writeByPixel(std::vector<uint8_t> &vram, const Format &f, const Image &i, const std::vector<uint8_t> &data)
    {
        for (uint32_t y = 0; y < i.h; ++y)
            for (uint32_t x = 0; x < i.w; ++x)
                f.write(vram.data(), i.block, i.bw, i.x + x, i.y + y, pixelOf(data, f.bits, size_t(y) * i.w + x));
    }

    GSTransferCommand upload(const Format &f, const Image &i)
    {
        GSTransferCommand t;
        t.direction = 0u;
        t.bitbltbuf.dbp = i.block;
        t.bitbltbuf.dbw = uint8_t(i.bw);
        t.bitbltbuf.dpsm = uint8_t(f.psm);
        t.trxpos.dsax = uint16_t(i.x);
        t.trxpos.dsay = uint16_t(i.y);
        t.trxreg.rrw = uint16_t(i.w);
        t.trxreg.rrh = uint16_t(i.h);
        return t;
    }

    // A backend fills the page tables of ps2_gs_memory.cpp.
    class TextureMemory : public ::testing::Test
    {
    protected:
        TextureMemory() : vram(randomBytes(kVramBytes, 1u)), backend(std::make_unique<GSCpuBackend>())
        {
            backend->Initialize(vram.data(), kVramBytes);
        }
        std::vector<uint8_t> vram;
        std::unique_ptr<GSCpuBackend> backend;
    };
}

TEST_F(TextureMemory, UploadsWriteWhatPixelsOneByOneDo)
{
    std::vector<uint8_t> expected = vram;
    for (const Format &f : kFormats)
        for (const Image &i : kImages)
        {
            SCOPED_TRACE(::testing::Message() << "psm " << f.psm << ", " << i.w << "x" << i.h << " at " << i.x << "," << i.y);
            const std::vector<uint8_t> data = randomBytes(i.bytes(f), f.psm * 100u + i.w);
            writeByPixel(expected, f, i, data);
            backend->BeginTransfer(upload(f, i));
            backend->UploadImage(data.data(), uint32_t(data.size()));
            ASSERT_TRUE(vram == expected);
        }
}

TEST_F(TextureMemory, UploadsInPiecesWriteTheSame)
{
    std::vector<uint8_t> expected = vram;
    for (const Format &f : kFormats)
        for (const Image &i : kImages)
        {
            SCOPED_TRACE(::testing::Message() << "psm " << f.psm << ", " << i.w << "x" << i.h << " at " << i.x << "," << i.y);
            const std::vector<uint8_t> data = randomBytes(i.bytes(f), f.psm * 200u + i.h);
            writeByPixel(expected, f, i, data);
            backend->BeginTransfer(upload(f, i));
            // Whole pixels of every format in each piece, rows cut anywhere.
            for (size_t done = 0; done < data.size();)
            {
                const size_t piece = std::min<size_t>(data.size() - done, 12u * (1u + done % 37u));
                backend->UploadImage(data.data() + done, uint32_t(piece));
                done += piece;
            }
            ASSERT_TRUE(vram == expected);
        }
}

TEST_F(TextureMemory, AnUploadSaysWhetherItChangedAnything)
{
    for (const Format &f : kFormats)
        for (const Image &i : kImages)
        {
            if (i.bw * 64u < i.w || (f.bits == 4u && (i.w & 1u)))
                continue; // pixels over each other: written twice, counted as a change
            SCOPED_TRACE(::testing::Message() << "psm " << f.psm << ", " << i.w << "x" << i.h << " at " << i.x << "," << i.y);
            std::vector<uint8_t> data = randomBytes(i.bytes(f), f.psm * 300u + i.w);
            const auto send = [&] {
                backend->BeginTransfer(upload(f, i));
                backend->UploadImage(data.data(), uint32_t(data.size()));
                return backend->TakeUploadChanged();
            };
            send();
            EXPECT_FALSE(send());
            data.back() ^= 0x10u; // one bit of the last pixel
            EXPECT_TRUE(send());
            data.front() ^= 0x01u; // and of the first
            EXPECT_TRUE(send());
            EXPECT_FALSE(send());
            EXPECT_FALSE(backend->TakeUploadChanged());
        }
}

TEST_F(TextureMemory, RowsReadAsTheirTexelsDo)
{
    auto cache = std::make_unique<GSMem::TexturePageCache>();
    std::vector<uint32_t> rows;
    for (uint32_t psm = 0; psm < 64u; ++psm) // the ones that are no format too
        for (const Image &i : kImages)
        {
            SCOPED_TRACE(::testing::Message() << "psm " << psm << ", " << i.w << "x" << i.h << " at " << i.x << "," << i.y);
            rows.assign(size_t(i.w) * i.h, 0xDEADBEEFu);
            GSMem::ReadRows(vram.data(), psm, i.block, i.bw, i.x, i.y, i.w, i.h, rows.data());
            bool same = true;
            for (uint32_t y = 0; y < i.h; ++y)
                for (uint32_t x = 0; x < i.w; ++x)
                    same &= rows[size_t(y) * i.w + x] ==
                            GSMem::ReadTexture(*cache, vram.data(), psm, i.block, i.bw, i.x + x, i.y + y);
            ASSERT_TRUE(same);
        }
}

TEST_F(TextureMemory, PageRunsHoldEveryPixelAndLittleElse)
{
    for (const Format &f : kFormats)
        for (const Image &i : kImages)
        {
            SCOPED_TRACE(::testing::Message() << "psm " << f.psm << ", block " << i.block << ", " << i.w << "x" << i.h);
            // The pages where a pixel's bits land: ones over a clear memory.
            std::fill(vram.begin(), vram.end(), uint8_t(0));
            writeByPixel(vram, f, i, std::vector<uint8_t>(i.bytes(f), uint8_t(0xFF)));
            std::set<uint32_t> touched, listed;
            for (uint32_t page = 0; page < kGsPages; ++page)
                if (std::any_of(vram.begin() + page * kGsPageBytes, vram.begin() + (page + 1u) * kGsPageBytes,
                                [](uint8_t b) { return b != 0u; }))
                    touched.insert(page);
            forEachPageRun(f.psm, i.block, i.bw, i.x, i.y, i.w, i.h, [&](uint32_t first, uint32_t count) {
                ASSERT_LE(first + count, kGsPages);
                for (uint32_t page = first; page < first + count; ++page)
                    listed.insert(page);
            });
            EXPECT_TRUE(std::includes(listed.begin(), listed.end(), touched.begin(), touched.end()));
            if (i.block % 32u == 0u)
            {
                EXPECT_EQ(listed, touched);
            }
        }
}

TEST(TextureMemoryRules, PageRunsOfNothing)
{
    const auto fail = [](uint32_t, uint32_t) { ADD_FAILURE(); };
    forEachPageRun(0x13u, 0u, 4u, 0u, 0u, 0u, 16u, fail);
    forEachPageRun(0x13u, 0u, 4u, 0u, 0u, 16u, 0u, fail);
}

TEST(TextureMemoryRules, PageWritesRememberTheNewest)
{
    auto writes = std::make_unique<PageWrites>();
    EXPECT_EQ(writes->newest(0u, kGsPages), 0u);
    writes->mark(10u, 3u);
    const uint64_t first = writes->now();
    EXPECT_EQ(writes->newest(12u, 1u), first);
    EXPECT_EQ(writes->newest(13u, 100u), 0u);
    writes->mark(100u, 1u);
    EXPECT_EQ(writes->newest(0u, 50u), first); // elsewhere: what was made before is still good
    EXPECT_GT(writes->newest(0u, 101u), first);
    writes->mark(510u, 100u); // cut at the end of memory
    EXPECT_EQ(writes->newest(510u, 100u), writes->now());
    writes->markAll();
    EXPECT_EQ(writes->newest(300u, 1u), writes->now());
}

TEST(TextureMemoryRules, HashSeesEveryBit)
{
    std::vector<uint8_t> data = randomBytes(1024u, 7u);
    std::set<uint64_t> hashes{hashContent(data.data(), data.size(), 1u)};
    for (size_t bit = 0; bit < data.size() * 8u; ++bit)
    {
        data[bit / 8u] ^= uint8_t(1u << (bit % 8u));
        EXPECT_TRUE(hashes.insert(hashContent(data.data(), data.size(), 1u)).second) << bit;
        data[bit / 8u] ^= uint8_t(1u << (bit % 8u));
    }
    EXPECT_TRUE(hashes.insert(hashContent(data.data(), data.size(), 2u)).second);        // another seed
    EXPECT_TRUE(hashes.insert(hashContent(data.data(), data.size() / 2u, 1u)).second);   // another length
}

TEST(TextureMemoryRules, HashSeesTopBitsThatCancelledBefore)
{
    // The alpha of two palette entries: with FNV-1a over 64-bit words, the
    // top bits of two words gave the same hash as neither.
    std::vector<uint8_t> data(2048u, uint8_t(0));
    const uint64_t before = hashContent(data.data(), data.size(), 1u);
    for (size_t first = 7u; first < 256u; first += 8u)
        for (size_t second = first + 8u; second < 256u; second += 8u)
        {
            data[first] = data[second] = 0x80u;
            EXPECT_NE(hashContent(data.data(), data.size(), 1u), before) << first << " " << second;
            data[first] = data[second] = 0u;
        }
}

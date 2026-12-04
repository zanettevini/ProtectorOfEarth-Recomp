// pgs_view.cpp: displayed-buffer reads, picture comparison and BMP writing for the paraLLEl-GS mirror and tools/pgs_compare (findings/27, findings/30).
//
// See pgs_view.h. GS memory is read with PS2Recomp's swizzle helpers
// (GSPSMCT32 / GSPSMCT16), the same the CPU GS uses, so a pixel here is the
// pixel the GS would scan out (before the CRT circuits' merge).

#include "gs/pgs_view.h"

#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ben10::pgs
{
    namespace
    {
        // One pixel of a frame buffer as RGBA; PSMCT16/16S expand 5 bits to
        // 8 by a shift (the GS's own expansion for display, with TEXA aside).
        uint32_t readPixel(const std::vector<uint8_t> &vram, uint32_t block, uint32_t fbw, uint32_t psm, uint32_t x,
                           uint32_t y)
        {
            uint32_t rgba = 0;
            if (psm == 0x00u || psm == 0x01u) // PSMCT32, PSMCT24
            {
                const uint32_t addr = GSPSMCT32::addrPSMCT32(block, fbw, x, y) & (kVramBytes - 1u);
                std::memcpy(&rgba, vram.data() + addr, 4);
                if (psm == 0x01u)
                    rgba |= 0xFF000000u;
            }
            else if (psm == 0x02u || psm == 0x0Au) // PSMCT16, PSMCT16S
            {
                const uint32_t addr = (psm == 0x02u ? GSPSMCT16::addrPSMCT16(block, fbw, x, y)
                                                    : GSPSMCT16::addrPSMCT16S(block, fbw, x, y)) &
                                      (kVramBytes - 1u);
                uint16_t c = 0;
                std::memcpy(&c, vram.data() + addr, 2);
                const uint32_t r = (c & 0x1Fu) << 3, g = ((c >> 5) & 0x1Fu) << 3, b = ((c >> 10) & 0x1Fu) << 3;
                rgba = r | (g << 8) | (b << 16) | ((c & 0x8000u) ? 0xFF000000u : 0u);
            }
            return rgba;
        }

        View readView(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t dbx, uint32_t dby, uint32_t width,
                      uint32_t height, const std::vector<uint8_t> &vram)
        {
            View view;
            view.fbp = fbp;
            view.fbw = fbw;
            view.psm = psm;
            if (fbw == 0 || width == 0 || height == 0 || vram.size() < kVramBytes)
                return view;
            view.width = width;
            view.height = height;
            const uint32_t block = fbp * 32u; // 32 blocks of 256 bytes per 8 KB page
            view.rgba.resize(size_t(width) * height);
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                    view.rgba[size_t(y) * width + x] = readPixel(vram, block, fbw, psm, x + dbx, y + dby);
            return view;
        }
    }

    View displayedBuffer(const uint64_t (&regs)[kPrivilegedRegisters], const std::vector<uint8_t> &vram)
    {
        const uint64_t pmode = regs[0];
        const bool circuit2 = (pmode & 1u) == 0 && (pmode & 2u) != 0; // EN1 off, EN2 on
        const uint64_t dispfb = regs[circuit2 ? 9 : 7];
        const uint64_t display = regs[circuit2 ? 10 : 8];
        const uint32_t fbp = uint32_t(dispfb & 0x1FFu);          // FBP, in 2048-word pages
        const uint32_t fbw = uint32_t(dispfb >> 9) & 0x3Fu;      // FBW, in 64-pixel units
        const uint32_t psm = uint32_t(dispfb >> 15) & 0x1Fu;
        const uint32_t dbx = uint32_t(dispfb >> 32) & 0x7FFu;
        const uint32_t dby = uint32_t(dispfb >> 43) & 0x7FFu;
        const uint32_t magh = uint32_t(display >> 23) & 0xFu;
        const uint32_t magv = uint32_t(display >> 27) & 0x3u;
        const uint32_t dw = uint32_t(display >> 32) & 0xFFFu;
        const uint32_t dh = uint32_t(display >> 44) & 0x7FFu;
        const uint32_t width = std::min<uint32_t>((dw + 1u) / (magh + 1u), 2048u);
        const uint32_t height = std::min<uint32_t>((dh + 1u) / (magv + 1u), 2048u);
        return readView(fbp, fbw, psm, dbx, dby, width, height, vram);
    }

    View frameBuffer(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t width, uint32_t height,
                     const std::vector<uint8_t> &vram)
    {
        return readView(fbp, fbw, psm, 0, 0, width, height, vram);
    }

    Difference compare(const View &a, const View &b)
    {
        Difference d;
        double sum[3] = {};
        const size_t count = std::min(a.rgba.size(), b.rgba.size());
        for (size_t i = 0; i < count; ++i)
        {
            int worst = 0;
            for (int c = 0; c < 3; ++c)
            {
                const int diff = std::abs(int((a.rgba[i] >> (8 * c)) & 0xFFu) - int((b.rgba[i] >> (8 * c)) & 0xFFu));
                sum[c] += diff;
                worst = std::max(worst, diff);
            }
            if (worst == 0)
                continue;
            ++d.differing;
            d.differingMore += worst > 8;
            d.worst = std::max(d.worst, worst);
            const int bucket = worst < 8 ? 0 : worst == 8 ? 1 : worst <= 16 ? 2 : worst <= 64 ? 3 : 4;
            ++d.buckets[bucket];
        }
        d.pixels = count;
        for (int c = 0; c < 3; ++c)
            d.meanPerChannel[c] = count ? sum[c] / double(count) : 0.0;
        return d;
    }

    uint32_t differentPages(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b)
    {
        uint32_t pages = 0;
        if (a.size() < kVramBytes || b.size() < kVramBytes)
            return 0;
        for (size_t page = 0; page < kVramBytes / 8192u; ++page)
            pages += std::memcmp(a.data() + page * 8192u, b.data() + page * 8192u, 8192u) != 0;
        return pages;
    }

    void writeBmp(const std::string &path, uint32_t width, uint32_t height, const std::vector<uint32_t> &rgba)
    {
        if (width == 0 || height == 0 || rgba.size() < size_t(width) * height)
            return;
        FILE *file = std::fopen(path.c_str(), "wb");
        if (!file)
            return;
        const uint32_t imageBytes = width * height * 4u;
        uint8_t header[54] = {'B', 'M'};
        auto put32 = [&](size_t at, uint32_t v) { std::memcpy(header + at, &v, 4); };
        auto put16 = [&](size_t at, uint16_t v) { std::memcpy(header + at, &v, 2); };
        put32(2, 54u + imageBytes); // file size
        put32(10, 54u);             // pixel data offset
        put32(14, 40u);             // BITMAPINFOHEADER
        put32(18, width);
        put32(22, height);          // positive: bottom-up rows
        put16(26, 1);               // planes
        put16(28, 32);              // bits per pixel
        put32(34, imageBytes);
        std::fwrite(header, 1, sizeof(header), file);
        std::vector<uint8_t> row(size_t(width) * 4u);
        for (uint32_t y = height; y-- > 0;)
        {
            for (uint32_t x = 0; x < width; ++x)
            {
                const uint32_t p = rgba[size_t(y) * width + x];
                row[x * 4 + 0] = uint8_t(p >> 16); // B
                row[x * 4 + 1] = uint8_t(p >> 8);  // G
                row[x * 4 + 2] = uint8_t(p);       // R
                row[x * 4 + 3] = 0xFF;
            }
            std::fwrite(row.data(), 1, row.size(), file);
        }
        std::fclose(file);
    }

    std::vector<uint32_t> differenceMap(const View &a, const View &b)
    {
        std::vector<uint32_t> map(std::min(a.rgba.size(), b.rgba.size()), 0xFF000000u);
        for (size_t i = 0; i < map.size(); ++i)
        {
            int worst = 0;
            for (int c = 0; c < 3; ++c)
                worst = std::max(worst, std::abs(int((a.rgba[i] >> (8 * c)) & 0xFFu) - int((b.rgba[i] >> (8 * c)) & 0xFFu)));
            if (worst == 0)
                continue;
            const uint32_t level = worst >= 64 ? 255u : 64u + uint32_t(worst) * 3u;
            map[i] = 0xFF000000u | level | (level << 8) | (level << 16);
        }
        return map;
    }
}

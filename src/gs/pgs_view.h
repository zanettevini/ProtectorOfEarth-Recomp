// pgs_view.h: reading the displayed frame buffer out of a GS memory copy, comparing two of them, writing pictures (findings/27, findings/30).
//
// WHAT IT IS FOR
//   The paraLLEl-GS mirror (pgs_mirror.cpp) and the offline comparison tool
//   (tools/pgs_compare) both compare the CPU GS's memory with paraLLEl-GS's
//   and write the pictures they compare. This header holds that shared
//   code. It knows nothing of Vulkan or paraLLEl-GS: plain C++ over 4 MB
//   copies of GS memory, read with PS2Recomp's swizzle helpers.
//
// THE PRIVILEGED REGISTERS
//   The 15 registers of the 0x12000000 block in the order of
//   pgs_device.h's kPrivilegedCount (PMODE, SMODE1, SMODE2, SRFSH, SYNCH1,
//   SYNCH2, SYNCV, DISPFB1, DISPLAY1, DISPFB2, DISPLAY2, EXTBUF, EXTDATA,
//   EXTWRITE, BGCOLOR).
//
// ALSO THE RECORDING FORMAT
//   BEN10_GS_GPU=record (pgs_mirror.cpp) writes the GS's input to a file
//   that tools/pgs_compare replays into both GS. The format is described at
//   the end of this header.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ben10::pgs
{
    constexpr size_t kVramBytes = 4u * 1024u * 1024u;
    constexpr size_t kPrivilegedRegisters = 15;

    // The displayed frame buffer of the first enabled CRT circuit (DISPFB,
    // DISPLAY), read from a copy of GS memory as RGBA (alpha 0xFF when the
    // format has none).
    struct View
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t psm = 0;
        uint32_t fbp = 0;
        uint32_t fbw = 0;
        std::vector<uint32_t> rgba;
    };

    View displayedBuffer(const uint64_t (&regs)[kPrivilegedRegisters], const std::vector<uint8_t> &vram);

    // A frame buffer by its own FBP, FBW and format, `width` x `height`
    // pixels from (0, 0); for frames that are not displayed.
    View frameBuffer(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t width, uint32_t height,
                     const std::vector<uint8_t> &vram);

    // How two pictures of the same size differ.
    struct Difference
    {
        double meanPerChannel[3] = {};  // mean absolute difference of R, G, B
        uint64_t pixels = 0;            // pixels compared
        uint64_t differing = 0;         // pixels with any channel different
        uint64_t differingMore = 0;     // pixels with a channel off by more than 8
        int worst = 0;                  // largest channel difference
        // Histogram of the largest channel difference per pixel: [0] = 1-7,
        // [1] = 8 (one 5-bit step), [2] = 9-16, [3] = 17-64, [4] = 65-255.
        uint64_t buckets[5] = {};
    };

    Difference compare(const View &a, const View &b);

    // GS memory by 8 KB page: how many pages differ.
    uint32_t differentPages(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b);

    // 32-bit uncompressed BMP; alpha forced opaque.
    void writeBmp(const std::string &path, uint32_t width, uint32_t height, const std::vector<uint32_t> &rgba);

    // A picture of where two views differ: black where equal, grey levels
    // by the largest channel difference elsewhere (1 -> dark, 255 -> white,
    // any difference at least 64 bright).
    std::vector<uint32_t> differenceMap(const View &a, const View &b);

    // --- Recording format (BEN10_GS_GPU=record, read by tools/pgs_compare) ---
    //
    // A file of records, little-endian, after the 8-byte magic "B10GSRC1":
    //   u8 kind
    //   kind 1 (GIF):    u32 size, then `size` bytes: one GIF packet as the
    //                    CPU GS received it (whole quadwords, GIFtag first)
    //   kind 2 (VBlank): u64 number (counted from 1), u32 field (CSR.FIELD),
    //                    15 x u64 privileged registers, u8 hasVram, and when
    //                    hasVram is 1, 4 MB: the CPU GS's memory at that
    //                    VBlank, taken at the same packet as the stream (the
    //                    game's own picture, to check the replay against)
    // The file holds the game's frames and textures: it is game data, kept
    // out of the repository (AGENTS.md s.2).
    constexpr char kRecordMagic[8] = {'B', '1', '0', 'G', 'S', 'R', 'C', '1'};
    constexpr uint8_t kRecordGif = 1;
    constexpr uint8_t kRecordVBlank = 2;
}

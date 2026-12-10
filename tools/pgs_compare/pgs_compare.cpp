// pgs_compare.cpp: replays a recording of the GS's input into the CPU GS and paraLLEl-GS and compares them (findings/30).
//
// WHAT IT IS FOR
//   The mirror (src/gs/pgs_mirror.cpp) compares the two GS while the game
//   runs, but on a machine without a GPU (Mesa's lavapipe) the game and
//   paraLLEl-GS together run out of memory before the 3D levels. A
//   recording (BEN10_GS_GPU=record, format in src/gs/pgs_view.h) holds
//   every GIF packet the CPU GS received and every VBlank's privileged
//   registers; this tool replays it without the game:
//     - into a fresh CPU GS (PS2Recomp's GS with its synchronous
//       GSCpuBackend), and checks it against the GS memory the game's own
//       CPU GS had at the recorded VBlanks (the replay is complete when
//       they match);
//     - into paraLLEl-GS (src/gs/pgs_device.h), and compares its memory and
//       displayed buffer with the CPU GS's.
//
//   ben10_pgs_compare FILE [options]
//     --every N      also compare every N VBlanks (default: only where the
//                    recording has the game's memory)
//     --from V       compare only from VBlank V on (default 1)
//     --to V         stop after VBlank V
//     --dump DIR     write BMPs at each comparison: the CPU and GPU
//                    displayed buffers and a map of where they differ
//     --cpu-only     no paraLLEl-GS: only check the replay against the game
//     --draws V      in the packets between VBlank V-1 and V, compare all of
//                    GS memory (32-bit words) after every packet and print
//                    the packets that change how many words differ, with
//                    their GIFtags and primitives (findings/30 s.8); with
//                    --window, V must fall inside a window
//     --gpu-from V   start paraLLEl-GS only at VBlank V, seeded with the CPU
//                    GS's memory and the GS registers of the stream so far
//                    (it is not fed what came before)
//     --restart N    with --gpu-from: start paraLLEl-GS again, seeded the same
//                    way, every N VBlanks. Each comparison then shows what
//                    the two GS draw differently from the same start, and
//                    paraLLEl-GS's memory stays bounded (on lavapipe it
//                    grows past 6 GB over a long replay; findings/30 s.7)
//     --tex-rules L  CPU GS texture rules, as BEN10_GS_TEX_RULES (none,
//                    sixteenths, mipmaps, all; src/gs/gs_texture_rules.cpp);
//                    default all, the game's default since findings/30 s.9
//     --ssaa N       paraLLEl-GS super-samples N times per pixel (1, 2, 4,
//                    8, 16; BEN10_GS_SSAA, findings/32). GS memory still
//                    holds one sample per pixel, so comparisons still work
//     --hires        with --ssaa 4 or more: twice the resolution in the
//                    scanout (BEN10_GS_HIRES); with --dump, each comparison
//                    also writes the scanout picture (_scanout.bmp)
//     --census       count the GS features each primitive uses (types,
//                    textures, blending, tests, render targets read as
//                    textures; gs_census.h, findings/33); with --cpu-only
//                    it is a quick replay through the CPU GS
//     --pixel X,Y    with --passes: only primitives whose bounding box
//                    holds that pixel
//     --passes V     with --census: list the passes (runs of primitives with
//                    the same buffers and state) between VBlank V-1 and V
//     --native       also replay into the native renderer (decision D19,
//                    src/gs/native) and, at each --every VBlank, compare
//                    its frame buffer with the CPU GS's at the same point of
//                    the frame: just before the first draw into frame
//                    buffer --native-trigger (default 0x173, the game's
//                    copy of the 3D, findings/33 s.4), frame buffer
//                    --native-page (default 0x50, the 3D), 640x448
//     --native-scale S  the native renderer's scale (default 1; the
//                    comparison samples each PS2 pixel's centre); SxSY
//                    for one scale across and another down (1920x1080 is
//                    3x2.4107)
//     --native-sharp one CRT circuit shown, not the PMODE merge; the
//                    presented picture is then compared with the CPU GS's
//                    display buffer at each --every VBlank
//     --native-full-colour  16-bit buffers keep full colour (no dithering)
//     --native-ssaa N  super-sampling (drawn at scale x N, N x N samples
//                    averaged per presented pixel)
//     --ssaa-textures  with --ssaa: render textures keep their samples
//                    (BEN10_GS_SSAA_TEXTURES)
//     --window N     with --every E: paraLLEl-GS runs only for the N VBlanks
//                    before each compared VBlank (multiples of E, from
//                    --from on): started and seeded N VBlanks before, closed
//                    after the comparison
//
// SEEDING (--gpu-from)
//   GS memory goes in as 16 host-to-local transfers of 64 x 1024 PSMCT32
//   pixels at DBW 1 (32 pages each), every pixel holding the 32-bit word
//   the CPU GS has at that pixel's address, so the 4 MB arrive byte for
//   byte. The registers are the last value the stream wrote to each GS
//   register (A+D, PACKED PRIM / TEX0 / CLAMP, REGLIST, GIFtag PRIM),
//   written again by A+D, except those that start something (vertex kicks,
//   TRXDIR, HWREG, SIGNAL, FINISH, LABEL, TEXFLUSH); TEX0 last, so the CLUT
//   of the last texture is loaded again. Not carried over: the CLUT buffer
//   of earlier textures and a vertex queue in progress.
//
// The recording is game data (its frames and textures): keep it out of the
// repository (AGENTS.md s.2). Built only with BEN10_PARALLEL_GS=ON, target
// ben10_pgs_compare (not part of "build all").

#include "gs/pgs_device.h"
#include "gs_census.h"
#if defined(BEN10_HAS_NATIVE_RENDERER)
#include "gs/native/native_recorder.h"
#include "gs/native/native_renderer.h"
#endif
#include "gs/pgs_view.h"

#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gs_psmct32.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace
{
    using namespace ben10;

    // --native: the CPU GS's side of the comparison. Forwards everything to
    // the CPU rasteriser and, when armed, copies GS memory just before the
    // first draw into frame buffer page `trigger` (the same point the
    // native recorder's Snapshot command marks).
    class SnapshotCpuBackend final : public GSRasterBackend
    {
    public:
        SnapshotCpuBackend() : m_cpu(std::make_unique<GSCpuBackend>()) {}
        void arm(uint32_t trigger)
        {
            m_trigger = trigger;
            m_armed = true;
        }
        bool take(std::vector<uint8_t> &out)
        {
            if (!m_ready)
                return false;
            out.swap(m_copy);
            m_ready = false;
            return true;
        }

        void Initialize(uint8_t *vram, uint32_t vramSize) override
        {
            m_vram = vram;
            m_vramSize = vramSize;
            m_cpu->Initialize(vram, vramSize);
        }
        void Reset() override { m_cpu->Reset(); }
        void Submit(const GSPrimitiveBatch &batch) override
        {
            if (m_armed && batch.state.context.frame.fbp == m_trigger)
            {
                m_cpu->Flush();
                m_copy.assign(m_vram, m_vram + m_vramSize);
                m_armed = false;
                m_ready = true;
            }
            m_cpu->Submit(batch);
        }
        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override { m_cpu->LoadClut(tex0, texclut); }
        void BeginTransfer(const GSTransferCommand &command) override { m_cpu->BeginTransfer(command); }
        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override { m_cpu->UploadImage(data, sizeBytes); }
        void Flush() override { m_cpu->Flush(); }
        void TextureFlush() override { m_cpu->TextureFlush(); }
        void Sync(GSSyncReason reason) override { m_cpu->Sync(reason); }
        PresentationFrame Present(const GSPresentationRequest &request) override { return m_cpu->Present(request); }
        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override
        {
            return m_cpu->ClearFramebuffer(context, rgba);
        }
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            return m_cpu->ConsumeLocalToHostBytes(dst, maxBytes);
        }
        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            return m_cpu->ReadVram(psm, base, bw, x, y);
        }
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            m_cpu->WriteVram(psm, base, bw, x, y, value);
        }
        void SnapshotVram(std::vector<uint8_t> &out) const override { m_cpu->SnapshotVram(out); }
        GSTransferSnapshot GetTransferSnapshot() const override { return m_cpu->GetTransferSnapshot(); }

    private:
        std::unique_ptr<GSCpuBackend> m_cpu;
        uint8_t *m_vram = nullptr;
        uint32_t m_vramSize = 0;
        uint32_t m_trigger = 0;
        bool m_armed = false;
        bool m_ready = false;
        std::vector<uint8_t> m_copy;
    };

    struct Options
    {
        std::string file;
        uint64_t every = 0;
        uint64_t from = 1;
        uint64_t to = UINT64_MAX;
        std::string dumpDir;
        bool cpuOnly = false;
        uint64_t drawsAt = 0;
        uint64_t gpuFrom = 0;
        uint64_t restartEvery = 0;
        uint64_t window = 0;
        std::string texRules;
        uint64_t ssaa = 1;
        bool hires = false;
        bool ssaaTextures = false;
        bool census = false;
        uint64_t passesAt = 0;
        int pixelX = -1;
        int pixelY = -1;
        bool native = false;
        uint64_t nativeTrigger = 0x173;
        uint64_t nativePage = 0x50;
        std::string nativeScale = "1";
        bool nativeSharp = false;
        bool nativeFullColour = false;
        uint64_t nativeSsaa = 1;
    };

    bool parse(int argc, char **argv, Options &o)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::string a = argv[i];
            auto next = [&](uint64_t &v) {
                if (i + 1 >= argc)
                    return false;
                v = std::strtoull(argv[++i], nullptr, 10);
                return true;
            };
            if (a == "--every" && next(o.every))
                continue;
            if (a == "--from" && next(o.from))
                continue;
            if (a == "--to" && next(o.to))
                continue;
            if (a == "--draws" && next(o.drawsAt))
                continue;
            if (a == "--gpu-from" && next(o.gpuFrom))
                continue;
            if (a == "--restart" && next(o.restartEvery))
                continue;
            if (a == "--window" && next(o.window))
                continue;
            if (a == "--ssaa" && next(o.ssaa))
                continue;
            if (a == "--pixel" && i + 1 < argc)
            {
                if (std::sscanf(argv[++i], "%d,%d", &o.pixelX, &o.pixelY) != 2)
                    return false;
                continue;
            }
            if (a == "--passes" && next(o.passesAt))
            {
                o.census = true;
                continue;
            }
            if (a == "--native")
            {
                o.native = true;
                continue;
            }
            if (a == "--native-trigger" && i + 1 < argc)
            {
                o.nativeTrigger = std::strtoull(argv[++i], nullptr, 0);
                continue;
            }
            if (a == "--native-page" && i + 1 < argc)
            {
                o.nativePage = std::strtoull(argv[++i], nullptr, 0);
                continue;
            }
            if (a == "--native-sharp")
            {
                o.nativeSharp = true;
                continue;
            }
            if (a == "--native-ssaa" && next(o.nativeSsaa))
                continue;
            if (a == "--native-full-colour")
            {
                o.nativeFullColour = true;
                continue;
            }
            if (a == "--native-scale" && i + 1 < argc)
            {
                o.nativeScale = argv[++i];
                continue;
            }
            if (a == "--census")
            {
                o.census = true;
                continue;
            }
            if (a == "--ssaa-textures")
            {
                o.ssaaTextures = true;
                continue;
            }
            if (a == "--hires")
            {
                o.hires = true;
                continue;
            }
            if (a == "--tex-rules" && i + 1 < argc)
            {
                o.texRules = argv[++i];
                continue;
            }
            if (a == "--dump" && i + 1 < argc)
            {
                o.dumpDir = argv[++i];
                continue;
            }
            if (a == "--cpu-only")
            {
                o.cpuOnly = true;
                continue;
            }
            if (a.rfind("--", 0) == 0 || !o.file.empty())
                return false;
            o.file = a;
        }
        return !o.file.empty();
    }

    // Reads the recording record by record.
    class Reader
    {
    public:
        explicit Reader(FILE *file) : m_file(file) {}

        bool magic()
        {
            char magic[8] = {};
            return std::fread(magic, 1, 8, m_file) == 8 && std::memcmp(magic, pgs::kRecordMagic, 8) == 0;
        }

        // Next record: kind, and its fields. False at the end of the file
        // (a run stopped mid-record ends at its last whole record).
        bool next(uint8_t &kind, std::vector<uint8_t> &gif, uint64_t &number, uint32_t &field,
                  uint64_t (&regs)[pgs::kPrivilegedRegisters], std::vector<uint8_t> &vram, bool &hasVram)
        {
            if (std::fread(&kind, 1, 1, m_file) != 1)
                return false;
            if (kind == pgs::kRecordGif)
            {
                uint32_t size = 0;
                if (std::fread(&size, 4, 1, m_file) != 1 || size > (64u << 20))
                    return false;
                gif.resize(size);
                return std::fread(gif.data(), 1, size, m_file) == size;
            }
            if (kind != pgs::kRecordVBlank)
                return false;
            uint8_t has = 0;
            if (std::fread(&number, 8, 1, m_file) != 1 || std::fread(&field, 4, 1, m_file) != 1 ||
                std::fread(regs, 8, pgs::kPrivilegedRegisters, m_file) != pgs::kPrivilegedRegisters ||
                std::fread(&has, 1, 1, m_file) != 1)
                return false;
            hasVram = has != 0;
            if (hasVram)
            {
                vram.resize(pgs::kVramBytes);
                return std::fread(vram.data(), 1, pgs::kVramBytes, m_file) == pgs::kVramBytes;
            }
            return true;
        }

    private:
        FILE *m_file;
    };

    // The last value the stream wrote to each GS register (0x00-0x7F), for
    // seeding a fresh paraLLEl-GS (see SEEDING above).
    class RegisterTracker
    {
    public:
        void packet(const std::vector<uint8_t> &data)
        {
            size_t offset = 0;
            while (offset + 16 <= data.size())
            {
                uint64_t lo = 0, hi = 0;
                std::memcpy(&lo, data.data() + offset, 8);
                std::memcpy(&hi, data.data() + offset + 8, 8);
                offset += 16;
                const uint32_t nloop = uint32_t(lo & 0x7FFFu);
                const bool pre = ((lo >> 46) & 1u) != 0;
                const uint32_t flg = uint32_t(lo >> 58) & 3u;
                uint32_t nreg = uint32_t(lo >> 60) & 0xFu;
                if (nreg == 0)
                    nreg = 16;
                if (pre && flg != 2)
                    set(0x00, (lo >> 47) & 0x7FFu); // GIFtag PRIM
                if (flg == 0) // PACKED
                {
                    for (uint32_t loop = 0; loop < nloop; ++loop)
                        for (uint32_t r = 0; r < nreg && offset + 16 <= data.size(); ++r, offset += 16)
                        {
                            uint64_t dlo = 0, dhi = 0;
                            std::memcpy(&dlo, data.data() + offset, 8);
                            std::memcpy(&dhi, data.data() + offset + 8, 8);
                            const uint32_t desc = uint32_t(hi >> (4 * r)) & 0xFu;
                            if (desc == 0x0)
                                set(0x00, dlo & 0x7FFu);           // PRIM
                            else if (desc >= 0x6 && desc <= 0x9)
                                set(uint8_t(desc), dlo);           // TEX0_1/2, CLAMP_1/2
                            else if (desc == 0xE)
                                set(uint8_t(dhi & 0x7Fu), dlo);    // A+D
                        }
                }
                else if (flg == 1) // REGLIST: 64-bit register values
                {
                    const uint64_t count = uint64_t(nloop) * nreg;
                    for (uint64_t k = 0; k < count && offset + 8 <= data.size(); ++k, offset += 8)
                    {
                        uint64_t v = 0;
                        std::memcpy(&v, data.data() + offset, 8);
                        const uint32_t desc = uint32_t(hi >> (4 * (k % nreg))) & 0xFu;
                        if (desc <= 0xD)
                            set(uint8_t(desc), v);
                    }
                    if (count & 1u)
                        offset += 8; // padded to a quadword
                }
                else // IMAGE
                {
                    offset += size_t(nloop) * 16u;
                }
            }
        }

        // A+D writes that bring a fresh GS to the tracked state.
        std::vector<uint8_t> seedPacket() const
        {
            std::vector<std::pair<uint8_t, uint64_t>> writes;
            for (int addr = 0; addr < 0x80; ++addr)
            {
                if (!m_known[addr] || skipped(uint8_t(addr)) || addr == 0x00 || addr == 0x06 || addr == 0x07)
                    continue;
                writes.emplace_back(uint8_t(addr), m_values[addr]);
            }
            for (uint8_t addr : {uint8_t(0x06), uint8_t(0x07), uint8_t(0x00)}) // TEX0_1, TEX0_2, PRIM last
                if (m_known[addr])
                    writes.emplace_back(addr, m_values[addr]);
            return adPacket(writes);
        }

        static std::vector<uint8_t> adPacket(const std::vector<std::pair<uint8_t, uint64_t>> &writes)
        {
            std::vector<uint8_t> out((writes.size() + 1) * 16, 0);
            const uint64_t tagLo = uint64_t(writes.size()) | (1ull << 15) | (0ull << 58) | (1ull << 60); // EOP, PACKED, NREG 1
            const uint64_t tagHi = 0xE;                                                               // A+D
            std::memcpy(out.data(), &tagLo, 8);
            std::memcpy(out.data() + 8, &tagHi, 8);
            for (size_t i = 0; i < writes.size(); ++i)
            {
                const uint64_t addr = writes[i].first;
                std::memcpy(out.data() + 16 * (i + 1), &writes[i].second, 8);
                std::memcpy(out.data() + 16 * (i + 1) + 8, &addr, 8);
            }
            return out;
        }

    private:
        void set(uint8_t addr, uint64_t value)
        {
            m_values[addr & 0x7F] = value;
            m_known[addr & 0x7F] = true;
        }

        // Registers whose write starts something rather than setting state.
        static bool skipped(uint8_t addr)
        {
            switch (addr)
            {
            case 0x04: case 0x05: case 0x0C: case 0x0D: // XYZF2, XYZ2, XYZF3, XYZ3: vertex kicks
            case 0x53: case 0x54:                       // TRXDIR, HWREG
            case 0x60: case 0x61: case 0x62:            // SIGNAL, FINISH, LABEL
            case 0x3F:                                  // TEXFLUSH
                return true;
            default:
                return false;
            }
        }

        uint64_t m_values[0x80] = {};
        bool m_known[0x80] = {};
    };

    // GS memory into a fresh paraLLEl-GS, byte for byte (see SEEDING).
    void seedVram(pgs::Device &device, const std::vector<uint8_t> &vram)
    {
        constexpr uint32_t kWidth = 64, kRows = 1024; // 32 pages of 64 x 32 PSMCT32 pixels at DBW 1
        for (uint32_t part = 0; part < 16; ++part)
        {
            const uint32_t dbp = part * 32u * 32u; // in 256-byte blocks
            const std::vector<std::pair<uint8_t, uint64_t>> setup = {
                {0x50, (uint64_t(dbp) << 32) | (1ull << 48) | (0ull << 56)}, // BITBLTBUF: DBP, DBW 1, DPSM PSMCT32
                {0x51, 0},                                                   // TRXPOS
                {0x52, uint64_t(kWidth) | (uint64_t(kRows) << 32)},          // TRXREG
                {0x53, 0},                                                   // TRXDIR: host to local
            };
            const std::vector<uint8_t> ad = RegisterTracker::adPacket(setup);
            device.gif(ad.data(), ad.size());
            const uint32_t words = kWidth * kRows;
            std::vector<uint8_t> image(16 + size_t(words) * 4, 0);
            const uint64_t tagLo = uint64_t(words / 4) | (1ull << 15) | (2ull << 58); // NLOOP qwords, EOP, IMAGE
            std::memcpy(image.data(), &tagLo, 8);
            for (uint32_t y = 0; y < kRows; ++y)
                for (uint32_t x = 0; x < kWidth; ++x)
                {
                    const uint32_t addr = GSPSMCT32::addrPSMCT32(dbp, 1, x, y) & uint32_t(pgs::kVramBytes - 1);
                    std::memcpy(image.data() + 16 + (size_t(y) * kWidth + x) * 4, vram.data() + addr, 4);
                }
            device.gif(image.data(), image.size());
        }
    }

    void printDifference(const char *what, const pgs::View &a, const pgs::Difference &d)
    {
        const double n = d.pixels ? double(d.pixels) : 1.0;
        std::printf("  %s: FBP %u FBW %u PSM 0x%X %ux%u: differing %.3f%% (more than 8: %.3f%%), worst %d, mean "
                    "R %.3f G %.3f B %.3f; by largest step 1-7 %" PRIu64 ", 8 %" PRIu64 ", 9-16 %" PRIu64
                    ", 17-64 %" PRIu64 ", 65+ %" PRIu64 "\n",
                    what, a.fbp, a.fbw, a.psm, a.width, a.height, 100.0 * double(d.differing) / n,
                    100.0 * double(d.differingMore) / n, d.worst, d.meanPerChannel[0], d.meanPerChannel[1],
                    d.meanPerChannel[2], d.buckets[0], d.buckets[1], d.buckets[2], d.buckets[3], d.buckets[4]);
    }

    // One GIFtag's primitives, briefly: for --draws.
    void describePacket(const std::vector<uint8_t> &packet)
    {
        size_t offset = 0;
        int tags = 0;
        while (offset + 16 <= packet.size() && tags < 4)
        {
            uint64_t lo = 0, hi = 0;
            std::memcpy(&lo, packet.data() + offset, 8);
            std::memcpy(&hi, packet.data() + offset + 8, 8);
            const uint32_t nloop = uint32_t(lo & 0x7FFFu);
            const uint32_t pre = uint32_t(lo >> 46) & 1u;
            const uint32_t prim = uint32_t(lo >> 47) & 0x7FFu;
            const uint32_t flg = uint32_t(lo >> 58) & 3u;
            uint32_t nreg = uint32_t(lo >> 60) & 0xFu;
            if (nreg == 0)
                nreg = 16;
            std::printf("    GIFtag NLOOP %u FLG %u NREG %u%s", nloop, flg, nreg, pre ? "" : "\n");
            if (pre)
                std::printf(" PRIM 0x%03X (type %u IIP %u TME %u FGE %u ABE %u FST %u CTXT %u)\n", prim, prim & 7u,
                            (prim >> 3) & 1u, (prim >> 4) & 1u, (prim >> 5) & 1u, (prim >> 6) & 1u, (prim >> 8) & 1u,
                            (prim >> 9) & 1u);
            offset += 16;
            uint64_t bytes = 0;
            if (flg == 0)
                bytes = uint64_t(nloop) * nreg * 16u;
            else if (flg == 1)
                bytes = ((uint64_t(nloop) * nreg + 1u) / 2u) * 16u;
            else
                bytes = uint64_t(nloop) * 16u;
            offset += size_t(bytes);
            ++tags;
        }
    }
}

int main(int argc, char **argv)
{
    Options o;
#if !defined(BEN10_HAS_NATIVE_RENDERER)
    for (int i = 1; i < argc; ++i)
        if (std::strncmp(argv[i], "--native", 8) == 0)
        {
            std::fprintf(stderr, "--native: the native renderer is not built (Python 3 was not found at configure)\n");
            return 2;
        }
#endif
    if (!parse(argc, argv, o))
    {
        std::fprintf(stderr, "usage: ben10_pgs_compare FILE [--every N] [--from V] [--to V] [--dump DIR] "
                             "[--cpu-only] [--draws V] [--gpu-from V] [--restart N] [--window N] [--tex-rules L] "
                             "[--ssaa N] [--ssaa-textures] [--hires] [--census]\n");
        return 2;
    }
    FILE *file = std::fopen(o.file.c_str(), "rb");
    if (!file)
    {
        std::fprintf(stderr, "cannot open %s\n", o.file.c_str());
        return 1;
    }
    Reader reader(file);
    if (!reader.magic())
    {
        std::fprintf(stderr, "%s is not a GS input recording (pgs_view.h)\n", o.file.c_str());
        return 1;
    }

    if (o.texRules.empty())
        o.texRules = "all"; // as the game (src/gs/gs_texture_rules.cpp)
    {
        GSCpuBackend::TextureRules rules;
        const bool all = o.texRules.find("all") != std::string::npos;
        rules.sixteenths = all || o.texRules.find("sixteenths") != std::string::npos;
        rules.mipmaps = all || o.texRules.find("mipmaps") != std::string::npos;
        GSCpuBackend::SetTextureRules(rules);
        std::printf("CPU GS texture rules: sixteenths %s, mipmaps %s\n", rules.sixteenths ? "on" : "off",
                    rules.mipmaps ? "on" : "off");
    }

    // The CPU GS: PS2Recomp's GS with its default, synchronous backend.
    std::vector<uint8_t> cpuVram(pgs::kVramBytes, 0u);
    GS cpu;
    cpu.init(cpuVram.data(), static_cast<uint32_t>(cpuVram.size()), nullptr);
#if defined(BEN10_HAS_NATIVE_RENDERER)
    // --native: the native renderer (D19) beside the CPU GS, with its own
    // GS frontend fed the same packets.
    SnapshotCpuBackend *cpuSnapshots = nullptr;
    std::vector<uint8_t> nativeVram;
    std::unique_ptr<GS> nativeGs;
    native::Recorder *recorder = nullptr;
    std::unique_ptr<native::Renderer> renderer;
    native::Frame nativeFrame;
    if (o.native)
    {
        if (o.census)
        {
            std::fprintf(stderr, "--native and --census cannot be used together\n");
            return 2;
        }
        auto snap = std::make_unique<SnapshotCpuBackend>();
        cpuSnapshots = snap.get();
        cpu.setRasterBackend(std::move(snap));
        native::RendererOptions options;
        // "S" or "SxSY" (one scale across, another down, findings/43).
        options.scale = std::strtof(o.nativeScale.c_str(), nullptr);
        if (const size_t cross = o.nativeScale.find('x'); cross != std::string::npos)
            options.scaleY = std::strtof(o.nativeScale.c_str() + cross + 1, nullptr);
        options.mergeCircuits = !o.nativeSharp;
        options.superSampling = static_cast<uint32_t>(o.nativeSsaa);
        options.sixteenBitBuffers = !o.nativeFullColour;
        std::string error;
        renderer = native::Renderer::create(options, error);
        if (!renderer)
        {
            std::fprintf(stderr, "native renderer: %s\n", error.c_str());
            return 1;
        }
        std::printf("native renderer: %s\n", renderer->description().c_str());
        nativeVram.assign(pgs::kVramBytes, 0u);
        nativeGs = std::make_unique<GS>();
        nativeGs->init(nativeVram.data(), static_cast<uint32_t>(nativeVram.size()), nullptr);
        auto rec = std::make_unique<native::Recorder>();
        recorder = rec.get();
        nativeGs->setRasterBackend(std::move(rec));
    }
    std::vector<uint8_t> cpuSnapshot;
    bool nativeArmed = false;
    uint64_t nativeArmedAt = 0;
#endif

    census::CensusBackend *censusBackend = nullptr;
    if (o.census)
    {
        auto backend = std::make_unique<census::CensusBackend>();
        censusBackend = backend.get();
        censusBackend->setTracePixel(o.pixelX, o.pixelY);
        cpu.setRasterBackend(std::move(backend));
    }

    std::unique_ptr<pgs::Device> gpu;
    RegisterTracker tracker;
    // (Re)creates paraLLEl-GS; with a CPU GS memory to seed from, seeds it.
    auto startGpu = [&](bool seed) -> bool
    {
        gpu.reset();
        std::string error;
        pgs::Options quality;
        quality.superSampling = static_cast<uint32_t>(o.ssaa);
        quality.highResolution = o.hires;
        quality.superSampledTextures = o.ssaaTextures;
        gpu = pgs::Device::create(error, quality);
        if (!gpu)
        {
            std::fprintf(stderr, "paraLLEl-GS: %s\n", error.c_str());
            return false;
        }
        if (seed)
        {
            (void)cpu.ReadVram(0, 0, 1, 0, 0);
            seedVram(*gpu, cpuVram);
            const std::vector<uint8_t> regsPacket = tracker.seedPacket();
            gpu->gif(regsPacket.data(), regsPacket.size());
        }
        return true;
    };
    if (!o.cpuOnly && o.gpuFrom == 0 && o.window == 0)
    {
        if (!startGpu(false))
            return 1;
        std::printf("paraLLEl-GS on %s\n", gpu->description().c_str());
    }
    if (!o.dumpDir.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(o.dumpDir, ec);
    }

    uint8_t kind = 0;
    std::vector<uint8_t> gif;
    std::vector<uint8_t> gameVram;
    std::vector<uint8_t> gpuVram;
    uint64_t number = 0;
    uint32_t field = 0;
    uint64_t regs[pgs::kPrivilegedRegisters] = {};
    uint64_t lastRegs[pgs::kPrivilegedRegisters] = {};
    bool hasVram = false;
    uint64_t packets = 0;
    uint64_t lastVBlank = 0;
    bool haveRegs = false;
    uint64_t drawsShown = 0;

    while (reader.next(kind, gif, number, field, regs, gameVram, hasVram))
    {
        if (kind == pgs::kRecordGif)
        {
            ++packets;
            if (o.gpuFrom != 0 || o.window != 0)
                tracker.packet(gif);
            cpu.processGIFPacket(gif.data(), static_cast<uint32_t>(gif.size()));
#if defined(BEN10_HAS_NATIVE_RENDERER)
            if (nativeGs)
                nativeGs->processGIFPacket(gif.data(), static_cast<uint32_t>(gif.size()));
#endif
            if (gpu)
                gpu->gif(gif.data(), gif.size());
            // --draws V: inside the frame that ends at VBlank V, compare all
            // of GS memory word by word after every packet; print the
            // packets that change the count of differing words.
            if (gpu && o.drawsAt != 0 && lastVBlank + 1 == o.drawsAt && haveRegs && drawsShown < 60)
            {
                static uint64_t lastDiffering = 0;
                (void)cpu.ReadVram(0, 0, 1, 0, 0); // flush (sync backend: already drawn)
                gpu->readVram(gpuVram);
                uint64_t differing = 0;
                for (size_t w = 0; w < pgs::kVramBytes; w += 4)
                    differing += std::memcmp(cpuVram.data() + w, gpuVram.data() + w, 4) != 0;
                if (differing != lastDiffering)
                {
                    std::printf("packet %" PRIu64 " (%zu bytes): %" PRIu64 " words of GS memory differ (was %" PRIu64
                                ")\n",
                                packets, gif.size(), differing, lastDiffering);
                    describePacket(gif);
                    lastDiffering = differing;
                    ++drawsShown;
                }
            }
            continue;
        }

        // A VBlank. With --gpu-from, paraLLEl-GS starts (or starts again)
        // here, seeded, before this VBlank's scanout.
        if (!o.cpuOnly && o.gpuFrom != 0 && number + 1 >= o.gpuFrom &&
            (!gpu || (o.restartEvery != 0 && (number + 1 - o.gpuFrom) % o.restartEvery == 0)))
        {
            if (!startGpu(true))
                return 1;
            std::printf("paraLLEl-GS (re)started after VBlank %" PRIu64 ", seeded from the CPU GS\n", number);
        }
        // --window: start N VBlanks before the next compared VBlank.
        if (!o.cpuOnly && o.window != 0 && o.every != 0 && !gpu && number + o.window >= o.from &&
            (number + o.window) % o.every == 0)
        {
            if (!startGpu(true))
                return 1;
            std::printf("paraLLEl-GS started after VBlank %" PRIu64 " for VBlank %" PRIu64 ", seeded from the CPU GS\n",
                        number, number + o.window);
        }
        lastVBlank = number;
#if defined(BEN10_HAS_NATIVE_RENDERER)
        if (recorder)
        {
            // The frame recorded since the last VBlank goes to the renderer.
            recorder->takeFrame(nativeFrame);
            renderer->execute(nativeFrame);
            native::Picture picture;
            if (nativeArmed && renderer->takeSnapshot(640, 448, picture))
            {
                if (cpuSnapshots->take(cpuSnapshot))
                {
                    const pgs::View cpuView = pgs::frameBuffer(static_cast<uint32_t>(o.nativePage), 10, 0, 640, 448,
                                                               cpuSnapshot);
                    pgs::View nativeView = cpuView;
                    nativeView.rgba = picture.rgba;
                    std::printf("VBlank %" PRIu64 " (armed at %" PRIu64 "): frame buffer 0x%" PRIX64
                                " before the first draw into 0x%" PRIX64 "\n",
                                number, nativeArmedAt, o.nativePage, o.nativeTrigger);
                    printDifference("CPU GS vs native", cpuView, pgs::compare(cpuView, nativeView));
                    uint64_t alphaDiffering = 0;
                    for (size_t i = 0; i < cpuView.rgba.size(); ++i)
                        alphaDiffering += (cpuView.rgba[i] >> 24) != (nativeView.rgba[i] >> 24);
                    std::printf("  alpha differs in %" PRIu64 " pixels; native: %s\n", alphaDiffering,
                                renderer->statsLine().c_str());
                    if (!o.dumpDir.empty())
                    {
                        const std::string stem = o.dumpDir + "/native" + std::to_string(number);
                        pgs::writeBmp(stem + "_cpu.bmp", cpuView.width, cpuView.height, cpuView.rgba);
                        pgs::writeBmp(stem + "_native.bmp", nativeView.width, nativeView.height, nativeView.rgba);
                        pgs::writeBmp(stem + "_diff.bmp", cpuView.width, cpuView.height,
                                      pgs::differenceMap(cpuView, nativeView));
                    }
                }
                else
                {
                    std::printf("VBlank %" PRIu64 ": the native snapshot came without the CPU GS's\n", number);
                }
                nativeArmed = false;
            }
            // The presented picture at each --every VBlank.
            if (o.every != 0 && number % o.every == 0 && number >= o.from)
            {
                uint64_t shownRegs[pgs::kPrivilegedRegisters];
                std::copy(std::begin(regs), std::end(regs), shownRegs);
                native::Picture shown;
                if (renderer->present(shownRegs, shown))
                {
                    std::printf("VBlank %" PRIu64 ": native picture %ux%u\n", number, shown.width, shown.height);
                    if (!o.dumpDir.empty())
                        pgs::writeBmp(o.dumpDir + "/present" + std::to_string(number) + ".bmp", shown.width,
                                      shown.height, shown.rgba);
                    if (o.nativeSharp && shown.width == 640u && shown.height >= 448u)
                    {
                        // DISPFB2: the circuit read from the buffer's first line.
                        const uint64_t dispfb = regs[9];
                        (void)cpu.ReadVram(0, 0, 1, 0, 0);
                        const pgs::View cpuView =
                            pgs::frameBuffer(uint32_t(dispfb & 0x1FFu), uint32_t((dispfb >> 9) & 0x3Fu),
                                             uint32_t((dispfb >> 15) & 0x1Fu), 640, 448, cpuVram);
                        pgs::View nativeView = cpuView;
                        for (uint32_t y = 0; y < 448; ++y)
                            for (uint32_t x = 0; x < 640; ++x)
                                nativeView.rgba[size_t(y) * 640 + x] = shown.rgba[size_t(y) * shown.width + x];
                        printDifference("presented, CPU GS display buffer vs native", cpuView,
                                        pgs::compare(cpuView, nativeView));
                    }
                }
                else
                {
                    std::printf("VBlank %" PRIu64 ": native picture: nothing displayed\n", number);
                }
            }
            if (!nativeArmed && o.every != 0 && number % o.every == 0 && number >= o.from)
            {
                cpuSnapshots->arm(static_cast<uint32_t>(o.nativeTrigger));
                recorder->requestSnapshot(static_cast<uint32_t>(o.nativeTrigger), static_cast<uint32_t>(o.nativePage),
                                          10);
                nativeArmed = true;
                nativeArmedAt = number;
            }
        }
#endif
        if (censusBackend && o.passesAt != 0)
        {
            if (number + 1 == o.passesAt)
                std::printf("passes between VBlank %" PRIu64 " and %" PRIu64 ":\n", number, o.passesAt);
            if (number == o.passesAt)
            {
                censusBackend->setTrace(false);
                // PMODE, DISPFB1, DISPLAY1, DISPFB2, DISPLAY2 (pgs_device.h order)
                std::printf("  at VBlank %" PRIu64 ": PMODE 0x%" PRIX64 " DISPFB1 0x%" PRIX64 " DISPLAY1 0x%" PRIX64
                            " DISPFB2 0x%" PRIX64 " DISPLAY2 0x%" PRIX64 "\n",
                            number, regs[0], regs[7], regs[8], regs[9], regs[10]);
                break;
            }
            censusBackend->setTrace(number + 1 == o.passesAt);
        }
        std::copy(std::begin(regs), std::end(regs), lastRegs);
        haveRegs = true;
        if (regs[1] == 0)
            regs[1] = 0x4504u; // before the game's SetGsCrt (pgs_mirror.cpp)
        pgs::Frame frame;
        const bool everyHit = o.every != 0 && number % o.every == 0;
        // The scanout picture is read back only when it will be written.
        const bool wantScanout = !o.dumpDir.empty() && o.ssaa > 1 && number >= o.from && number <= o.to &&
                                 (hasVram || everyHit);
        bool scannedOut = false;
        if (gpu)
        {
            gpu->privileged(regs);
            scannedOut = gpu->scanout(field, wantScanout, frame);
        }
        if (number > o.to)
            break;
        if (number < o.from || (!hasVram && !everyHit))
            continue;

        (void)cpu.ReadVram(0, 0, 1, 0, 0);
        std::printf("VBlank %" PRIu64 " (after %" PRIu64 " packets):\n", number, packets);
        const pgs::View cpuView = pgs::displayedBuffer(regs, cpuVram);
        if (hasVram)
        {
            const pgs::View gameView = pgs::displayedBuffer(regs, gameVram);
            std::printf("  replay CPU GS vs the game's CPU GS: %u of 512 pages differ\n",
                        pgs::differentPages(cpuVram, gameVram));
            printDifference("displayed buffer, replay vs game", cpuView, pgs::compare(cpuView, gameView));
        }
        if (gpu)
        {
            gpu->readVram(gpuVram);
            const pgs::View gpuView = pgs::displayedBuffer(regs, gpuVram);
            std::printf("  CPU GS vs paraLLEl-GS: %u of 512 pages differ\n", pgs::differentPages(cpuVram, gpuVram));
            printDifference("displayed buffer, CPU vs GPU", cpuView, pgs::compare(cpuView, gpuView));
            if (!o.dumpDir.empty())
            {
                const std::string stem = o.dumpDir + "/vblank" + std::to_string(number);
                pgs::writeBmp(stem + "_cpu.bmp", cpuView.width, cpuView.height, cpuView.rgba);
                pgs::writeBmp(stem + "_gpu.bmp", gpuView.width, gpuView.height, gpuView.rgba);
                pgs::writeBmp(stem + "_diff.bmp", cpuView.width, cpuView.height, pgs::differenceMap(cpuView, gpuView));
                if (wantScanout && scannedOut && frame.width != 0)
                {
                    pgs::writeBmp(stem + "_scanout.bmp", frame.width, frame.height, frame.rgba);
                    std::printf("  scanout: %ux%u\n", frame.width, frame.height);
                }
            }
            if (o.window != 0)
                gpu.reset(); // --window: closed until the next window
        }
        std::fflush(stdout);
    }
    std::printf("end: %" PRIu64 " packets, last VBlank %" PRIu64 "\n", packets, lastVBlank);
    if (censusBackend)
        censusBackend->print(stdout);
    std::fclose(file);
    return 0;
}

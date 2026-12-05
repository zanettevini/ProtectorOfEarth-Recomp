// gs_census.h: counts which GS features the game uses (findings/33).
//
// WHAT IT IS FOR
//   A native GPU renderer (decision D19) draws the game's primitives as GPU
//   triangles at any resolution instead of emulating the GS pixel by pixel.
//   It only has to cover what this game asks of the GS. This backend sits
//   between PS2Recomp's GS frontend and its CPU rasteriser during a replay
//   (ben10_pgs_compare --census) and counts, per primitive, the state that
//   decides how it is drawn: primitive type, texture format, blending,
//   tests, frame and depth buffers, and textures that were drawn into
//   earlier (render targets read back as textures).
//
// HOW IT HOOKS IN
//   GS::setRasterBackend(std::make_unique<CensusBackend>()) on the replay's
//   CPU GS. Every call is forwarded to a GSCpuBackend, so the replay's
//   pictures stay what they were.
//
// FIELDS (GS manual, section 7 "Registers"; PS2Recomp gs_types.h)
//   ALPHA: A bits 0-1, B 2-3, C 4-5, D 6-7, FIX 32-39.
//   TEST: ATE 0, ATST 1-3, AREF 4-11, AFAIL 12-13, DATE 14, DATM 15,
//         ZTE 16, ZTST 17-18.
//   TEX1: LCM 0, MXL 2-4, MMAG 5, MMIN 6-8, MTBA 9, L 19-20, K 32-43.
//   CLAMP: WMS 0-1, WMT 2-3.
//   FRAME FBP is in pages (2048 words = 32 blocks); TEX0 TBP0 in blocks.

#pragma once

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ben10::census
{
    class CensusBackend final : public GSRasterBackend
    {
    public:
        CensusBackend() : m_cpu(std::make_unique<GSCpuBackend>()) {}

        void Initialize(uint8_t *vram, uint32_t vramSize) override { m_cpu->Initialize(vram, vramSize); }
        void Reset() override { m_cpu->Reset(); }

        void Submit(const GSPrimitiveBatch &batch) override
        {
            count(batch.state);
            if (m_trace && covers(batch))
                trace(batch.state, &batch);
            m_cpu->Submit(batch);
            if (m_trace && m_pixelX >= 0 && batch.state.context.frame.fbp == 0x50u)
            {
                // --pixel: the pixel of frame buffer 0x50 after each draw that
                // changes it.
                m_cpu->Flush();
                const uint32_t now = m_cpu->ReadVram(0, 0x50u * 32u, 10, uint32_t(m_pixelX), uint32_t(m_pixelY));
                if (now != m_lastPixel)
                {
                    endRun();
                    std::printf("    pixel %d,%d: %08X -> %08X\n", m_pixelX, m_pixelY, m_lastPixel, now);
                    m_lastPixel = now;
                }
            }
        }
        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override
        {
            add("clut load", "CPSM " + hex(tex0.cpsm) + " CSM " + num(tex0.csm));
            m_cpu->LoadClut(tex0, texclut);
        }
        void BeginTransfer(const GSTransferCommand &command) override
        {
            if (m_trace)
            {
                endRun();
                std::printf("    transfer DIR %u to block 0x%X BW %u PSM 0x%X at %u,%u size %ux%u\n", command.direction,
                            command.bitbltbuf.dbp, command.bitbltbuf.dbw, command.bitbltbuf.dpsm, command.trxpos.dsax,
                            command.trxpos.dsay, command.trxreg.rrw, command.trxreg.rrh);
            }
            add("transfer", "DIR " + num(command.direction) + " DPSM " + hex(command.bitbltbuf.dpsm) + " " +
                                num(command.trxreg.rrw) + "x" + num(command.trxreg.rrh));
            if (command.direction == 0)
                forgetDrawn(command.bitbltbuf.dbp); // a host upload replaces what was drawn there
            m_cpu->BeginTransfer(command);
        }
        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override { m_cpu->UploadImage(data, sizeBytes); }
        void Flush() override { m_cpu->Flush(); }
        void TextureFlush() override { m_cpu->TextureFlush(); }
        void Sync(GSSyncReason reason) override { m_cpu->Sync(reason); }
        PresentationFrame Present(const GSPresentationRequest &request) override { return m_cpu->Present(request); }
        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override
        {
            add("clear (runtime)", "PSM " + hex(context.frame.psm));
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

        // Pass trace: while on, prints one line per run of primitives that
        // share a frame buffer, depth buffer, kind, blend, test and texture
        // (the passes of a frame), and one per transfer.
        // Only primitives whose bounding box (screen pixels) holds (x, y).
        void setTracePixel(int x, int y)
        {
            m_pixelX = x;
            m_pixelY = y;
        }

        void setTrace(bool on)
        {
            if (!on && m_trace)
                endRun();
            m_trace = on;
        }

        // Prints every category, most frequent first.
        void print(FILE *out) const
        {
            std::fprintf(out, "census: %llu primitives\n", static_cast<unsigned long long>(m_primitives));
            for (const auto &[category, values] : m_counts)
            {
                std::vector<std::pair<uint64_t, std::string>> sorted;
                for (const auto &[value, n] : values)
                    sorted.emplace_back(n, value);
                std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
                std::fprintf(out, "%s (%zu kinds):\n", category.c_str(), sorted.size());
                size_t shown = 0;
                for (const auto &[n, value] : sorted)
                {
                    if (++shown > 40)
                    {
                        std::fprintf(out, "    ... %zu more\n", sorted.size() - 40);
                        break;
                    }
                    std::fprintf(out, "  %10llu  %s\n", static_cast<unsigned long long>(n), value.c_str());
                }
            }
        }

    private:
        static std::string num(uint64_t v) { return std::to_string(v); }
        static std::string hex(uint64_t v)
        {
            char text[24];
            std::snprintf(text, sizeof(text), "0x%llX", static_cast<unsigned long long>(v));
            return text;
        }
        void add(const std::string &category, const std::string &value) { ++m_counts[category][value]; }

        // Frame buffer regions drawn into, in blocks: [first, end).
        struct Region
        {
            uint32_t first;
            uint32_t end;
        };
        void noteDrawn(const GSContext &c)
        {
            const uint32_t first = c.frame.fbp * 32u;
            const uint32_t pagesWide = c.frame.fbw ? c.frame.fbw : 1u; // FBW is in 64-pixel units = pages for 32-bit
            const uint32_t pagesHigh = (uint32_t(c.scissor.y1) + 32u) / 32u;
            const uint32_t end = first + pagesWide * pagesHigh * 32u;
            for (Region &r : m_drawn)
                if (r.first == first)
                {
                    r.end = std::max(r.end, end);
                    return;
                }
            m_drawn.push_back({first, end});
        }
        void forgetDrawn(uint32_t block)
        {
            for (size_t i = 0; i < m_drawn.size(); ++i)
                if (block >= m_drawn[i].first && block < m_drawn[i].end && block == m_drawn[i].first)
                {
                    m_drawn.erase(m_drawn.begin() + static_cast<std::ptrdiff_t>(i));
                    return;
                }
        }
        const Region *drawnAt(uint32_t block) const
        {
            for (const Region &r : m_drawn)
                if (block >= r.first && block < r.end)
                    return &r;
            return nullptr;
        }

        bool covers(const GSPrimitiveBatch &batch) const
        {
            if (m_pixelX < 0)
                return true;
            const auto &c = batch.state.context;
            const float ox = c.xyoffset.ofx / 16.0f, oy = c.xyoffset.ofy / 16.0f;
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
            for (uint32_t i = 0; i < batch.vertexCount; ++i)
            {
                x0 = std::min(x0, batch.vertices[i].x - ox);
                x1 = std::max(x1, batch.vertices[i].x - ox);
                y0 = std::min(y0, batch.vertices[i].y - oy);
                y1 = std::max(y1, batch.vertices[i].y - oy);
            }
            return m_pixelX >= x0 && m_pixelX <= x1 + 1 && m_pixelY >= y0 && m_pixelY <= y1 + 1;
        }

        void endRun()
        {
            if (m_runCount)
                std::printf("    %6llu x %s\n", static_cast<unsigned long long>(m_runCount), m_runKey.c_str());
            m_runCount = 0;
            m_runKey.clear();
            m_runBase.clear();
        }

        void trace(const GSDrawState &s, const GSPrimitiveBatch *batch)
        {
            const GSContext &c = s.context;
            static const char *kTypes[8] = {"pt", "ln", "lnstrip", "tri", "tristrip", "trifan", "sprite", "?"};
            std::string key = std::string(kTypes[static_cast<unsigned>(s.prim.type) & 7u]) + " FB " + hex(c.frame.fbp) +
                              "/" + num(c.frame.fbw) + "/" + hex(c.frame.psm) +
                              (c.frame.fbmsk ? " msk " + hex(c.frame.fbmsk) : std::string()) + " Z " +
                              (((c.test >> 16) & 1u) ? hex(c.zbuf.zbp) + "/" + hex(c.zbuf.psm) + " ztst " +
                                                           num((c.test >> 17) & 3u) + (c.zbuf.zmask ? " nozw" : "")
                                                     : std::string("off")) +
                              (s.prim.abe ? " blend " + hex(c.alpha & 0xFFu) + "/" + num((c.alpha >> 32) & 0xFFu)
                                          : std::string()) +
                              (((c.test & 1u) != 0u) ? " atst " + num((c.test >> 1) & 7u) + ">" + num((c.test >> 4) & 0xFFu) +
                                                           " afail " + num((c.test >> 12) & 3u)
                                                     : std::string()) +
                              (s.prim.tme ? " tex " + hex(c.tex0.tbp0) + "/" + num(c.tex0.tbw) + "/" + hex(c.tex0.psm) +
                                                " tfx " + num(c.tex0.tfx)
                                          : std::string()) +
                              " sc " + num(c.scissor.x0) + "-" + num(c.scissor.x1) + "," + num(c.scissor.y0) + "-" +
                              num(c.scissor.y1);
            if (key != m_runBase)
            {
                endRun();
                m_runBase = key;
                m_runKey = key;
                if (batch && batch->vertexCount)
                {
                    // The first primitive's first vertex and colour, for orientation.
                    const GSVertex &v = batch->vertices[0];
                    char extra[96];
                    std::snprintf(extra, sizeof(extra), " | v0 %.1f,%.1f z %.0f rgba %u,%u,%u,%u", v.x, v.y, v.z, v.r, v.g,
                                  v.b, v.a);
                    m_runKey += extra;
                }
            }
            ++m_runCount;
        }

        void count(const GSDrawState &s)
        {
            ++m_primitives;
            const GSContext &c = s.context;
            static const char *kTypes[8] = {"point", "line", "line strip", "triangle", "triangle strip",
                                            "triangle fan", "sprite", "prohibited"};
            const std::string type = kTypes[static_cast<unsigned>(s.prim.type) & 7u];
            add("primitive", type + (s.prim.tme ? (s.prim.fst ? " UV" : " STQ") : " untextured") +
                                 (s.prim.iip ? " gouraud" : " flat") + (s.prim.fge ? " fog" : "") +
                                 (s.prim.abe ? " blend" : "") + (s.prim.aa1 ? " AA1" : "") +
                                 (s.prim.ctxt ? " ctx2" : ""));
            add("frame", "FBP " + hex(c.frame.fbp) + " FBW " + num(c.frame.fbw) + " PSM " + hex(c.frame.psm) +
                             " FBMSK " + hex(c.frame.fbmsk) + " scissor " + num(c.scissor.x0) + "-" +
                             num(c.scissor.x1) + "," + num(c.scissor.y0) + "-" + num(c.scissor.y1));
            const uint64_t t = c.test;
            const bool zte = (t >> 16) & 1u;
            add("test", "ATE " + num(t & 1u) + " ATST " + num((t >> 1) & 7u) + " AREF " + num((t >> 4) & 0xFFu) +
                            " AFAIL " + num((t >> 12) & 3u) + " DATE " + num((t >> 14) & 1u) + " DATM " +
                            num((t >> 15) & 1u) + " ZTE " + num(zte) + " ZTST " + num((t >> 17) & 3u));
            if (zte)
                add("zbuf", "ZBP " + hex(c.zbuf.zbp) + " PSM " + hex(c.zbuf.psm) + " ZMSK " + num(c.zbuf.zmask));
            if (s.prim.abe)
            {
                const uint64_t a = c.alpha;
                static const char *kAbd[4] = {"Cs", "Cd", "0", "?"};
                static const char *kC[4] = {"As", "Ad", "FIX", "?"};
                add("blend (A-B)*C+D", std::string("(") + kAbd[a & 3u] + "-" + kAbd[(a >> 2) & 3u] + ")*" +
                                           kC[(a >> 4) & 3u] + "+" + kAbd[(a >> 6) & 3u] + " FIX " +
                                           num((a >> 32) & 0xFFu) + (s.pabe ? " PABE" : "") +
                                           (c.fba ? " FBA" : ""));
            }
            add("misc", std::string("COLCLAMP ") + num(s.colclamp & 1u) + " DTHE " + num(s.dthe & 1u) +
                            " SCANMSK " + num(s.scanmsk & 3u));
            if (s.prim.tme)
            {
                const GSTex0Reg &x = c.tex0;
                add("texture", "PSM " + hex(x.psm) + " " + num(1u << x.tw) + "x" + num(1u << x.th) + " TBW " +
                                   num(x.tbw) + " TFX " + num(x.tfx) + " TCC " + num(x.tcc) +
                                   (x.psm >= 0x13 ? " CPSM " + hex(x.cpsm) + " CSM " + num(x.csm) : std::string()));
                const uint64_t t1 = c.tex1;
                add("tex1 / clamp", "LCM " + num(t1 & 1u) + " MXL " + num((t1 >> 2) & 7u) + " MMAG " +
                                        num((t1 >> 5) & 1u) + " MMIN " + num((t1 >> 6) & 7u) + " MTBA " +
                                        num((t1 >> 9) & 1u) + " WMS " + num(c.clamp & 3u) + " WMT " +
                                        num((c.clamp >> 2) & 3u));
                if (const Region *r = drawnAt(x.tbp0))
                    add("render target read as texture", "TBP0 " + hex(x.tbp0) + " (drawn from block " +
                                                             hex(r->first) + ") PSM " + hex(x.psm) + " TBW " +
                                                             num(x.tbw) + " " + num(1u << x.tw) + "x" +
                                                             num(1u << x.th) + " into FBP " + hex(c.frame.fbp) +
                                                             " " + type);
            }
            if (s.prim.fge)
                add("fog colour", hex(s.fogR) + "," + hex(s.fogG) + "," + hex(s.fogB));
            noteDrawn(c);
        }

        std::unique_ptr<GSCpuBackend> m_cpu;
        uint64_t m_primitives = 0;
        std::map<std::string, std::map<std::string, uint64_t>> m_counts;
        std::vector<Region> m_drawn;
        bool m_trace = false;
        int m_pixelX = -1;
        int m_pixelY = -1;
        uint32_t m_lastPixel = 0;
        std::string m_runKey;  // the state, plus the run's first vertex
        std::string m_runBase; // the state alone
        uint64_t m_runCount = 0;
    };
}

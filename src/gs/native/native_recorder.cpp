// native_recorder.cpp: records the GS frontend's work for the native renderer (decision D19).
// See native_recorder.h for what it is for and native_frame.h for the format.

#include "gs/native/native_recorder.h"
#include "ThreadNaming.h"

#include <algorithm>
#include <cstdio>

namespace ben10::native
{
    namespace
    {
        // ZBUF PSM (GS manual 7.2): Z32 0x30, Z24 0x31, Z16 0x32, Z16S 0x3A.
        uint64_t clampDepth(double z, uint32_t zpsm)
        {
            const double zmax = (zpsm == 0x30u)   ? 4294967295.0
                                : (zpsm == 0x31u) ? 16777215.0
                                                  : 65535.0;
            return static_cast<uint64_t>(std::clamp(z, 0.0, zmax));
        }

        Vertex convert(const GSVertex &in, float ofx, float ofy, uint32_t zpsm)
        {
            Vertex out;
            out.x = in.x - ofx;
            out.y = in.y - ofy;
            // Z * 2^-32: exact in a float for Z24 and Z16 (24 bits of
            // mantissa), the same unit for every depth format.
            out.depth = static_cast<float>(static_cast<double>(clampDepth(in.z, zpsm)) * (1.0 / 4294967296.0));
            out.rgba = uint32_t(in.r) | (uint32_t(in.g) << 8) | (uint32_t(in.b) << 16) | (uint32_t(in.a) << 24);
            out.s = in.s;
            out.t = in.t;
            out.q = in.q;
            // UV registers hold 1/16 texels (GS manual 7.1 "UV").
            out.u = static_cast<float>(in.u) / 16.0f;
            out.v = static_cast<float>(in.v) / 16.0f;
            return out;
        }

        // Field by field: a struct copy could carry padding bytes, and keys
        // are compared bytewise.
        void copyTex0(GSTex0Reg &dst, const GSTex0Reg &src)
        {
            dst.tbp0 = src.tbp0;
            dst.tbw = src.tbw;
            dst.psm = src.psm;
            dst.tw = src.tw;
            dst.th = src.th;
            dst.tcc = src.tcc;
            dst.tfx = src.tfx;
            dst.cbp = src.cbp;
            dst.cpsm = src.cpsm;
            dst.csm = src.csm;
            dst.csa = src.csa;
            dst.cld = 0; // the load itself is a Clut command
        }

        DrawKey makeKey(const GSDrawState &s, uint32_t clutSerial)
        {
            const GSContext &c = s.context;
            DrawKey k;
            k.fbp = c.frame.fbp;
            k.fbw = c.frame.fbw;
            k.fbmsk = c.frame.fbmsk;
            k.fpsm = c.frame.psm;
            k.zbp = c.zbuf.zbp;
            k.zpsm = c.zbuf.psm;
            k.zmsk = c.zbuf.zmask ? 1u : 0u;
            k.test = c.test;
            k.alpha = s.prim.abe ? c.alpha : 0u;
            k.fba = static_cast<uint32_t>(c.fba & 1u);
            k.pabe = s.pabe ? 1u : 0u;
            k.colclamp = static_cast<uint32_t>(s.colclamp & 1u);
            k.dthe = static_cast<uint32_t>(s.dthe & 1u);
            k.sprite = s.prim.type == GS_PRIM_SPRITE ? 1u : 0u;
            k.dimx = k.dthe ? s.dimx : 0u;
            k.abe = s.prim.abe ? 1u : 0u;
            k.tme = s.prim.tme ? 1u : 0u;
            k.fst = (s.prim.tme && s.prim.fst) ? 1u : 0u;
            k.fge = s.prim.fge ? 1u : 0u;
            if (s.prim.tme)
            {
                copyTex0(k.tex0, c.tex0);
                k.tex1 = c.tex1;
                k.clamp = c.clamp;
                k.miptbp1 = c.miptbp1;
                k.miptbp2 = c.miptbp2;
                k.ta0 = s.texa.ta0;
                k.ta1 = s.texa.ta1;
                k.aem = s.texa.aem ? 1u : 0u;
                // PSMT8 / PSMT4 and their H variants use the CLUT.
                const uint32_t psm = c.tex0.psm;
                if (psm == 0x13u || psm == 0x14u || psm == 0x1Bu || psm == 0x24u || psm == 0x2Cu)
                    k.clutSerial = clutSerial;
            }
            k.scissorX0 = c.scissor.x0;
            k.scissorX1 = c.scissor.x1;
            k.scissorY0 = c.scissor.y0;
            k.scissorY1 = c.scissor.y1;
            k.fogRgb = s.prim.fge ? (uint32_t(s.fogR) | (uint32_t(s.fogG) << 8) | (uint32_t(s.fogB) << 16)) : 0u;
            return k;
        }
    }

    Recorder::Recorder() : m_memory(std::make_unique<GSCpuBackend>())
    {
        m_mirrorThread = std::thread([this] {
            ThreadNaming::SetCurrentThreadName("GSMirror");
            mirrorLoop();
        });
    }

    Recorder::~Recorder()
    {
        {
            std::lock_guard<std::mutex> lock(m_mirrorLock);
            m_mirrorQuit = true;
        }
        m_mirrorCv.notify_all();
        if (m_mirrorThread.joinable())
            m_mirrorThread.join();
    }

    void Recorder::mirror(MirrorOp &&op)
    {
        {
            std::lock_guard<std::mutex> lock(m_mirrorLock);
            m_mirrorQueue.push_back(std::move(op));
        }
        m_mirrorCv.notify_all();
    }

    void Recorder::mirrorLoop()
    {
        for (;;)
        {
            MirrorOp op;
            {
                std::unique_lock<std::mutex> lock(m_mirrorLock);
                m_mirrorCv.wait(lock, [this] { return !m_mirrorQueue.empty() || m_mirrorQuit; });
                if (m_mirrorQueue.empty())
                    return; // quitting with nothing left
                op = std::move(m_mirrorQueue.front());
                m_mirrorQueue.pop_front();
                m_mirrorBusy = true;
            }
            switch (op.kind)
            {
            case MirrorOp::Kind::Begin:
                m_memory->BeginTransfer(op.transfer);
                break;
            case MirrorOp::Kind::Upload:
                m_memory->UploadImage(op.data.data(), static_cast<uint32_t>(op.data.size()));
                break;
            case MirrorOp::Kind::Clut:
                m_memory->LoadClut(op.tex0, op.texclut);
                break;
            case MirrorOp::Kind::TextureFlush:
                m_memory->TextureFlush();
                break;
            case MirrorOp::Kind::WriteVram:
                m_memory->WriteVram(op.psm, op.base, op.bw, op.x, op.y, op.value);
                break;
            case MirrorOp::Kind::Sync:
                m_memory->Sync(op.sync);
                break;
            }
            {
                std::lock_guard<std::mutex> lock(m_mirrorLock);
                m_mirrorBusy = false;
                if (op.kind == MirrorOp::Kind::Upload && m_mirrorBuffers.size() < 16u)
                {
                    op.data.clear();
                    m_mirrorBuffers.push_back(std::move(op.data));
                }
            }
            m_mirrorCv.notify_all();
        }
    }

    void Recorder::waitForMirror() const
    {
        std::unique_lock<std::mutex> lock(m_mirrorLock);
        m_mirrorCv.wait(lock, [this] { return m_mirrorQueue.empty() && !m_mirrorBusy; });
    }

    void Recorder::Initialize(uint8_t *vram, uint32_t vramSize)
    {
        waitForMirror();
        m_memory->Initialize(vram, vramSize);
    }

    void Recorder::Reset()
    {
        waitForMirror();
        m_memory->Reset();
        std::lock_guard<std::mutex> lock(m_lock);
        m_frame.clear();
        m_haveLastKey = false;
    }

    void Recorder::Submit(const GSPrimitiveBatch &batch)
    {
        const GSDrawState &s = batch.state;
        const GSContext &c = s.context;
        const float ofx = static_cast<float>(c.xyoffset.ofx) / 16.0f;
        const float ofy = static_cast<float>(c.xyoffset.ofy) / 16.0f;
        const uint32_t zpsm = c.zbuf.psm;
        m_stats.primitives.fetch_add(1, std::memory_order_relaxed);

        Vertex out[6];
        uint32_t count = 0;
        if (s.prim.type == GS_PRIM_SPRITE && batch.vertexCount >= 2)
        {
            // Two corners; the second vertex gives the colour and depth (the
            // GS's sprite rule), each corner its own S/T/U/V.
            const Vertex a = convert(batch.vertices[0], ofx, ofy, zpsm);
            const Vertex b = convert(batch.vertices[1], ofx, ofy, zpsm);
            Vertex tl = b, tr = b, bl = b, br = b;
            tl.x = a.x; tl.y = a.y; tl.s = a.s; tl.t = a.t; tl.u = a.u; tl.v = a.v;
            tr.x = b.x; tr.y = a.y; tr.s = b.s; tr.t = a.t; tr.u = b.u; tr.v = a.v;
            bl.x = a.x; bl.y = b.y; bl.s = a.s; bl.t = b.t; bl.u = a.u; bl.v = b.v;
            // br is b.
            out[0] = tl; out[1] = tr; out[2] = bl;
            out[3] = tr; out[4] = br; out[5] = bl;
            count = 6;
        }
        else if ((s.prim.type == GS_PRIM_TRIANGLE || s.prim.type == GS_PRIM_TRISTRIP ||
                  s.prim.type == GS_PRIM_TRIFAN) && batch.vertexCount >= 3)
        {
            for (uint32_t i = 0; i < 3; ++i)
                out[i] = convert(batch.vertices[i], ofx, ofy, zpsm);
            if (!s.prim.iip)
            {
                // Flat shading: the last vertex's colour (GS manual 3.4.3).
                out[0].rgba = out[2].rgba;
                out[1].rgba = out[2].rgba;
            }
            count = 3;
        }
        else
        {
            // Points and lines: not in the game's census (findings/33).
            m_stats.unsupportedPrimitives.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        recordDraw(s, out, count);
    }

    void Recorder::recordDraw(const GSDrawState &state, const Vertex *vertices, uint32_t count)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        if (m_snapshotArmed && state.context.frame.fbp == m_snapshotTrigger)
        {
            Command snap;
            snap.kind = Command::Kind::Snapshot;
            snap.snapshotPage = m_snapshotPage;
            snap.snapshotFbw = m_snapshotFbw;
            m_frame.commands.push_back(snap);
            m_snapshotArmed = false;
            m_haveLastKey = false;
        }
        const DrawKey key = makeKey(state, m_clutSerial);
        const uint32_t first = static_cast<uint32_t>(m_frame.vertices.size());
        m_frame.vertices.insert(m_frame.vertices.end(), vertices, vertices + count);
        // Merge with the previous draw when nothing came between them and
        // the state is the same.
        if (m_haveLastKey && !m_frame.commands.empty() && m_frame.commands.back().kind == Command::Kind::Draw &&
            key == m_lastKey)
        {
            m_frame.commands.back().count += count;
            return;
        }
        Command draw;
        draw.kind = Command::Kind::Draw;
        draw.first = first;
        draw.count = count;
        draw.key = static_cast<uint32_t>(m_frame.keys.size());
        m_frame.keys.push_back(key);
        m_frame.commands.push_back(draw);
        m_lastKey = key;
        m_haveLastKey = true;
    }

    void Recorder::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
    {
        MirrorOp op;
        op.kind = MirrorOp::Kind::Clut;
        op.tex0 = tex0;
        op.texclut = texclut;
        mirror(std::move(op));
        // The renderer decides with CLD whether this loads (as the GS does);
        // only indexed formats can load.
        const uint32_t psm = tex0.psm;
        if (!(psm == 0x13u || psm == 0x14u || psm == 0x1Bu || psm == 0x24u || psm == 0x2Cu) || tex0.cld == 0u)
            return;
        std::lock_guard<std::mutex> lock(m_lock);
        Command clut;
        clut.kind = Command::Kind::Clut;
        clut.tex0 = tex0;
        clut.texclut = texclut;
        m_frame.commands.push_back(clut);
        ++m_clutSerial;
        m_haveLastKey = false;
    }

    void Recorder::BeginTransfer(const GSTransferCommand &command)
    {
        MirrorOp op;
        op.kind = MirrorOp::Kind::Begin;
        op.transfer = command;
        mirror(std::move(op));
        if (command.direction != 0u)
        {
            // Local-to-host and local-to-local: not in the census.
            m_stats.otherTransfers.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        m_stats.uploads.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(m_lock);
        Command transfer;
        transfer.kind = Command::Kind::Transfer;
        transfer.transfer = command;
        m_frame.commands.push_back(transfer);
        m_haveLastKey = false;
    }

    void Recorder::UploadImage(const uint8_t *data, uint32_t sizeBytes)
    {
        MirrorOp op;
        op.kind = MirrorOp::Kind::Upload;
        {
            std::lock_guard<std::mutex> lock(m_mirrorLock);
            if (!m_mirrorBuffers.empty())
            {
                op.data = std::move(m_mirrorBuffers.back());
                m_mirrorBuffers.pop_back();
            }
        }
        op.data.assign(data, data + sizeBytes);
        mirror(std::move(op));
        std::lock_guard<std::mutex> lock(m_lock);
        Command chunk;
        chunk.kind = Command::Kind::TransferData;
        chunk.first = static_cast<uint32_t>(m_frame.data.size());
        chunk.count = sizeBytes;
        m_frame.data.insert(m_frame.data.end(), data, data + sizeBytes);
        m_frame.commands.push_back(chunk);
        m_haveLastKey = false;
    }

    void Recorder::TextureFlush()
    {
        MirrorOp op;
        op.kind = MirrorOp::Kind::TextureFlush;
        mirror(std::move(op));
        std::lock_guard<std::mutex> lock(m_lock);
        Command flush;
        flush.kind = Command::Kind::TextureFlush;
        m_frame.commands.push_back(flush);
        m_haveLastKey = false;
    }

    void Recorder::Sync(GSSyncReason reason)
    {
        MirrorOp op;
        op.kind = MirrorOp::Kind::Sync;
        op.sync = reason;
        mirror(std::move(op));
    }

    PresentationFrame Recorder::Present(const GSPresentationRequest &)
    {
        // The renderer presents (native_renderer.h); the runtime's CPU
        // presentation path is not used with this backend.
        return {};
    }

    bool Recorder::ClearFramebuffer(const GSContext &, uint32_t)
    {
        // Runtime-side clears (the runtime's shortcut for some libgraph
        // calls): none bound for this game (findings/31 s.2).
        m_stats.runtimeClears.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    uint32_t Recorder::ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes)
    {
        waitForMirror();
        return m_memory->ConsumeLocalToHostBytes(dst, maxBytes);
    }

    uint32_t Recorder::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
    {
        const_cast<RecorderStats &>(m_stats).vramReads.fetch_add(1, std::memory_order_relaxed);
        waitForMirror();
        return m_memory->ReadVram(psm, base, bw, x, y);
    }

    void Recorder::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
    {
        MirrorOp op;
        op.kind = MirrorOp::Kind::WriteVram;
        op.psm = psm;
        op.base = base;
        op.bw = bw;
        op.x = x;
        op.y = y;
        op.value = value;
        mirror(std::move(op));
    }

    void Recorder::SnapshotVram(std::vector<uint8_t> &out) const
    {
        waitForMirror();
        m_memory->SnapshotVram(out);
    }

    GSTransferSnapshot Recorder::GetTransferSnapshot() const
    {
        waitForMirror();
        return m_memory->GetTransferSnapshot();
    }

    void Recorder::recordVramLoad(const uint8_t *vram, size_t bytes)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        Command load;
        load.kind = Command::Kind::LoadVram;
        load.first = static_cast<uint32_t>(m_frame.data.size());
        load.count = static_cast<uint32_t>(bytes);
        m_frame.data.insert(m_frame.data.end(), vram, vram + bytes);
        m_frame.commands.push_back(load);
        m_haveLastKey = false;
    }

    void Recorder::takeFrame(Frame &out)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        out.clear();
        std::swap(out, m_frame);
        m_haveLastKey = false;
    }

    void Recorder::requestSnapshot(uint32_t triggerPage, uint32_t page, uint32_t fbw)
    {
        std::lock_guard<std::mutex> lock(m_lock);
        m_snapshotArmed = true;
        m_snapshotTrigger = triggerPage;
        m_snapshotPage = page;
        m_snapshotFbw = fbw;
    }
}

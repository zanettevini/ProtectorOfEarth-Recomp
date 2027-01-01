// native_recorder.cpp: records the GS frontend's work for the native renderer (decision D19).
// See native_recorder.h for what it is for and native_frame.h for the format.

#include "gs/native/native_recorder.h"

#include "runtime/ps2_draw_source.h"
#include "gs/native/vertex_conversion.h"
#include "ThreadNaming.h"

#include <cstdio>
#include <cstring>
#include <type_traits>

namespace ben10::native
{
    namespace
    {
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

    // For motion_worker.h, which cannot include ThreadNaming.h.
    void nameThisThread(const char *name);
    void nameThisThread(const char *name)
    {
        ThreadNaming::SetCurrentThreadName(name);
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
        std::lock_guard<ShortLock> lock(m_lock);
        m_frame.clear();
        m_haveLastKey = false;
    }

    void Recorder::Submit(const GSPrimitiveBatch &batch)
    {
        const GSDrawState &s = batch.state;
        const GSContext &c = s.context;
        const VertexConversion conversion(c.xyoffset.ofx, c.xyoffset.ofy, c.zbuf.psm);
        m_stats.primitives.fetch_add(1, std::memory_order_relaxed);

        const bool sprite = s.prim.type == GS_PRIM_SPRITE && batch.vertexCount >= 2;
        if (!sprite && !((s.prim.type == GS_PRIM_TRIANGLE || s.prim.type == GS_PRIM_TRISTRIP ||
                          s.prim.type == GS_PRIM_TRIFAN) && batch.vertexCount >= 3))
        {
            // Points and lines: not in the game's census (findings/33).
            m_stats.unsupportedPrimitives.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        std::lock_guard<ShortLock> lock(m_lock);
        if (m_snapshotArmed && c.frame.fbp == m_snapshotTrigger)
            recordSnapshot();
        // The vertices go where they stay, without a copy in between.
        std::vector<Vertex> &vertices = m_frame.vertices;
        const uint32_t first = static_cast<uint32_t>(vertices.size());
        uint32_t count = 3;
        if (sprite)
        {
            // Two corners; the second vertex gives the colour and depth (the
            // GS's sprite rule), each corner its own S/T/U/V.
            Vertex a, b;
            conversion.convert(a, batch.vertices[0]);
            conversion.convert(b, batch.vertices[1]);
            Vertex tl = b, tr = b, bl = b;
            tl.x = a.x; tl.y = a.y; tl.s = a.s; tl.t = a.t; tl.u = a.u; tl.v = a.v;
            tr.y = a.y; tr.t = a.t; tr.v = a.v;
            bl.x = a.x; bl.s = a.s; bl.u = a.u;
            // The bottom right is b.
            vertices.insert(vertices.end(), {tl, tr, bl, tr, b, bl});
            count = 6;
        }
        else
        {
            for (uint32_t i = 0; i < 3; ++i)
                conversion.convert(vertices.emplace_back(), batch.vertices[i]);
            if (!s.prim.iip)
            {
                // Flat shading: the last vertex's colour (GS manual 3.4.3).
                Vertex *const v = vertices.data() + first;
                v[0].rgba = v[1].rgba = v[2].rgba;
            }
        }
        if (m_frame.named)
        {
            // The front end is on this thread, in the packet of this primitive.
            const auto &from = ps2_draw_source::tl;
            TriangleName name;
            name.source = static_cast<uint32_t>(from.packet >> 32);
            name.kick = static_cast<uint8_t>(from.packet);
            name.packet = static_cast<uint8_t>(from.packets);
            name.number = static_cast<uint16_t>(from.vertex);
            m_frame.names.push_back(name);
            if (sprite)
            {
                name.number |= 0x8000u; // its second triangle
                m_frame.names.push_back(name);
            }
        }
        recordDraw(s, first, count);
    }

    // m_lock held.
    void Recorder::recordSnapshot()
    {
        Command snap;
        snap.kind = Command::Kind::Snapshot;
        snap.snapshotPage = m_snapshotPage;
        snap.snapshotFbw = m_snapshotFbw;
        m_frame.commands.push_back(snap);
        m_snapshotArmed = false;
        m_haveLastKey = false;
    }

    // The draw of the `count` vertices that were just added from `first` on
    // (m_lock held).
    void Recorder::recordDraw(const GSDrawState &state, uint32_t first, uint32_t count)
    {
        // Merged with the previous draw when nothing came between them (that
        // clears m_haveLastKey) and the state is the same. Almost every
        // primitive has the state of the one before, byte for byte, and
        // then its key needs no making. Padding bytes can only make equal
        // states look different: the keys are compared then.
        static_assert(std::is_trivially_copyable_v<GSDrawState>);
        if (m_haveLastKey && std::memcmp(&state, &m_lastState, sizeof(state)) == 0)
        {
            m_frame.commands.back().count += count;
            return;
        }
        std::memcpy(static_cast<void *>(&m_lastState), &state, sizeof(state));
        const DrawKey key = makeKey(state, m_clutSerial);
        if (m_haveLastKey && key == m_lastKey)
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
        std::lock_guard<ShortLock> lock(m_lock);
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
        std::lock_guard<ShortLock> lock(m_lock);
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
        std::lock_guard<ShortLock> lock(m_lock);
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
        std::lock_guard<ShortLock> lock(m_lock);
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
        std::lock_guard<ShortLock> lock(m_lock);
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
        std::lock_guard<ShortLock> lock(m_lock);
        out.clear();
        std::swap(out, m_frame);
        m_frame.named = ps2_draw_source::g_wanted.load(std::memory_order_relaxed);
        m_haveLastKey = false;
    }

    void Recorder::requestSnapshot(uint32_t triggerPage, uint32_t page, uint32_t fbw)
    {
        std::lock_guard<ShortLock> lock(m_lock);
        m_snapshotArmed = true;
        m_snapshotTrigger = triggerPage;
        m_snapshotPage = page;
        m_snapshotFbw = fbw;
    }
}

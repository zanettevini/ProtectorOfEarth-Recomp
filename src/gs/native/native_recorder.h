// native_recorder.h: the native renderer's GS backend, which records frames (decision D19).
//
// WHAT IT IS FOR
//   PS2Recomp's GS frontend parses the GIF stream and calls a
//   GSRasterBackend for every primitive, upload and CLUT load. The native
//   renderer (native_renderer.h) runs on a thread of its own with the
//   Vulkan device; this backend runs on the game's threads and only
//   records the work, in order, into a Frame (native_frame.h). takeFrame()
//   hands the frame over at each VBlank.
//
// GS MEMORY ON THE GAME'S SIDE
//   Up to the first level the game reads nothing back from the GS
//   (findings/31 s.2), but the frontend can ask (ReadVram, SnapshotVram,
//   local-to-host transfers). The uploads also go to a GSCpuBackend that
//   never draws, so GS memory there holds what the game uploaded; what the
//   renderer drew is not in it (logged when asked for).
//
// CONVERSIONS (native_frame.h): XYOFFSET subtracted, depth clamped to the
// depth buffer's format and scaled by 2^-32, flat shading resolved to the
// provoking (last) vertex, sprites turned into two triangles.

#pragma once

#include "gs/native/native_frame.h"

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"

#include <atomic>
#include <memory>
#include <mutex>

namespace ben10::native
{
    struct RecorderStats
    {
        std::atomic<uint64_t> primitives{0};
        std::atomic<uint64_t> unsupportedPrimitives{0}; // points and lines (none in findings/33)
        std::atomic<uint64_t> uploads{0};
        std::atomic<uint64_t> otherTransfers{0};         // local-to-host and local-to-local
        std::atomic<uint64_t> runtimeClears{0};
        std::atomic<uint64_t> vramReads{0};
    };

    class Recorder final : public GSRasterBackend
    {
    public:
        Recorder();

        void Initialize(uint8_t *vram, uint32_t vramSize) override;
        void Reset() override;
        void Submit(const GSPrimitiveBatch &batch) override;
        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override;
        void BeginTransfer(const GSTransferCommand &command) override;
        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override;
        void Flush() override {}
        void TextureFlush() override;
        void Sync(GSSyncReason reason) override;
        PresentationFrame Present(const GSPresentationRequest &request) override;
        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override;
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override;
        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override;
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override;
        void SnapshotVram(std::vector<uint8_t> &out) const override;
        GSTransferSnapshot GetTransferSnapshot() const override;

        // The frame recorded so far goes into `out` (swapped, so `out`'s
        // buffers are reused); recording continues into an empty frame.
        void takeFrame(Frame &out);

        // Tools: before the next draw into frame buffer page `triggerPage`,
        // record a Snapshot of the colour buffer at (`page`, `fbw`), once.
        void requestSnapshot(uint32_t triggerPage, uint32_t page, uint32_t fbw);

        const RecorderStats &stats() const { return m_stats; }

    private:
        void recordDraw(const GSDrawState &state, const Vertex *vertices, uint32_t count);

        std::unique_ptr<GSCpuBackend> m_memory; // uploads only (see GS MEMORY above)
        mutable std::mutex m_lock;              // m_frame and the snapshot request
        Frame m_frame;
        DrawKey m_lastKey;
        bool m_haveLastKey = false;
        uint32_t m_clutSerial = 0;
        bool m_snapshotArmed = false;
        uint32_t m_snapshotTrigger = 0;
        uint32_t m_snapshotPage = 0;
        uint32_t m_snapshotFbw = 0;
        RecorderStats m_stats;
    };
}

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
//   renderer drew is not in it (logged when asked for). That backend is
//   fed by a thread of its own (the "mirror"): swizzling the uploads took
//   about a quarter of the VIF1 worker's time in fights (findings/35
//   s.10), and nothing waits for it except a question about GS memory,
//   which first lets the mirror catch up.
//
// CONVERSIONS (native_frame.h): XYOFFSET subtracted, depth clamped to the
// depth buffer's format and scaled by 2^-32, flat shading resolved to the
// provoking (last) vertex, sprites turned into two triangles.

#pragma once

#include "gs/native/native_frame.h"

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <emmintrin.h>

namespace ben10::native
{
    // A lock held for a few instructions, taken for every primitive (about
    // 15,000 a VBlank) and wanted by another thread once a VBlank: free, it
    // is one exchange instead of the calls into the C++ library and the
    // system that a std::mutex is on Windows (findings/80 s.5).
    class ShortLock
    {
    public:
        void lock()
        {
            for (uint32_t tries = 0; m_taken.exchange(true, std::memory_order_acquire); ++tries)
            {
                if (tries < 64u)
                    _mm_pause();
                else if (tries < 128u)
                    std::this_thread::yield(); // its holder may not be running
                else
                    std::this_thread::sleep_for(std::chrono::microseconds(50)); // more threads than cores
            }
        }
        void unlock() { m_taken.store(false, std::memory_order_release); }

    private:
        std::atomic<bool> m_taken{false};
    };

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
        ~Recorder() override;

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

        // The renderer's GS memory becomes `vram` (4 MB): a LoadVram command
        // at this point of the frame (the renderer switch, findings/49).
        void recordVramLoad(const uint8_t *vram, size_t bytes);

        // Tools: before the next draw into frame buffer page `triggerPage`,
        // record a Snapshot of the colour buffer at (`page`, `fbw`), once.
        void requestSnapshot(uint32_t triggerPage, uint32_t page, uint32_t fbw);

        const RecorderStats &stats() const { return m_stats; }

    private:
        void recordSnapshot();
        void recordDraw(const GSDrawState &state, uint32_t first, uint32_t count);

        // The mirror (see GS MEMORY above): operations on m_memory, in
        // order, applied by m_mirrorThread.
        struct MirrorOp
        {
            enum class Kind : uint8_t
            {
                Begin,
                Upload,
                Clut,
                TextureFlush,
                WriteVram,
                Sync,
            };
            Kind kind = Kind::Upload;
            GSTransferCommand transfer{};
            GSTex0Reg tex0{};
            GSTexClutReg texclut{};
            GSSyncReason sync{};
            uint32_t psm = 0, base = 0, bw = 0, x = 0, y = 0, value = 0;
            std::vector<uint8_t> data;
        };
        void mirror(MirrorOp &&op);
        void mirrorLoop();
        void waitForMirror() const; // the mirror has applied everything queued
        std::unique_ptr<GSCpuBackend> m_memory; // uploads only (see GS MEMORY above)
        mutable std::mutex m_mirrorLock;
        mutable std::condition_variable m_mirrorCv;
        std::deque<MirrorOp> m_mirrorQueue;
        std::vector<std::vector<uint8_t>> m_mirrorBuffers; // spare upload buffers
        bool m_mirrorBusy = false;
        bool m_mirrorQuit = false;
        std::thread m_mirrorThread;
        mutable ShortLock m_lock;               // m_frame and the snapshot request
        Frame m_frame;
        DrawKey m_lastKey;           // of the draw m_frame ends with
        GSDrawState m_lastState;     // one that gave m_lastKey
        bool m_haveLastKey = false;  // m_frame ends with a draw
        uint32_t m_clutSerial = 0;
        bool m_snapshotArmed = false;
        uint32_t m_snapshotTrigger = 0;
        uint32_t m_snapshotPage = 0;
        uint32_t m_snapshotFbw = 0;
        RecorderStats m_stats;
    };
}

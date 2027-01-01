// pgs_mirror.cpp: paraLLEl-GS (the GS on the GPU) run beside the CPU GS, to compare (D4 step 1) or to show its picture (D4 step 2); findings/27, findings/29.
//
// WHAT IT IS FOR
//   Before the GPU GS can draw the game, it has to draw it like the CPU GS
//   does (the CPU GS is the reference, D4). With BEN10_GS_GPU=mirror, every
//   GIF packet the CPU GS receives also goes to paraLLEl-GS, and at every
//   VBlank paraLLEl-GS scans out a field. Every BEN10_GS_GPU_CHECK_EVERY
//   VBlanks (default 300, 5 s), both GS memories are compared: the
//   displayed frame buffer pixel by pixel (mean difference per channel,
//   share of pixels that differ) and all of GS memory by 8 KB page. With
//   BEN10_GS_GPU_DUMP=<folder>, each check also writes three pictures
//   (.bmp): the GPU's scanout, and the displayed frame buffer as each GS
//   left it. In this mode the game still shows the CPU GS's picture and
//   still reads the CPU GS's memory: the mirror only watches.
//
//   With BEN10_GS_GPU=show (D4 step 2, findings/29), the same mirror also
//   reads paraLLEl-GS's scanout back at every VBlank, and the window shows
//   that picture instead of the CPU GS's (PS2Runtime::setHostFrameSource,
//   PS2Recomp patch 0090). The CPU GS still runs and still answers the
//   game's readbacks and events (D4 step 3 takes that over); checks are off
//   unless BEN10_GS_GPU_CHECK_EVERY asks for them. When no Vulkan device can
//   be used, the window keeps the CPU GS's picture. By default the GPU
//   thread waits for each picture's copy; BEN10_GS_GPU_READBACK=async takes
//   it one VBlank later instead, without waiting (the status line reports
//   the waits).
//
//   With BEN10_GS_GPU=gpu (D4 step 3, findings/31), paraLLEl-GS draws alone:
//   show mode, plus GpuOnlyBackend as the GS frontend's raster backend, so
//   the CPU GS draws nothing and its band threads are not started; GS
//   memory the CPU side has to read is copied from paraLLEl-GS first.
//   This is the default since D4 step 4 (findings/31 s.6): without
//   BEN10_GS_GPU the mode is gpu, and when no Vulkan device works the CPU
//   GS draws instead (logged). BEN10_GS_GPU=cpu keeps paraLLEl-GS off.
//   gs_async_install.cpp asks setUp() (pgs_mirror.h) before it starts the
//   CPU GS's band threads; whichever of the two overrides runs first does
//   the set-up, once.
//
//   In gpu and show modes the picture can be super-sampled and scanned out
//   at twice the PS2's resolution (findings/32): BEN10_GS_SSAA (1-16, off
//   by default), BEN10_GS_HIRES, BEN10_GS_SSAA_TEXTURES (see setUpOnce).
//   GS memory keeps one sample per pixel, so the CPU side reads the same
//   layout. Mirror and record keep the PS2's output so pictures compare.
//
//   With BEN10_GS_GPU=record and BEN10_GS_GPU_RECORD=<file> (findings/30),
//   paraLLEl-GS is not run: the same packets and VBlanks go to a file
//   (format in pgs_view.h), with the CPU GS's memory every
//   BEN10_GS_GPU_CHECK_EVERY VBlanks (default 600), for tools/pgs_compare
//   to replay into both GS without the game. The file is game data.
//
// HOW IT HOOKS IN
//   - The GIF arbiter's output (PS2Runtime::gifArbiter(), set when the
//     runtime starts, before the game overrides): the function that hands
//     each packet to GS::processGIFPacket is wrapped, so the GPU gets the
//     same packets in the same order. Each packet starts with a GIFtag and
//     the CPU GS parses each from its start (gs_frontend.cpp); the tap
//     counts packets that end inside a GIFtag, where paraLLEl-GS (which
//     carries a tag over to the next packet) would read differently.
//   - Not seen by the tap: the runtime's two GIF DMA shortcuts that call
//     the GS directly (PS2Memory::tryProcessNativeGifImageUploadChain and
//     tryProcessNativeGifPackedChain) and its direct GS memory writes
//     (GS::WriteVram, clears). Their counters are logged (findings/27).
//   - The game's VBlank handler (0x0012E5F8, findings/19 s.12, also
//     wrapped by the frame-rate log): the privileged registers (PMODE,
//     DISPFB, DISPLAY...) are copied from the runtime's register block at
//     each VBlank and a scanout is queued.
//
// THREADS
//   paraLLEl-GS and its Vulkan device live on one thread of their own
//   ("GPU GS"). The tap (game thread or the VIF1 worker) and the VBlank
//   hook (game thread) only queue copies. The queue holds at most 64 MB:
//   when the GPU falls further behind, the game waits (logged). A check
//   takes the feed lock, so its CPU snapshot and the GPU queue end at the
//   same packet. In show mode the GPU thread publishes each scanout under a
//   small lock; the window thread takes the newest one (and skips any it
//   missed). The mirror is never torn down (process exit ends it), so
//   no Vulkan teardown runs at exit.
//
// THE RENDERER SWITCH (findings/49)
//   gpu (paraLLEl-GS alone), native (the native renderer) and cpu (the CPU
//   GS) are the renderers a player chooses; the PC Settings menu changes
//   the choice while the game runs. They go through the switch further
//   down (the section "The renderer switch"), which owns the hooks for all
//   three; the comparison modes keep the set-up described above.
//
// THE GS FRONT END ON ITS OWN THREAD (findings/51 s.2)
//   With the switch, the arbiter's process function only copies each
//   packet into a queue; a thread of its own ("GSFrontEnd") hands them to
//   GS::processGIFPacket (and from there to the renderer's recorder) in
//   the same order. The VIF1 worker, which ran the GS front end after
//   every XGKICK (13% of its time in effect-heavy fights, where it was
//   the limit), then only runs VU1. Everything that needs the GS up to
//   date waits for the queue first (sync): the VBlank hook, before the
//   frame is cut and before a renderer switch, and the runtime's GIF DMA
//   fast paths, which write the GS directly (PS2Recomp patch 0111,
//   PS2Memory::setGsSyncHook). BEN10_GS_THREAD=0 processes packets where
//   they arrive, as before.
//
// BUILT ONLY WITH BEN10_PARALLEL_GS=ON (CMakeLists.txt, on by default); at
// run time BEN10_GS_GPU=native (default), gpu, cpu, mirror, show or record.

#include "settings/live_settings.h"
#include "diagnostics/hitch_log.h"
#include "ps2_runtime.h"
#include "game_overrides.h"

#include "gs/pgs_device.h"
#include "gs/pgs_mirror.h"
#if defined(BEN10_HAS_NATIVE_RENDERER)
#include "gs/native/native_install.h"
#include "host/vk_presenter.h"
#endif
#include "gs/pgs_view.h"
#include "ThreadNaming.h"
#include "vu/vblank_slack.h"
#include "runtime/ee_scheduler.h"

#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_draw_source.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ben10::pgs_mirror
{
    constexpr uint32_t kVBlankHandler = 0x0012E5F8u; // the game's VBlank handler (src/diagnostics/frame_rate.cpp)
    constexpr size_t kVramBytes = 4u * 1024u * 1024u;
    constexpr size_t kMaxQueuedBytes = 64u * 1024u * 1024u;
    constexpr uint32_t kReportEvery = 600; // VBlanks between status lines (10 s)

    // One unit of work for the GPU thread.
    struct Item
    {
        enum class Kind
        {
            Gif,
            VBlank,
            Sync, // GPU-only mode: copy paraLLEl-GS's memory out once the work before it is done
            LoadVram, // the renderer switch: paraLLEl-GS's memory becomes `data` (4 MB)
        } kind = Kind::Gif;
        std::vector<uint8_t> *syncOut = nullptr;     // Sync: where the 4 MB go
        std::promise<void> *syncDone = nullptr;      // Sync: set when they are there
        std::vector<uint8_t> data;                   // Gif: the packet; VBlank with a check: the CPU's GS memory
        uint64_t regs[pgs::kPrivilegedCount] = {};   // VBlank: the privileged registers
        uint32_t field = 0;                          // VBlank: CSR.FIELD
        uint64_t number = 0;                         // VBlank: its count since start
        bool check = false;                          // VBlank: compare and dump
    };

    // Counters for the status line.
    struct Stats
    {
        std::atomic<uint64_t> packets{0};
        std::atomic<uint64_t> bytes{0};
        std::atomic<uint64_t> partialPackets{0}; // ended inside a GIFtag
        std::atomic<uint64_t> scanouts{0};
        std::atomic<uint64_t> emptyScanouts{0};
        std::atomic<uint64_t> producerWaits{0};
        std::atomic<uint64_t> shownFrames{0};  // show mode: scanouts handed to the window
        std::atomic<uint64_t> takenFrames{0};  // show mode: frames the window uploaded
        std::atomic<uint64_t> vramSyncs{0};          // GPU-only mode: copies of paraLLEl-GS's memory for the CPU side
        std::atomic<uint64_t> ignoredVramWrites{0};  // GPU-only mode: direct GS memory writes paraLLEl-GS never saw
        std::atomic<uint64_t> readbacks{0};               // scanouts copied back to the CPU
        std::atomic<uint64_t> readbackWaitMicros{0};      // time the GPU thread waited for those copies
        std::atomic<uint64_t> readbackWaitWorstMicros{0}; // the longest such wait
    };

    class Mirror
    {
    public:
        Mirror(PS2Runtime &runtime, bool show, bool asyncReadback, uint32_t checkEvery, std::string dumpDir,
               std::string recordPath, const pgs::Options &quality)
            : m_runtime(runtime), m_show(show), m_asyncReadback(asyncReadback), m_checkEvery(checkEvery),
              m_dumpDir(std::move(dumpDir)), m_recordPath(std::move(recordPath)), m_quality(quality)
        {
            m_readyFuture = m_ready.get_future();
            m_thread = std::thread([this] { run(); });
            m_thread.detach(); // lives until the process exits (see THREADS)
        }

        // Waits until the GPU thread has created (or failed to create) its
        // Vulkan device; true when paraLLEl-GS is running.
        bool waitReady() { return m_readyFuture.get(); }

        // The picture quality in effect (after waitReady()).
        pgs::Options quality() const { return m_quality; }

        // Show mode, on the window thread (PS2Runtime::HostFrameSource):
        // the newest scanout as R,G,B,A bytes, or false when there is none
        // newer than the last one taken.
        bool takeFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height)
        {
            std::lock_guard<std::mutex> lock(m_frameLock);
            if (m_frameSerial == m_takenSerial || m_frame.width == 0 || m_frame.height == 0)
                return false;
            m_takenSerial = m_frameSerial;
            width = m_frame.width;
            height = m_frame.height;
            const size_t bytes = size_t(width) * height * 4u;
            rgba.resize(bytes);
            std::memcpy(rgba.data(), m_frame.rgba.data(), bytes); // R8G8B8A8 words, little-endian: R,G,B,A bytes
            m_stats.takenFrames.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        // The tap, inside the feed lock (see install()).
        void pushGif(const uint8_t *data, uint32_t sizeBytes)
        {
            if (m_failed.load(std::memory_order_relaxed))
                return;
            m_stats.packets.fetch_add(1, std::memory_order_relaxed);
            m_stats.bytes.fetch_add(sizeBytes, std::memory_order_relaxed);
            if (endsInsideTag(data, sizeBytes))
                m_stats.partialPackets.fetch_add(1, std::memory_order_relaxed);
            Item item;
            item.kind = Item::Kind::Gif;
            item.data.assign(data, data + sizeBytes);
            push(std::move(item));
        }

        // The VBlank hook, on the game thread.
        void onVBlank()
        {
            if (m_failed.load(std::memory_order_relaxed))
                return;
            const uint64_t number = ++m_vblanks;
            const GSRegisters &gs = m_runtime.memory().gs();
            Item item;
            item.kind = Item::Kind::VBlank;
            const uint64_t regs[pgs::kPrivilegedCount] = {
                gs.pmode, gs.smode1, gs.smode2, gs.srfsh, gs.synch1, gs.synch2, gs.syncv,
                gs.dispfb1, gs.display1, gs.dispfb2, gs.display2, gs.extbuf, gs.extdata,
                gs.extwrite, gs.bgcolor};
            std::copy(std::begin(regs), std::end(regs), item.regs);
            // SMODE1 is written by the BIOS's SetGsCrt on a PS2, and by the
            // runtime's since PS2Recomp patch 0091 (findings/27 s.9).
            // paraLLEl-GS rejects SMODE1 = 0 ("Unknown video format", no
            // picture), so if it still reads 0 (before the game's SetGsCrt)
            // NTSC is assumed: RC 4, LC 32 (analog), T1248 1, CMOD 2, the
            // fields paraLLEl-GS reads.
            if (item.regs[1] == 0)
                item.regs[1] = 0x4504u;
            item.field = static_cast<uint32_t>((gs.csr.load(std::memory_order_relaxed) >> 13) & 1u); // CSR.FIELD
            item.number = number;
            item.check = m_checkEvery != 0 && number % m_checkEvery == 0;
            if (item.check)
            {
                // Same cut for both: no packet reaches either GS while the
                // lock is held. ReadVram drains the CPU GS's queue
                // (gs_async_backend.cpp) before its memory is copied.
                std::lock_guard<std::mutex> feed(m_feedLock);
                (void)m_runtime.gs().ReadVram(0, 0, 1, 0, 0);
                const uint8_t *vram = m_runtime.memory().getGSVRAM();
                item.data.assign(vram, vram + kVramBytes);
                push(std::move(item));
            }
            else
            {
                push(std::move(item));
            }
            if (number % kReportEvery == 0)
                report();
        }

        std::mutex &feedLock() { return m_feedLock; }

        // The renderer switch (findings/49): paraLLEl-GS takes over from
        // another renderer. Its memory becomes `vram` and its registers the
        // values the GS frontend last saw (`registers`), sent as one A+D
        // packet. Registers that draw or move data (vertex kicks, TRXDIR,
        // HWREG) and the event registers are left out.
        void loadState(const uint8_t *vram, size_t vramBytes, const std::vector<std::pair<uint8_t, uint64_t>> &registers)
        {
            Item load;
            load.kind = Item::Kind::LoadVram;
            load.data.assign(vram, vram + vramBytes);
            push(std::move(load));
            std::vector<uint64_t> words;
            for (const auto &[addr, value] : registers)
            {
                switch (addr)
                {
                case 0x04: case 0x05: case 0x0C: case 0x0D: // XYZF2, XYZ2, XYZF3, XYZ3 (vertex kicks)
                case 0x53: case 0x54:                       // TRXDIR, HWREG
                case 0x60: case 0x61: case 0x62:            // SIGNAL, FINISH, LABEL
                    continue;
                default:
                    words.push_back(value);
                    words.push_back(addr);
                }
            }
            if (words.empty())
                return;
            // GIFtag: NLOOP = registers, EOP, PACKED, NREG 1, REGS = A+D (0xE).
            const uint64_t count = words.size() / 2u;
            std::vector<uint64_t> packet;
            packet.reserve(words.size() + 2u);
            packet.push_back(count | (1ull << 15) | (1ull << 60));
            packet.push_back(0xEull);
            packet.insert(packet.end(), words.begin(), words.end());
            Item item;
            item.kind = Item::Kind::Gif;
            const auto *bytes = reinterpret_cast<const uint8_t *>(packet.data());
            item.data.assign(bytes, bytes + packet.size() * sizeof(uint64_t));
            push(std::move(item));
        }

        // GPU-only mode: paraLLEl-GS's memory after every packet queued so
        // far (blocks until the GPU thread got there). Called from inside the
        // tap (the feed lock is held) or from any other thread.
        void syncVram(std::vector<uint8_t> &out)
        {
            if (m_failed.load(std::memory_order_relaxed))
                return;
            std::promise<void> done;
            std::future<void> ready = done.get_future();
            Item item;
            item.kind = Item::Kind::Sync;
            item.syncOut = &out;
            item.syncDone = &done;
            push(std::move(item));
            hitch_log::Scope timed(hitch_log::Cause::Renderer); // the log's [hitch] lines (findings/77)
            ready.wait();
            m_stats.vramSyncs.fetch_add(1, std::memory_order_relaxed);
        }

        // Packets queued so far: GPU-only mode's backend syncs only when
        // something was drawn since its last copy.
        uint64_t packetsQueued() const { return m_stats.packets.load(std::memory_order_relaxed); }

        void countIgnoredWrite() { m_stats.ignoredVramWrites.fetch_add(1, std::memory_order_relaxed); }

    private:
        // Walks the packet's GIFtags as GS::processGIFPacket does; true when
        // the last tag's data runs past the packet's end.
        static bool endsInsideTag(const uint8_t *data, uint32_t sizeBytes)
        {
            uint32_t offset = 0;
            while (offset + 16u <= sizeBytes)
            {
                uint64_t lo = 0;
                uint64_t hi = 0;
                std::memcpy(&lo, data + offset, 8);
                std::memcpy(&hi, data + offset + 8, 8);
                (void)hi;
                offset += 16u;
                const uint64_t nloop = lo & 0x7FFFu;          // GIFtag NLOOP
                const uint32_t flg = uint32_t(lo >> 58) & 3u;  // FLG: 0 PACKED, 1 REGLIST, 2/3 IMAGE
                uint64_t nreg = (lo >> 60) & 0xFu;             // NREG, 0 means 16
                if (nreg == 0)
                    nreg = 16;
                uint64_t bytes = 0;
                if (flg == 0)
                    bytes = nloop * nreg * 16u;
                else if (flg == 1)
                    bytes = ((nloop * nreg + 1u) / 2u) * 16u; // 64-bit registers, padded to a quadword
                else
                    bytes = nloop * 16u;
                if (offset + bytes > sizeBytes)
                    return true;
                offset += static_cast<uint32_t>(bytes);
            }
            return false;
        }

        void push(Item &&item)
        {
            const size_t size = item.data.size() + sizeof(Item);
            std::unique_lock<std::mutex> lock(m_queueLock);
            if (m_queuedBytes + size > kMaxQueuedBytes && !m_queue.empty())
            {
                m_stats.producerWaits.fetch_add(1, std::memory_order_relaxed);
                hitch_log::Scope timed(hitch_log::Cause::Renderer); // the log's [hitch] lines (findings/77)
                m_spaceFree.wait(lock, [&] {
                    return m_queuedBytes + size <= kMaxQueuedBytes || m_queue.empty() ||
                           m_failed.load(std::memory_order_relaxed);
                });
            }
            m_queuedBytes += size;
            m_queue.push_back(std::move(item));
            m_workReady.notify_one();
        }

        // Record mode (BEN10_GS_GPU=record): the queue goes to a file in the
        // format of pgs_view.h instead of to paraLLEl-GS; no Vulkan at all.
        void runRecorder()
        {
            FILE *file = std::fopen(m_recordPath.c_str(), "wb");
            if (!file)
            {
                std::fprintf(stderr, "[gs-gpu] cannot write the recording %s\n", m_recordPath.c_str());
                m_failed.store(true);
                {
                    std::lock_guard<std::mutex> lock(m_queueLock);
                    m_queue.clear();
                    m_queuedBytes = 0;
                    m_spaceFree.notify_all();
                }
                m_ready.set_value(false);
                return;
            }
            std::fwrite(pgs::kRecordMagic, 1, sizeof(pgs::kRecordMagic), file);
            m_ready.set_value(true);
            for (;;)
            {
                Item item;
                {
                    std::unique_lock<std::mutex> lock(m_queueLock);
                    m_workReady.wait(lock, [&] { return !m_queue.empty(); });
                    item = std::move(m_queue.front());
                    m_queue.pop_front();
                    m_queuedBytes -= std::min(m_queuedBytes, item.data.size() + sizeof(Item));
                    m_spaceFree.notify_all();
                }
                if (item.kind == Item::Kind::Gif)
                {
                    const uint32_t size = static_cast<uint32_t>(item.data.size());
                    std::fwrite(&pgs::kRecordGif, 1, 1, file);
                    std::fwrite(&size, 4, 1, file);
                    std::fwrite(item.data.data(), 1, item.data.size(), file);
                    continue;
                }
                const uint8_t hasVram = item.check && item.data.size() == kVramBytes ? 1u : 0u;
                std::fwrite(&pgs::kRecordVBlank, 1, 1, file);
                std::fwrite(&item.number, 8, 1, file);
                std::fwrite(&item.field, 4, 1, file);
                std::fwrite(item.regs, 8, pgs::kPrivilegedCount, file);
                std::fwrite(&hasVram, 1, 1, file);
                if (hasVram)
                    std::fwrite(item.data.data(), 1, item.data.size(), file);
                m_stats.scanouts.fetch_add(1, std::memory_order_relaxed);
                if (item.number % 60u == 0u)
                    std::fflush(file); // whole seconds survive a stopped run
            }
        }

        void run()
        {
            if (!m_recordPath.empty())
            {
                runRecorder();
                return;
            }
            std::string error;
            auto device = pgs::Device::create(error, m_quality);
            if (!device)
            {
                std::fprintf(stderr, "[gs-gpu] paraLLEl-GS off: %s\n", error.c_str());
                m_failed.store(true);
                {
                    std::lock_guard<std::mutex> lock(m_queueLock);
                    m_queue.clear();
                    m_queuedBytes = 0;
                    m_spaceFree.notify_all();
                }
                m_ready.set_value(false);
                return;
            }
            std::fprintf(stderr, "[gs-gpu] paraLLEl-GS running on %s\n", device->description().c_str());
            m_quality = device->options(); // what the GPU accepted; read after waitReady()
            m_ready.set_value(true);

            std::vector<uint8_t> gpuVram;
            for (;;)
            {
                Item item;
                {
                    std::unique_lock<std::mutex> lock(m_queueLock);
                    m_workReady.wait(lock, [&] { return !m_queue.empty(); });
                    item = std::move(m_queue.front());
                    m_queue.pop_front();
                    m_queuedBytes -= std::min(m_queuedBytes, item.data.size() + sizeof(Item));
                    m_spaceFree.notify_all();
                }
                if (item.kind == Item::Kind::Gif)
                {
                    device->gif(item.data.data(), item.data.size());
                    continue;
                }
                if (item.kind == Item::Kind::Sync)
                {
                    device->readVram(*item.syncOut); // waits for the GPU
                    item.syncDone->set_value();
                    continue;
                }
                if (item.kind == Item::Kind::LoadVram)
                {
                    device->writeVram(item.data.data(), item.data.size());
                    continue;
                }
                device->privileged(item.regs);
                pgs::Frame frame;
                const bool dump = item.check && !m_dumpDir.empty();
                bool shown = false;
                if (m_show && m_asyncReadback && !dump)
                {
                    // The previous field's picture comes out now, this one's
                    // next VBlank (s.3 of findings/29).
                    bool readyValid = false;
                    shown = device->scanoutAsync(item.field, frame, readyValid);
                    if (readyValid)
                    {
                        countReadback(*device);
                        publish(&frame);
                    }
                    else if (!shown)
                    {
                        publish(nullptr); // nothing displayed and no picture in flight: black
                    }
                }
                else
                {
                    shown = device->scanout(item.field, dump || m_show, frame);
                    if (shown && (dump || m_show))
                        countReadback(*device);
                    if (m_show)
                        publish(shown ? &frame : nullptr);
                }
                m_stats.scanouts.fetch_add(1, std::memory_order_relaxed);
                if (!shown)
                    m_stats.emptyScanouts.fetch_add(1, std::memory_order_relaxed);
                if (item.check)
                {
                    device->readVram(gpuVram);
                    compare(item, item.data, gpuVram, shown && dump ? &frame : nullptr);
                }
            }
        }

        void countReadback(const pgs::Device &device)
        {
            const uint64_t waited = device.lastReadbackWaitMicros();
            m_stats.readbacks.fetch_add(1, std::memory_order_relaxed);
            m_stats.readbackWaitMicros.fetch_add(waited, std::memory_order_relaxed);
            uint64_t worst = m_stats.readbackWaitWorstMicros.load(std::memory_order_relaxed);
            while (waited > worst &&
                   !m_stats.readbackWaitWorstMicros.compare_exchange_weak(worst, waited, std::memory_order_relaxed))
            {
            }
        }

        // Show mode, on the GPU thread: hands a scanout to the window. With
        // nothing displayed (both CRT circuits off), a TV shows black: so
        // does the window, at the last size shown.
        void publish(const pgs::Frame *frame)
        {
            std::lock_guard<std::mutex> lock(m_frameLock);
            if (frame)
            {
                m_frame.width = frame->width;
                m_frame.height = frame->height;
                m_frame.rgba = frame->rgba;
                // The window draws the texture with alpha blending; the PS2's
                // CRT output has no alpha, so every pixel is made opaque.
                for (uint32_t &p : m_frame.rgba)
                    p |= 0xFF000000u;
            }
            else
            {
                if (m_frame.width == 0 || m_frame.height == 0)
                {
                    m_frame.width = 640;  // the game's display size (findings/28)
                    m_frame.height = 448;
                }
                m_frame.rgba.assign(size_t(m_frame.width) * m_frame.height, 0xFF000000u);
            }
            ++m_frameSerial;
            m_stats.shownFrames.fetch_add(1, std::memory_order_relaxed);
        }

        void compare(const Item &item, const std::vector<uint8_t> &cpuVram, const std::vector<uint8_t> &gpuVram,
                     const pgs::Frame *scanout)
        {
            const pgs::View cpu = pgs::displayedBuffer(item.regs, cpuVram);
            const pgs::View gpu = pgs::displayedBuffer(item.regs, gpuVram);
            const pgs::Difference d = pgs::compare(cpu, gpu);
            const double n = d.pixels ? double(d.pixels) : 1.0;
            std::fprintf(stderr,
                         "[gs-gpu] check at VBlank %llu: displayed buffer FBP %u PSM 0x%X %ux%u: mean difference "
                         "R %.2f G %.2f B %.2f, pixels differing %.2f%% (by more than 8: %.2f%%); GS memory: %u of "
                         "512 pages differ\n",
                         static_cast<unsigned long long>(item.number), cpu.fbp, cpu.psm, cpu.width, cpu.height,
                         d.meanPerChannel[0], d.meanPerChannel[1], d.meanPerChannel[2],
                         100.0 * double(d.differing) / n, 100.0 * double(d.differingMore) / n,
                         pgs::differentPages(cpuVram, gpuVram));
            if (m_dumpDir.empty())
                return;
            std::error_code ec;
            std::filesystem::create_directories(m_dumpDir, ec);
            const std::string stem = m_dumpDir + "/vblank" + std::to_string(item.number);
            pgs::writeBmp(stem + "_cpu_buffer.bmp", cpu.width, cpu.height, cpu.rgba);
            pgs::writeBmp(stem + "_gpu_buffer.bmp", gpu.width, gpu.height, gpu.rgba);
            if (scanout)
                pgs::writeBmp(stem + "_gpu_scanout.bmp", scanout->width, scanout->height, scanout->rgba);
        }

        void report()
        {
            size_t queued = 0;
            {
                std::lock_guard<std::mutex> lock(m_queueLock);
                queued = m_queuedBytes;
            }
            std::fprintf(stderr,
                         "[gs-gpu] %llu packets (%.1f MB), %llu ending inside a GIFtag; %llu scanouts (%llu with "
                         "nothing displayed); queue %.1f MB, the game waited for the GPU %llu times; runtime "
                         "shortcuts not mirrored: %llu image uploads, %llu packed packets%s\n",
                         static_cast<unsigned long long>(m_stats.packets.load()),
                         double(m_stats.bytes.load()) / (1024.0 * 1024.0),
                         static_cast<unsigned long long>(m_stats.partialPackets.load()),
                         static_cast<unsigned long long>(m_stats.scanouts.load()),
                         static_cast<unsigned long long>(m_stats.emptyScanouts.load()),
                         double(queued) / (1024.0 * 1024.0),
                         static_cast<unsigned long long>(m_stats.producerWaits.load()),
                         static_cast<unsigned long long>(m_runtime.gs().nativeImageUploadCount()),
                         static_cast<unsigned long long>(m_runtime.gs().nativePackedGIFPacketCount()),
                         m_show ? showSummary().c_str() : "");
        }

        std::string showSummary() const
        {
            char text[384];
            const uint64_t readbacks = m_stats.readbacks.load();
            std::snprintf(text, sizeof(text),
                          "; shown: %llu frames scanned out, %llu uploaded by the window; readback (%s): mean wait "
                          "%.2f ms, worst %.2f ms; GPU memory copied for the CPU side %llu times, direct writes not "
                          "seen by the GPU %llu",
                          static_cast<unsigned long long>(m_stats.shownFrames.load()),
                          static_cast<unsigned long long>(m_stats.takenFrames.load()),
                          m_asyncReadback ? "async" : "wait",
                          readbacks ? double(m_stats.readbackWaitMicros.load()) / double(readbacks) / 1000.0 : 0.0,
                          double(m_stats.readbackWaitWorstMicros.load()) / 1000.0,
                          static_cast<unsigned long long>(m_stats.vramSyncs.load()),
                          static_cast<unsigned long long>(m_stats.ignoredVramWrites.load()));
            return text;
        }

        PS2Runtime &m_runtime;
        const bool m_show;
        const bool m_asyncReadback; // show mode: BEN10_GS_GPU_READBACK=async
        const uint32_t m_checkEvery;
        const std::string m_dumpDir;
        const std::string m_recordPath; // record mode: the file
        pgs::Options m_quality;         // set before m_ready, read after it (findings/32)
        std::thread m_thread;
        std::mutex m_feedLock;
        std::mutex m_queueLock;
        std::condition_variable m_workReady;
        std::condition_variable m_spaceFree;
        std::deque<Item> m_queue;
        size_t m_queuedBytes = 0;
        std::atomic<bool> m_failed{false};
        uint64_t m_vblanks = 0; // game thread only
        Stats m_stats;
        std::promise<bool> m_ready;
        std::future<bool> m_readyFuture;
        // Show mode: the newest scanout and its number (GPU thread writes,
        // window thread reads, both under m_frameLock).
        std::mutex m_frameLock;
        pgs::Frame m_frame;
        uint64_t m_frameSerial = 0;
        uint64_t m_takenSerial = 0;
    };

    Mirror *g_mirror = nullptr; // never freed (see THREADS)

    // GPU-only mode (BEN10_GS_GPU=gpu, decision D4 step 3, findings/31):
    // the GS frontend's raster backend when paraLLEl-GS draws everything.
    // The frontend still parses every packet (registers, CSR events, the
    // transfer state) and calls this backend, which draws nothing: the
    // tap has already queued the packet for paraLLEl-GS. What the CPU side
    // must read from GS memory (a local-to-host transfer, GS::ReadVram, a
    // snapshot) is copied from paraLLEl-GS first (Mirror::syncVram) into
    // the runtime's GS memory buffer, and served there by a GSCpuBackend
    // that is never asked to draw. From boot into the first level the game
    // issues no local-to-host transfer at all (findings/31 s.2), so those
    // copies are rare; the status line counts them.
    class GpuOnlyBackend final : public GSRasterBackend
    {
    public:
        explicit GpuOnlyBackend(Mirror &mirror) : m_mirror(mirror) {}

        void Initialize(uint8_t *vram, uint32_t vramSize) override
        {
            m_vram = vram;
            m_vramSize = vramSize;
            m_reader.Initialize(vram, vramSize);
        }
        void Reset() override { m_reader.Reset(); }

        // Drawing, CLUT loads and flushes: paraLLEl-GS's, from the tap.
        void Submit(const GSPrimitiveBatch &) override {}
        void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override {}
        void Flush() override {}
        void TextureFlush() override {}

        void BeginTransfer(const GSTransferCommand &command) override
        {
            // TRXDIR 1 (local to host): the CPU side reads GS memory, so it
            // takes paraLLEl-GS's first. Host to local and local to local:
            // paraLLEl-GS does them from the tap; the reader only tracks
            // the transfer state the frontend may ask about.
            if (command.direction == 1u)
                syncFromGpu();
            m_reader.BeginTransfer(command);
        }
        void UploadImage(const uint8_t *, uint32_t) override {}

        void Sync(GSSyncReason reason) override
        {
            if (reason == GSSyncReason::LocalToHost || reason == GSSyncReason::DebugReadback)
                syncFromGpu();
        }
        PresentationFrame Present(const GSPresentationRequest &) override { return {}; } // the window shows paraLLEl-GS's scanout
        bool ClearFramebuffer(const GSContext &, uint32_t) override
        {
            m_mirror.countIgnoredWrite();
            return false; // not drawn here: the caller's GIF clear (if any) reaches paraLLEl-GS
        }
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            return m_reader.ConsumeLocalToHostBytes(dst, maxBytes);
        }

        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            const_cast<GpuOnlyBackend *>(this)->syncFromGpu();
            return m_reader.ReadVram(psm, base, bw, x, y);
        }
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            // Only the CPU copy changes; paraLLEl-GS never sees it (counted).
            m_mirror.countIgnoredWrite();
            m_reader.WriteVram(psm, base, bw, x, y, value);
        }
        void SnapshotVram(std::vector<uint8_t> &out) const override
        {
            const_cast<GpuOnlyBackend *>(this)->syncFromGpu();
            m_reader.SnapshotVram(out);
        }
        GSTransferSnapshot GetTransferSnapshot() const override { return m_reader.GetTransferSnapshot(); }

    private:
        // paraLLEl-GS's memory into the runtime's buffer, when packets were
        // queued since the last copy.
        void syncFromGpu()
        {
            std::lock_guard<std::mutex> lock(m_syncLock);
            const uint64_t queued = m_mirror.packetsQueued();
            if (queued == m_syncedAt || !m_vram)
                return;
            m_mirror.syncVram(m_copy);
            if (m_copy.size() >= m_vramSize)
                std::memcpy(m_vram, m_copy.data(), m_vramSize);
            m_syncedAt = queued;
        }

        Mirror &m_mirror;
        GSCpuBackend m_reader; // reads and transfers from the runtime's buffer; never draws
        uint8_t *m_vram = nullptr;
        uint32_t m_vramSize = 0;
        std::mutex m_syncLock;
        std::vector<uint8_t> m_copy;
        uint64_t m_syncedAt = ~0ull;
    };
    PS2Runtime::RecompiledFunction g_originalVBlank = nullptr;

    void vblank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_originalVBlank(rdram, ctx, runtime);
        g_mirror->onVBlank();
    }

    // PS2Runtime::HostFrameSource for show mode.
    bool takeFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, void *userData)
    {
        return static_cast<Mirror *>(userData)->takeFrame(rgba, width, height);
    }

    // The set-up for BEN10_GS_GPU's mode; true when paraLLEl-GS draws alone.

    // ---- The renderer switch (findings/49) --------------------------------
    //
    // BEN10_GS_GPU = gpu (paraLLEl-GS, the default), native or cpu chooses
    // the renderer at start; the PC Settings menu's Renderer changes it while
    // the game runs. Each renderer is created the first time it is needed and
    // then kept (their threads live until the process exits): the CPU GS's
    // band backend (gs_async_install.cpp, through a factory), paraLLEl-GS
    // (Mirror and GpuOnlyBackend above) and the native renderer
    // (native_install.h). Hooks installed once, at start, for all three:
    //   - the game's VBlank handler: the original, then a pending switch,
    //     then the active renderer's VBlank work;
    //   - the GIF arbiter: every packet goes to the GS frontend, and also to
    //     paraLLEl-GS while it is the active renderer;
    //   - the window's frame source: the active renderer's picture (the CPU
    //     GS's latched frame for the CPU renderer).
    // A switch, at a VBlank on the game thread, with the feed lock held (no
    // GIF packet in between): GS::setRasterBackend makes the new renderer's
    // backend the frontend's (it copies GS memory out of the old backend into
    // the runtime's GS memory buffer first: PS2Recomp's hand-off format), then
    // the new renderer takes that memory: the CPU GS draws into the buffer
    // itself, paraLLEl-GS gets it and the GS registers' last values
    // (Mirror::loadState, patch 0109), the native renderer gets it as a
    // LoadVram command. What a GPU renderer drew is not in its CPU-side copy
    // (the native renderer keeps only uploads there): the game draws every
    // frame again, so at most one frame shows old contents.
    enum class Renderer : int
    {
        Cpu = 0,
        Gpu = 1,
        Native = 2,
    };

    const char *rendererName(Renderer renderer)
    {
        switch (renderer)
        {
        case Renderer::Cpu: return "the CPU GS";
        case Renderer::Gpu: return "paraLLEl-GS";
        case Renderer::Native: return "the native renderer";
        }
        return "?";
    }

    bool parseRenderer(const char *value, Renderer &out)
    {
#if defined(BEN10_HAS_NATIVE_RENDERER)
        const char *v = (value && *value) ? value : "native";
#else
        const char *v = (value && *value) ? value : "gpu";
#endif
        if (std::strcmp(v, "gpu") == 0)
            out = Renderer::Gpu;
        else if (std::strcmp(v, "native") == 0)
            out = Renderer::Native;
        else if (std::strcmp(v, "cpu") == 0)
            out = Renderer::Cpu;
        else
            return false;
        return true;
    }

    // The GS frontend owns its backend (and deletes it when replaced); the
    // switch keeps its renderers, so the frontend gets one of these, which
    // only forwards.
    class BorrowedBackend final : public GSRasterBackend
    {
    public:
        explicit BorrowedBackend(GSRasterBackend &target) : m_target(target) {}
        void Initialize(uint8_t *vram, uint32_t vramSize) override { m_target.Initialize(vram, vramSize); }
        void Reset() override { m_target.Reset(); }
        void Submit(const GSPrimitiveBatch &batch) override { m_target.Submit(batch); }
        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override { m_target.LoadClut(tex0, texclut); }
        void BeginTransfer(const GSTransferCommand &command) override { m_target.BeginTransfer(command); }
        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override { m_target.UploadImage(data, sizeBytes); }
        void Flush() override { m_target.Flush(); }
        void TextureFlush() override { m_target.TextureFlush(); }
        void Sync(GSSyncReason reason) override { m_target.Sync(reason); }
        PresentationFrame Present(const GSPresentationRequest &request) override { return m_target.Present(request); }
        bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override { return m_target.ClearFramebuffer(context, rgba); }
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            return m_target.ConsumeLocalToHostBytes(dst, maxBytes);
        }
        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            return m_target.ReadVram(psm, base, bw, x, y);
        }
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            m_target.WriteVram(psm, base, bw, x, y, value);
        }
        void SnapshotVram(std::vector<uint8_t> &out) const override { m_target.SnapshotVram(out); }
        GSTransferSnapshot GetTransferSnapshot() const override { return m_target.GetTransferSnapshot(); }

    private:
        GSRasterBackend &m_target;
    };

    CpuBackendFactory g_cpuFactory = nullptr;

    struct Switch
    {
        PS2Runtime *runtime = nullptr;
        Renderer active = Renderer::Cpu;          // game thread
        std::atomic<int> shown{0};                // the active renderer, for the window thread
        std::atomic<int> requested{-1};           // a switch waiting for the next VBlank
        std::unique_ptr<GSRasterBackend> cpu;     // the CPU GS (created when first needed)
        std::unique_ptr<GpuOnlyBackend> gpu;      // paraLLEl-GS's backend, with g_mirror
        bool nativeReady = false;
        std::atomic<bool> gpuFed{false};          // the tap feeds paraLLEl-GS
        std::mutex feed;                          // no GIF packet during a switch
        uint64_t cpuTick = ~0ull;                 // window thread: the CPU frame last latched
        PS2Runtime::RecompiledFunction originalVBlank = nullptr;
    };
    Switch g_switch;

    // The GS front end's thread (see "THE GS FRONT END ON ITS OWN THREAD").
    // Producers: whoever drains the GIF arbiter (the VIF1 worker for VU1's
    // XGKICKs and VIF1 DIRECT, the game thread for GIF DMA); the arbiter
    // already orders them, and each packet is appended under one lock, so
    // the queue keeps that order. Packets are copied (the arbiter's buffer
    // is reused after the call) into one byte buffer per batch: a size
    // word and the packet's source (ps2_draw_source.h) in 16 bytes, then
    // its own, padded to 16.
    class GsFrontEndThread
    {
    public:
        explicit GsFrontEndThread(GS &gs) : m_gs(gs)
        {
            m_thread = std::thread([this] {
                ThreadNaming::SetCurrentThreadName("GSFrontEnd");
                loop();
            });
            m_threadId = m_thread.get_id();
        }

        // Any producer thread: queue a copy. Kept cheap, it runs on the
        // VIF1 worker after every XGKICK (findings/52 s.2): the buffer grows
        // without zero-filling, and the front end is woken only when a
        // batch is worth it (kWakeBytes) or someone waits (sync); otherwise
        // it picks the packets up within kPollMs.
        void push(const uint8_t *data, uint32_t sizeBytes)
        {
            bool wake = false;
            {
                std::lock_guard<std::mutex> lock(m_lock);
                const size_t padded = (size_t(sizeBytes) + 15u) & ~size_t(15u);
                uint8_t *at = m_pending.append(16u + padded);
                std::memcpy(at, &sizeBytes, sizeof(sizeBytes));
                std::memcpy(at + 8u, &ps2_draw_source::tl.packet, sizeof(uint64_t)); // (findings/85)
                std::memcpy(at + 16u, data, sizeBytes);
                ++m_queued;
                wake = m_sleeping && m_pending.size() >= kWakeBytes;
                if (wake)
                    m_sleeping = false; // one wake-up per sleep
            }
            if (wake)
                m_workReady.notify_one();
        }

        // Waits until every packet queued before this call is processed.
        // From the front end's own thread (a backend calling back during a
        // packet) it returns at once: that packet is being processed.
        void sync()
        {
            if (std::this_thread::get_id() == m_threadId)
                return;
            std::unique_lock<std::mutex> lock(m_lock);
            const uint64_t target = m_queued;
            if (m_processed >= target)
                return;
            ++m_syncWaits;
            ++m_waiters;
            if (m_sleeping)
            {
                m_sleeping = false;
                m_workReady.notify_one();
            }
            hitch_log::Scope timed(hitch_log::Cause::GsFrontEnd); // the log's [hitch] lines (findings/77)
            m_doneCv.wait(lock, [&] { return m_processed >= target; });
            --m_waiters;
        }

        static void syncHook(void *self) { static_cast<GsFrontEndThread *>(self)->sync(); }

        uint64_t syncWaits() const { return m_syncWaits; }

    private:
        // A byte buffer that grows without value-initialising (a
        // std::vector's resize zero-fills every packet before the copy).
        class Bytes
        {
        public:
            uint8_t *append(size_t n)
            {
                if (m_size + n > m_capacity)
                {
                    size_t capacity = std::max<size_t>(m_capacity * 2u, 256u << 10);
                    while (capacity < m_size + n)
                        capacity *= 2u;
                    std::unique_ptr<uint8_t[]> grown(new uint8_t[capacity]);
                    if (m_size)
                        std::memcpy(grown.get(), m_data.get(), m_size);
                    m_data = std::move(grown);
                    m_capacity = capacity;
                }
                uint8_t *at = m_data.get() + m_size;
                m_size += n;
                return at;
            }
            const uint8_t *data() const { return m_data.get(); }
            size_t size() const { return m_size; }
            bool empty() const { return m_size == 0; }
            void clear() { m_size = 0; }
            void swap(Bytes &other)
            {
                std::swap(m_data, other.m_data);
                std::swap(m_size, other.m_size);
                std::swap(m_capacity, other.m_capacity);
            }

        private:
            std::unique_ptr<uint8_t[]> m_data;
            size_t m_size = 0;
            size_t m_capacity = 0;
        };

        static constexpr size_t kWakeBytes = 16u << 10; // about 100 small packets
        static constexpr int kPollMs = 1;

        void loop()
        {
            Bytes work;
            for (;;)
            {
                uint64_t count = 0;
                {
                    std::unique_lock<std::mutex> lock(m_lock);
                    while (m_pending.empty())
                    {
                        m_sleeping = true;
                        m_workReady.wait_for(lock, std::chrono::milliseconds(kPollMs));
                        m_sleeping = false;
                    }
                    work.swap(m_pending);
                    m_pending.clear();
                    count = m_queued - m_taken;
                    m_taken = m_queued;
                }
                {
                    // The feed lock: a renderer switch (activate) sees no
                    // packet half processed.
                    std::lock_guard<std::mutex> feed(g_switch.feed);
                    size_t at = 0;
                    while (at + 16u <= work.size())
                    {
                        uint32_t size = 0;
                        std::memcpy(&size, work.data() + at, sizeof(size));
                        std::memcpy(&ps2_draw_source::tl.packet, work.data() + at + 8u, sizeof(uint64_t));
                        const uint8_t *packet = work.data() + at + 16u;
                        if (g_switch.gpuFed.load(std::memory_order_relaxed))
                            g_mirror->pushGif(packet, size);
                        m_gs.processGIFPacket(packet, size);
                        at += 16u + ((size_t(size) + 15u) & ~size_t(15u));
                    }
                }
                work.clear();
                bool waiters = false;
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    m_processed += count;
                    waiters = m_waiters != 0;
                }
                if (waiters)
                    m_doneCv.notify_all();
            }
        }

        GS &m_gs;
        std::thread m_thread;
        std::thread::id m_threadId;
        std::mutex m_lock;
        std::condition_variable m_workReady;
        std::condition_variable m_doneCv;
        Bytes m_pending;
        uint64_t m_queued = 0;    // packets pushed
        uint64_t m_taken = 0;     // packets taken into a batch
        uint64_t m_processed = 0; // packets the GS has processed
        bool m_sleeping = false;
        uint32_t m_waiters = 0;               // threads in sync()
        std::atomic<uint64_t> m_syncWaits{0}; // syncs that had to wait
    };
    // Made once at start (never freed: its thread waits for work until the
    // process ends).
    GsFrontEndThread *g_gsThread = nullptr;

    // paraLLEl-GS for the gpu renderer: show mode, the CPU GS draws nothing.
    // Picture quality from BEN10_GS_SSAA, _HIRES, _SSAA_TEXTURES (see
    // setUpOnce); readback from BEN10_GS_GPU_READBACK.
    bool startGpu(PS2Runtime &runtime)
    {
        if (g_mirror)
            return true;
        bool asyncReadback = false;
        if (const char *readback = std::getenv("BEN10_GS_GPU_READBACK"); readback && std::strcmp(readback, "async") == 0)
            asyncReadback = true;
        pgs::Options quality;
        if (const char *ssaa = std::getenv("BEN10_GS_SSAA"); ssaa && *ssaa)
            quality.superSampling = static_cast<uint32_t>(std::strtoul(ssaa, nullptr, 10));
        quality.highResolution = quality.superSampling >= 4u;
        quality.superSampledTextures = quality.superSampling > 1u;
        if (const char *hires = std::getenv("BEN10_GS_HIRES"); hires && *hires)
            quality.highResolution = std::strcmp(hires, "0") != 0;
        if (const char *tex = std::getenv("BEN10_GS_SSAA_TEXTURES"); tex && *tex)
            quality.superSampledTextures = std::strcmp(tex, "0") != 0;
        if (quality.highResolution && quality.superSampling < 4u)
            quality.superSampling = 4u;
        auto *mirror = new Mirror(runtime, true, asyncReadback, 0u, std::string(), std::string(), quality);
        if (!mirror->waitReady())
            return false; // its thread has ended; the object stays (never freed, see THREADS)
        g_mirror = mirror;
        const pgs::Options q = g_mirror->quality();
        std::fprintf(stderr, "[gs-gpu] paraLLEl-GS ready: %ux super-sampling (BEN10_GS_SSAA), %s resolution (BEN10_GS_HIRES)%s\n",
                     q.superSampling, q.highResolution ? "twice the PS2's" : "the PS2's",
                     q.superSampledTextures ? ", super-sampled render textures" : "");
        return true;
    }

    // Creates `renderer` if it does not exist yet. Game thread.
    bool prepare(Renderer renderer)
    {
        PS2Runtime &runtime = *g_switch.runtime;
        switch (renderer)
        {
        case Renderer::Cpu:
            if (!g_switch.cpu)
                g_switch.cpu = g_cpuFactory ? g_cpuFactory() : std::make_unique<GSCpuBackend>();
            return true;
        case Renderer::Gpu:
            if (!startGpu(runtime))
                return false;
            if (!g_switch.gpu)
                g_switch.gpu = std::make_unique<GpuOnlyBackend>(*g_mirror);
            return true;
        case Renderer::Native:
#if defined(BEN10_HAS_NATIVE_RENDERER)
            if (!g_switch.nativeReady)
                g_switch.nativeReady = native::create(runtime);
            return g_switch.nativeReady;
#else
            std::fprintf(stderr, "[gs] the native renderer is not built (Python 3 was not found at configure)\n");
            return false;
#endif
        }
        return false;
    }

    GSRasterBackend &backendOf(Renderer renderer)
    {
        switch (renderer)
        {
        case Renderer::Gpu: return *g_switch.gpu;
#if defined(BEN10_HAS_NATIVE_RENDERER)
        case Renderer::Native: return native::backend();
#endif
        default: return *g_switch.cpu;
        }
    }

    // How the picture is scaled to the window when BEN10_PRESENT_FILTER is
    // "auto": bilinear for a picture larger than the PS2's.
    bool linearFor(Renderer renderer)
    {
        switch (renderer)
        {
        case Renderer::Gpu:
            return g_mirror && (g_mirror->quality().highResolution || g_mirror->quality().superSampling > 1u);
#if defined(BEN10_HAS_NATIVE_RENDERER)
        case Renderer::Native: return native::wantsLinearFilter();
#endif
        default: return false;
        }
    }

    // Makes `next` the renderer (see the section comment). Game thread, at a
    // VBlank (or at start, `initial`).
    void activate(Renderer next, bool initial)
    {
        PS2Runtime &runtime = *g_switch.runtime;
        const Renderer old = g_switch.active;
        {
            std::lock_guard<std::mutex> feed(g_switch.feed);
#if defined(BEN10_HAS_NATIVE_RENDERER)
            if (!initial && old == Renderer::Native)
                native::setActive(false, nullptr, 0);
#endif
            g_switch.gpuFed.store(false, std::memory_order_relaxed);
            runtime.gs().setRasterBackend(std::make_unique<BorrowedBackend>(backendOf(next)));
            const uint8_t *vram = runtime.memory().getGSVRAM();
            if (next == Renderer::Gpu)
            {
                if (!initial)
                {
                    std::vector<std::pair<uint8_t, uint64_t>> registers;
                    runtime.gs().copyRegisterState(registers);
                    g_mirror->loadState(vram, kVramBytes, registers);
                }
                g_switch.gpuFed.store(true, std::memory_order_relaxed);
            }
#if defined(BEN10_HAS_NATIVE_RENDERER)
            if (next == Renderer::Native)
                native::setActive(true, initial ? nullptr : vram, kVramBytes);
#endif
            g_switch.active = next;
            g_switch.shown.store(static_cast<int>(next), std::memory_order_release);
        }
        // The window's scaling, when the player left it automatic.
        const bool linear = linearFor(next);
        settings::setAutomaticFilter(linear);
        const char *filter = std::getenv("BEN10_PRESENT_FILTER");
        if (!filter || !*filter || std::strcmp(filter, "auto") == 0)
            runtime.setPresentationFilter(linear);
        // One frame of VIF1 slack only with the native renderer, which
        // presents one VBlank late (vblank_slack.h): set between transfers.
        PS2Memory &memory = runtime.memory();
        if (memory.asyncVif1Enabled())
        {
            const bool slack = memory.asyncVif1Decoupled() && vblankSlackOn() && next == Renderer::Native;
            if (slack != memory.asyncVif1VBlankSlack())
            {
                if (!initial)
                    memory.syncVif1(PS2Memory::Vif1SyncReason::Register);
                memory.setAsyncVif1VBlankSlack(slack);
            }
        }
        if (initial)
            std::fprintf(stderr, "[gs] %s draws (BEN10_GS_GPU; the PC Settings menu can change it while the game runs)\n",
                         rendererName(next));
        else
            std::fprintf(stderr, "[gs] the renderer is now %s (was %s; PC Settings)\n", rendererName(next), rendererName(old));
    }

    void switchVBlank(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        g_switch.originalVBlank(rdram, ctx, runtime);
        // The frame is cut (and a switch hands GS state over) with every
        // packet sent so far processed, as when the front end ran where the
        // packets arrived.
        if (g_gsThread)
            g_gsThread->sync();
        const int requested = g_switch.requested.exchange(-1, std::memory_order_acq_rel);
        if (requested >= 0 && static_cast<Renderer>(requested) != g_switch.active)
            activate(static_cast<Renderer>(requested), false);
        switch (g_switch.active)
        {
        case Renderer::Gpu:
            g_mirror->onVBlank();
            break;
#if defined(BEN10_HAS_NATIVE_RENDERER)
        case Renderer::Native:
            native::onVBlank();
            break;
#endif
        default:
            break;
        }
    }

    // The window thread (PS2Runtime::HostFrameSource): the active renderer's
    // newest picture; false when none is newer.
    bool switchFrame(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height, void *)
    {
        switch (static_cast<Renderer>(g_switch.shown.load(std::memory_order_acquire)))
        {
        case Renderer::Gpu:
            return g_mirror && g_mirror->takeFrame(rgba, width, height);
#if defined(BEN10_HAS_NATIVE_RENDERER)
        case Renderer::Native:
            return native::takePicture(rgba, width, height);
#endif
        default:
            break;
        }
        // The CPU GS: its frame latched once per VSync, as the runtime's own
        // host does without a frame source.
        PS2Runtime &runtime = *g_switch.runtime;
        const uint64_t tick = runtime.eeScheduler().currentVSyncTick();
        if (tick == g_switch.cpuTick)
            return false;
        g_switch.cpuTick = tick;
        runtime.gs().latchHostPresentationFrame();
        if (!runtime.gs().copyLatchedHostPresentationFrame(rgba, width, height))
        {
            width = 640; // nothing displayed: black (findings/28: the game's display size)
            height = 448;
            rgba.assign(size_t(width) * height * 4u, 0u);
            for (size_t i = 3; i < rgba.size(); i += 4u)
                rgba[i] = 0xFFu;
            return true;
        }
        return width != 0u && height != 0u && rgba.size() >= size_t(width) * height * 4u;
    }

    // The PC Settings menu's Renderer (game thread): the renderer is made
    // now (a second at most), the switch happens at the next VBlank.
    bool applyRenderer(const std::string &value)
    {
        if (!g_switch.runtime)
            return false; // a comparison mode (mirror, show, record): no switch
        Renderer next;
        if (!parseRenderer(value.c_str(), next) || !prepare(next))
            return false;
        g_switch.requested.store(static_cast<int>(next), std::memory_order_release);
        return true;
    }

    // Start: the renderer BEN10_GS_GPU asks for, or the CPU GS when it cannot
    // run; the hooks above. Always true (the CPU GS's band threads are this
    // switch's, not gs_async_install.cpp's).
    bool startSwitch(PS2Runtime &runtime, Renderer wanted)
    {
        g_switch.runtime = &runtime;
        g_switch.originalVBlank = runtime.lookupFunction(kVBlankHandler);
        if (!g_switch.originalVBlank)
        {
            std::fprintf(stderr, "[gs] the game's VBlank handler was not found: the CPU GS draws, no renderer switch\n");
            g_switch.runtime = nullptr;
            return false;
        }
#if defined(BEN10_HAS_NATIVE_RENDERER)
        native::registerAppliers();
#endif
        Renderer first = wanted;
        if (!prepare(first))
        {
            std::fprintf(stderr, "[gs] %s cannot run: the CPU GS draws the picture (fallback)\n", rendererName(first));
            first = Renderer::Cpu;
            (void)prepare(first);
        }
        runtime.replaceFunction(kVBlankHandler, &switchVBlank);
        GS &gs = runtime.gs();
        const char *gsThread = std::getenv("BEN10_GS_THREAD");
        if (gsThread == nullptr || gsThread[0] != '0')
        {
            g_gsThread = new GsFrontEndThread(gs);
            runtime.memory().setGsSyncHook(&GsFrontEndThread::syncHook, g_gsThread);
            runtime.gifArbiter().setProcessPacketFn(
                [](const uint8_t *data, uint32_t sizeBytes) { g_gsThread->push(data, sizeBytes); });
            std::fprintf(stderr, "[gs] the GS front end runs on its own thread (BEN10_GS_THREAD=0: where packets "
                                 "arrive)\n");
        }
        else
        {
            runtime.gifArbiter().setProcessPacketFn([&gs](const uint8_t *data, uint32_t sizeBytes) {
                std::lock_guard<std::mutex> feed(g_switch.feed);
                if (g_switch.gpuFed.load(std::memory_order_relaxed))
                    g_mirror->pushGif(data, sizeBytes);
                gs.processGIFPacket(data, sizeBytes);
            });
        }
        runtime.setHostFrameSource(&switchFrame, nullptr);
        activate(first, true);
        settings::registerApplier("BEN10_GS_GPU", &applyRenderer);
        // The window's first size: up to twice the PS2's for a larger picture
        // (BEN10_WINDOW and BEN10_FULLSCREEN override it).
        if (first == Renderer::Gpu && g_mirror->quality().highResolution)
            runtime.setHostWindowSize(1280, 896);
#if defined(BEN10_HAS_NATIVE_RENDERER)
        if (first == Renderer::Native && native::wantsLinearFilter())
        {
            const float scale = native::windowScale();
            runtime.setHostWindowSize(int(640 * scale), int(448 * scale));
        }
#endif
        return true;
    }

    bool setUpOnce(PS2Runtime &runtime)
    {
        // native (the default, findings/51: the game's renderer), gpu
        // (paraLLEl-GS draws alone), cpu (the CPU GS draws), mirror (D4 step
        // 1), show (D4 step 2) or record (findings/30); all but native are
        // for comparisons.
        const char *setting = std::getenv("BEN10_GS_GPU");
#if defined(BEN10_HAS_NATIVE_RENDERER)
        const char *mode = (setting && *setting) ? setting : "native";
#else
        const char *mode = (setting && *setting) ? setting : "gpu";
#endif
        // gpu, native, cpu: the renderer switch (findings/49), which the PC
        // Settings menu can change while the game runs.
        if (Renderer wanted; parseRenderer(mode, wanted))
        {
#if !defined(BEN10_HAS_NATIVE_RENDERER)
            if (wanted == Renderer::Native)
            {
                std::fprintf(stderr, "[gs-native] the native renderer is not built (Python 3 was not found at "
                                     "configure): paraLLEl-GS draws\n");
                wanted = Renderer::Gpu;
            }
#endif
            return startSwitch(runtime, wanted);
        }
        // The comparison modes (no renderer switch): the CPU GS draws and
        // reads; paraLLEl-GS watches (mirror), shows its picture (show), or
        // its input is recorded (record).
        const bool mirror = std::strcmp(mode, "mirror") == 0;
        const bool show = std::strcmp(mode, "show") == 0; // the window shows paraLLEl-GS
        const bool record = std::strcmp(mode, "record") == 0;
        if (!mirror && !show && !record)
        {
            std::fprintf(stderr, "[gs-gpu] BEN10_GS_GPU=%s: the CPU GS draws (gpu, the default, native and cpu choose "
                                 "the renderer; mirror, show and record are for comparisons)\n",
                         mode);
            return false;
        }
        std::string recordPath;
        if (record)
        {
            // Record mode (findings/30): the GS's input to a file for
            // tools/pgs_compare; the game's own GS memory every
            // BEN10_GS_GPU_CHECK_EVERY VBlanks (default 600, 10 s).
            if (const char *path = std::getenv("BEN10_GS_GPU_RECORD"); path && *path)
                recordPath = path;
            if (recordPath.empty())
            {
                std::fprintf(stderr, "[gs-gpu] BEN10_GS_GPU=record needs BEN10_GS_GPU_RECORD=<file>\n");
                return false;
            }
        }
        // Checks wait for the GPU and copy both GS memories: on by default
        // only when comparing.
        uint32_t checkEvery = mirror ? 300u : record ? 600u : 0u;
        if (const char *every = std::getenv("BEN10_GS_GPU_CHECK_EVERY"); every && *every)
            checkEvery = static_cast<uint32_t>(std::strtoul(every, nullptr, 10)); // GPU-only: no CPU picture to compare
        std::string dumpDir;
        if (const char *dir = std::getenv("BEN10_GS_GPU_DUMP"); dir && *dir)
            dumpDir = dir;

        g_originalVBlank = runtime.lookupFunction(kVBlankHandler);
        if (!g_originalVBlank)
        {
            std::fprintf(stderr, "[gs-gpu] VBlank handler not found, paraLLEl-GS not installed: the CPU GS draws\n");
            return false;
        }
        // How show mode reads the picture back: "wait" (default: each
        // VBlank's picture, the GPU thread waits for its copy) or "async"
        // (the copy finishes during the next VBlank: no wait, one VBlank
        // later on screen). The status line gives the waits to choose by.
        bool asyncReadback = false;
        if (const char *readback = std::getenv("BEN10_GS_GPU_READBACK"); readback && std::strcmp(readback, "async") == 0)
            asyncReadback = true;
        // Picture quality (findings/32), for the window only: mirror and
        // record keep the PS2's own output so that pictures compare.
        // The default is the PS2's own picture (AGENTS.md s.6: enhancements
        // behind an option). BEN10_GS_SSAA=N (2-16) super-samples; with 4
        // or more the resolution doubles (1280x896 from 640x448) unless
        // BEN10_GS_HIRES=0, and 8 or 16 leave 2 or 4 samples per output
        // pixel for anti-aliasing. Render textures keep their samples unless
        // BEN10_GS_SSAA_TEXTURES=0: the game draws its 3D into a render
        // target and copies it to the displayed buffer, and without them
        // the copy is pixel-doubled (findings/32 s.3).
        pgs::Options quality;
        if (show)
        {
            if (const char *ssaa = std::getenv("BEN10_GS_SSAA"); ssaa && *ssaa)
                quality.superSampling = static_cast<uint32_t>(std::strtoul(ssaa, nullptr, 10));
            quality.highResolution = quality.superSampling >= 4u;
            quality.superSampledTextures = quality.superSampling > 1u;
            if (const char *hires = std::getenv("BEN10_GS_HIRES"); hires && *hires)
                quality.highResolution = std::strcmp(hires, "0") != 0;
            if (const char *tex = std::getenv("BEN10_GS_SSAA_TEXTURES"); tex && *tex)
                quality.superSampledTextures = std::strcmp(tex, "0") != 0;
            if (quality.highResolution && quality.superSampling < 4u)
            {
                std::fprintf(stderr, "[gs-gpu] BEN10_GS_HIRES needs BEN10_GS_SSAA=4 or more: using 4\n");
                quality.superSampling = 4u;
            }
        }
        g_mirror = new Mirror(runtime, show, asyncReadback, checkEvery, dumpDir, recordPath, quality);
        // Waits for the Vulkan device (well under a second) so that the
        // window is only switched to a GPU that works.
        if (!g_mirror->waitReady())
        {
            // No Vulkan device that works (the reason is on the line before):
            // the CPU GS draws, as without paraLLEl-GS.
            std::fprintf(stderr, "[gs-gpu] the CPU GS draws the picture (fallback)\n");
            return false;
        }
        runtime.replaceFunction(kVBlankHandler, &vblank);
        if (show)
        {
            runtime.setHostFrameSource(&takeFrame, g_mirror);
            const pgs::Options q = g_mirror->quality();
            std::fprintf(stderr,
                         "[gs-gpu] picture: %ux super-sampling (BEN10_GS_SSAA), %s resolution (BEN10_GS_HIRES)%s\n",
                         q.superSampling, q.highResolution ? "twice the PS2's" : "the PS2's",
                         q.superSampledTextures ? ", super-sampled render textures" : "");
            // A picture larger than the PS2's, or smoothed by super-sampling,
            // is scaled to the window bilinearly (BEN10_PRESENT_FILTER
            // overrides it, gs_async_install.cpp).
            if (q.highResolution || q.superSampling > 1u)
            {
                runtime.setPresentationFilter(true);
                settings::setAutomaticFilter(true);
            }
            // The window starts at the PS2's 640x448; with twice the
            // resolution it opens at the picture's size (BEN10_WINDOW and
            // BEN10_FULLSCREEN override it, gs_async_install.cpp).
            if (q.highResolution)
                runtime.setHostWindowSize(1280, 896);
        }
        // The tap: the same packets, in the same order, to both GS.
        GS &gs = runtime.gs();
        runtime.gifArbiter().setProcessPacketFn([&gs](const uint8_t *data, uint32_t sizeBytes) {
            std::lock_guard<std::mutex> feed(g_mirror->feedLock());
            g_mirror->pushGif(data, sizeBytes);
            gs.processGIFPacket(data, sizeBytes);
        });
        std::fprintf(stderr, "[gs-gpu] paraLLEl-GS %s; a check every %u VBlanks (BEN10_GS_GPU_CHECK_EVERY, 0 = none)%s%s\n",
                     record ? "not run: recording the GS's input for tools/pgs_compare"
                     : show ? "draws the window (the CPU GS still runs for the game's readbacks)"
                            : "mirror on",
                     checkEvery, dumpDir.empty() ? "" : ", pictures in ", dumpDir.c_str());
        return false; // the CPU GS draws (and starts its band threads)
    }

    void setCpuBackendFactory(CpuBackendFactory factory)
    {
        g_cpuFactory = factory;
    }

    bool setUp(PS2Runtime &runtime)
    {
        static std::once_flag once;
        static bool gpuAlone = false;
        std::call_once(once, [&] { gpuAlone = setUpOnce(runtime); });
        return gpuAlone;
    }

    void apply(PS2Runtime &runtime)
    {
#if defined(BEN10_HAS_NATIVE_RENDERER)
        // The window's Vulkan presenter, for every GS mode (findings/38).
        host::installPresenter(runtime);
#endif
        (void)setUp(runtime);
    }
}

PS2_REGISTER_GAME_OVERRIDE("paraLLEl-GS (BEN10_GS_GPU=gpu, the default; cpu, mirror, show, record)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::pgs_mirror::apply);

// Referenced from the link line (CMakeLists.txt) so that the linker keeps
// this file, whose only other content is the override registration above.
extern "C"
{
    int ben10_pgs_mirror_anchor = 0;
}

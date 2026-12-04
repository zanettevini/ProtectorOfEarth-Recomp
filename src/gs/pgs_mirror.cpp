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
// BUILT ONLY WITH BEN10_PARALLEL_GS=ON (CMakeLists.txt); off at run time
// unless BEN10_GS_GPU=mirror or BEN10_GS_GPU=show.

#include "ps2_runtime.h"
#include "game_overrides.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"

#include "gs/pgs_device.h"

#include <algorithm>
#include <atomic>
#include <chrono>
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
        } kind = Kind::Gif;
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
        std::atomic<uint64_t> readbacks{0};               // scanouts copied back to the CPU
        std::atomic<uint64_t> readbackWaitMicros{0};      // time the GPU thread waited for those copies
        std::atomic<uint64_t> readbackWaitWorstMicros{0}; // the longest such wait
    };

    class Mirror
    {
    public:
        Mirror(PS2Runtime &runtime, bool show, bool asyncReadback, uint32_t checkEvery, std::string dumpDir)
            : m_runtime(runtime), m_show(show), m_asyncReadback(asyncReadback), m_checkEvery(checkEvery),
              m_dumpDir(std::move(dumpDir))
        {
            m_readyFuture = m_ready.get_future();
            m_thread = std::thread([this] { run(); });
            m_thread.detach(); // lives until the process exits (see THREADS)
        }

        // Waits until the GPU thread has created (or failed to create) its
        // Vulkan device; true when paraLLEl-GS is running.
        bool waitReady() { return m_readyFuture.get(); }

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
                m_spaceFree.wait(lock, [&] {
                    return m_queuedBytes + size <= kMaxQueuedBytes || m_queue.empty() ||
                           m_failed.load(std::memory_order_relaxed);
                });
            }
            m_queuedBytes += size;
            m_queue.push_back(std::move(item));
            m_workReady.notify_one();
        }

        void run()
        {
            std::string error;
            auto device = pgs::Device::create(error);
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

        // The displayed frame buffer (the first enabled circuit's DISPFB and
        // DISPLAY), read from a copy of GS memory.
        struct View
        {
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t psm = 0;
            uint32_t fbp = 0;
            std::vector<uint32_t> rgba;
        };

        static View displayedBuffer(const uint64_t (&regs)[pgs::kPrivilegedCount], const std::vector<uint8_t> &vram)
        {
            View view;
            const uint64_t pmode = regs[0];
            const bool circuit2 = (pmode & 1u) == 0 && (pmode & 2u) != 0; // EN1 off, EN2 on
            const uint64_t dispfb = regs[circuit2 ? 9 : 7];
            const uint64_t display = regs[circuit2 ? 10 : 8];
            view.fbp = uint32_t(dispfb & 0x1FFu);          // FBP, in 2048-word pages
            const uint32_t fbw = uint32_t(dispfb >> 9) & 0x3Fu;  // FBW, in 64-pixel units
            view.psm = uint32_t(dispfb >> 15) & 0x1Fu;
            const uint32_t dbx = uint32_t(dispfb >> 32) & 0x7FFu;
            const uint32_t dby = uint32_t(dispfb >> 43) & 0x7FFu;
            const uint32_t magh = uint32_t(display >> 23) & 0xFu;
            const uint32_t magv = uint32_t(display >> 27) & 0x3u;
            const uint32_t dw = uint32_t(display >> 32) & 0xFFFu;
            const uint32_t dh = uint32_t(display >> 44) & 0x7FFu;
            view.width = std::min<uint32_t>((dw + 1u) / (magh + 1u), 2048u);
            view.height = std::min<uint32_t>((dh + 1u) / (magv + 1u), 2048u);
            if (fbw == 0 || view.width == 0 || view.height == 0)
            {
                view.width = view.height = 0;
                return view;
            }
            const uint32_t block = view.fbp * 32u; // 32 blocks of 256 bytes per page
            view.rgba.resize(size_t(view.width) * view.height);
            for (uint32_t y = 0; y < view.height; ++y)
            {
                for (uint32_t x = 0; x < view.width; ++x)
                {
                    const uint32_t px = x + dbx;
                    const uint32_t py = y + dby;
                    uint32_t rgba = 0;
                    if (view.psm == 0x00u || view.psm == 0x01u) // PSMCT32, PSMCT24
                    {
                        const uint32_t addr = GSPSMCT32::addrPSMCT32(block, fbw, px, py) & (kVramBytes - 1u);
                        std::memcpy(&rgba, vram.data() + addr, 4);
                        if (view.psm == 0x01u)
                            rgba |= 0xFF000000u;
                    }
                    else if (view.psm == 0x02u || view.psm == 0x0Au) // PSMCT16, PSMCT16S
                    {
                        const uint32_t addr = (view.psm == 0x02u ? GSPSMCT16::addrPSMCT16(block, fbw, px, py)
                                                                 : GSPSMCT16::addrPSMCT16S(block, fbw, px, py)) &
                                              (kVramBytes - 1u);
                        uint16_t c = 0;
                        std::memcpy(&c, vram.data() + addr, 2);
                        const uint32_t r = (c & 0x1Fu) << 3, g = ((c >> 5) & 0x1Fu) << 3, b = ((c >> 10) & 0x1Fu) << 3;
                        rgba = r | (g << 8) | (b << 16) | ((c & 0x8000u) ? 0xFF000000u : 0u);
                    }
                    view.rgba[size_t(y) * view.width + x] = rgba;
                }
            }
            return view;
        }

        void compare(const Item &item, const std::vector<uint8_t> &cpuVram, const std::vector<uint8_t> &gpuVram,
                     const pgs::Frame *scanout)
        {
            // All of GS memory, by 8 KB page.
            uint32_t differentPages = 0;
            for (size_t page = 0; page < kVramBytes / 8192u; ++page)
            {
                if (std::memcmp(cpuVram.data() + page * 8192u, gpuVram.data() + page * 8192u, 8192u) != 0)
                    ++differentPages;
            }
            const View cpu = displayedBuffer(item.regs, cpuVram);
            const View gpu = displayedBuffer(item.regs, gpuVram);
            double sum[3] = {};
            uint64_t differing = 0;
            uint64_t differingMore = 0;
            const size_t count = cpu.rgba.size();
            for (size_t i = 0; i < count; ++i)
            {
                const uint32_t a = cpu.rgba[i];
                const uint32_t b = gpu.rgba[i];
                int worst = 0;
                for (int c = 0; c < 3; ++c)
                {
                    const int d = std::abs(int((a >> (8 * c)) & 0xFFu) - int((b >> (8 * c)) & 0xFFu));
                    sum[c] += d;
                    worst = std::max(worst, d);
                }
                differing += worst > 0;
                differingMore += worst > 8;
            }
            const double n = count ? double(count) : 1.0;
            std::fprintf(stderr,
                         "[gs-gpu] check at VBlank %llu: displayed buffer FBP %u PSM 0x%X %ux%u: mean difference "
                         "R %.2f G %.2f B %.2f, pixels differing %.2f%% (by more than 8: %.2f%%); GS memory: %u of "
                         "512 pages differ\n",
                         static_cast<unsigned long long>(item.number), cpu.fbp, cpu.psm, cpu.width, cpu.height,
                         sum[0] / n, sum[1] / n, sum[2] / n, 100.0 * double(differing) / n,
                         100.0 * double(differingMore) / n, differentPages);
            if (m_dumpDir.empty())
                return;
            std::error_code ec;
            std::filesystem::create_directories(m_dumpDir, ec);
            const std::string stem = m_dumpDir + "/vblank" + std::to_string(item.number);
            writeBmp(stem + "_cpu_buffer.bmp", cpu.width, cpu.height, cpu.rgba);
            writeBmp(stem + "_gpu_buffer.bmp", gpu.width, gpu.height, gpu.rgba);
            if (scanout)
                writeBmp(stem + "_gpu_scanout.bmp", scanout->width, scanout->height, scanout->rgba);
        }

        // 32-bit uncompressed BMP (opens anywhere); alpha forced opaque.
        static void writeBmp(const std::string &path, uint32_t width, uint32_t height, const std::vector<uint32_t> &rgba)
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
            char text[256];
            const uint64_t readbacks = m_stats.readbacks.load();
            std::snprintf(text, sizeof(text),
                          "; shown: %llu frames scanned out, %llu uploaded by the window; readback (%s): mean wait "
                          "%.2f ms, worst %.2f ms",
                          static_cast<unsigned long long>(m_stats.shownFrames.load()),
                          static_cast<unsigned long long>(m_stats.takenFrames.load()),
                          m_asyncReadback ? "async" : "wait",
                          readbacks ? double(m_stats.readbackWaitMicros.load()) / double(readbacks) / 1000.0 : 0.0,
                          double(m_stats.readbackWaitWorstMicros.load()) / 1000.0);
            return text;
        }

        PS2Runtime &m_runtime;
        const bool m_show;
        const bool m_asyncReadback; // show mode: BEN10_GS_GPU_READBACK=async
        const uint32_t m_checkEvery;
        const std::string m_dumpDir;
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

    void apply(PS2Runtime &runtime)
    {
        // Off (the CPU GS draws the window, the default), mirror (D4 step 1)
        // or show (D4 step 2).
        const char *mode = std::getenv("BEN10_GS_GPU");
        const bool mirror = mode && std::strcmp(mode, "mirror") == 0;
        const bool show = mode && std::strcmp(mode, "show") == 0;
        if (!mirror && !show)
        {
            std::fprintf(stderr, "[gs-gpu] built with paraLLEl-GS; BEN10_GS_GPU=mirror runs it beside the CPU GS, "
                                 "BEN10_GS_GPU=show also shows its picture\n");
            return;
        }
        // Checks wait for the GPU and copy both GS memories: on by default
        // only when comparing.
        uint32_t checkEvery = mirror ? 300u : 0u;
        if (const char *every = std::getenv("BEN10_GS_GPU_CHECK_EVERY"); every && *every)
            checkEvery = static_cast<uint32_t>(std::strtoul(every, nullptr, 10));
        std::string dumpDir;
        if (const char *dir = std::getenv("BEN10_GS_GPU_DUMP"); dir && *dir)
            dumpDir = dir;

        g_originalVBlank = runtime.lookupFunction(kVBlankHandler);
        if (!g_originalVBlank)
        {
            std::fprintf(stderr, "[gs-gpu] VBlank handler not found, mirror not installed\n");
            return;
        }
        // How show mode reads the picture back: "wait" (default: each
        // VBlank's picture, the GPU thread waits for its copy) or "async"
        // (the copy finishes during the next VBlank: no wait, one VBlank
        // later on screen). The status line gives the waits to choose by.
        bool asyncReadback = false;
        if (const char *readback = std::getenv("BEN10_GS_GPU_READBACK"); readback && std::strcmp(readback, "async") == 0)
            asyncReadback = true;
        g_mirror = new Mirror(runtime, show, asyncReadback, checkEvery, dumpDir);
        // Waits for the Vulkan device (well under a second) so that the
        // window is only switched to a GPU that works.
        if (!g_mirror->waitReady())
        {
            std::fprintf(stderr, "[gs-gpu] the CPU GS keeps drawing the window\n");
            return;
        }
        runtime.replaceFunction(kVBlankHandler, &vblank);
        if (show)
            runtime.setHostFrameSource(&takeFrame, g_mirror);

        // The tap: the same packets, in the same order, to both GS.
        GS &gs = runtime.gs();
        runtime.gifArbiter().setProcessPacketFn([&gs](const uint8_t *data, uint32_t sizeBytes) {
            std::lock_guard<std::mutex> feed(g_mirror->feedLock());
            g_mirror->pushGif(data, sizeBytes);
            gs.processGIFPacket(data, sizeBytes);
        });
        std::fprintf(stderr, "[gs-gpu] paraLLEl-GS %s; a check every %u VBlanks (BEN10_GS_GPU_CHECK_EVERY, 0 = none)%s%s\n",
                     show ? "draws the window (the CPU GS still runs for the game's readbacks)" : "mirror on",
                     checkEvery, dumpDir.empty() ? "" : ", pictures in ", dumpDir.c_str());
    }
}

PS2_REGISTER_GAME_OVERRIDE("paraLLEl-GS mirror / show (BEN10_GS_GPU=mirror|show)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::pgs_mirror::apply);

// Referenced from the link line (CMakeLists.txt) so that the linker keeps
// this file, whose only other content is the override registration above.
extern "C"
{
    int ben10_pgs_mirror_anchor = 0;
}

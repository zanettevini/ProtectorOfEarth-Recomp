// native_install.cpp: runs the native renderer in the game, BEN10_GS_GPU=native (decision D19).
//
// HOW IT HOOKS IN (through the renderer switch, pgs_mirror.cpp, findings/49)
//   - While it is the active renderer the recorder is the GS frontend's
//     backend: PS2Recomp's GS frontend parses the GIF stream as before and
//     hands it every primitive, upload and CLUT load (native_recorder.h).
//   - The switch's wrapper of the game's VBlank handler (0x0012E5F8) calls
//     onVBlank(), which takes the work recorded since the last VBlank, with
//     the CRT registers, to the renderer's thread.
//   - On activation the renderer first takes GS memory as the previous
//     renderer left it (a LoadVram command); its surfaces start again.
//   - The renderer's thread owns the Vulkan device (Granite's thread 0):
//     it draws each VBlank's work, presents the CRT output and hands the
//     picture to the window through PS2Runtime::setHostFrameSource (patch
//     0090).
//
// OPTIONS (environment, read when the renderer starts; the PC Settings menu
// changes the scale, super-sampling, mip bias, anti-flicker and full colour
// while the game runs, findings/41, 49)
//   BEN10_NATIVE_SCALE=<factor>   resolution as a multiple of the PS2's
//                                 (default 1; 2.5 gives 1600x1120, 3 gives
//                                 1920x1344)
//   BEN10_NATIVE_SCALE=screen     the picture drawn at the size it is
//                                 shown: the window's picture area, which
//                                 the presenter reports (1920x1080 in a
//                                 1080p screen in 16:9, 1440x1080 in 4:3),
//                                 so it reaches the screen pixel for pixel;
//                                 follows the window when it changes
//                                 (findings/43)
//   BEN10_NATIVE_SSAA=smaa        light anti-aliasing: the finished picture's
//                                 edges smoothed (edge_smoother.h)
//   BEN10_NATIVE_SSAA=<n>         anti-aliasing: drawn at n times the scale,
//                                 n x n samples averaged per pixel (2-4)
//   BEN10_NATIVE_MIP_BIAS=<n>|auto  mip levels added to the GS's choice
//                                 (auto: -log2 of the scale, sharper
//                                 textures at higher resolutions)
//   BEN10_NATIVE_SCALE_FROM=<V>   tools: 1x until VBlank V, then the
//                                 options above; or a file's name: 1x until
//                                 it is written, then the "scale ssaa bias"
//                                 it holds, each time it changes (slow
//                                 GPUs, Linux tests)
//   BEN10_NATIVE_PIXEL=x,y        tools: every 300 VBlanks, the draws over
//                                 that pixel of their buffer, with their
//                                 state ([gs-native-pixel] lines)
//   BEN10_NATIVE_READBACK=async   the picture is copied back without
//                                 waiting for the GPU (one VBlank later)
//   BEN10_NATIVE_SHARP=0          the game's two-line anti-flicker merge
//                                 (both CRT circuits); unset or 1: one
//                                 circuit, the default since 2026-12-18
//   BEN10_NATIVE_PIPELINE_CACHE=0 no pipeline-cache.bin (the pipelines of
//                                 earlier runs and the driver's cache of
//                                 them, pipeline_store.h, findings/75)
//   BEN10_NATIVE_PIPELINES_AHEAD=0  no pipelines compiled ahead of time
//                                 while the game starts (findings/75)
//   BEN10_NATIVE_FULL_COLOUR=1    the 16-bit display buffer keeps full
//                                 colour (no dithering)
//   BEN10_NATIVE_PRESENT=readback the picture is copied back to the CPU
//                                 and uploaded again, as before findings/37
//                                 (default: shown straight from the GPU
//                                 when the window's Vulkan presenter can
//                                 import it, unless the last run died
//                                 trying: see kTrialFile; =gpu tries it
//                                 anyway)
//   BEN10_SMOOTH_NAMES=0          without the meshes' names (findings/85), to compare
//   BEN10_SMOOTH_MOTION=<n>|max   pictures between the game's frames, at
//                                 most n a second (max: as many as the PC
//                                 draws or the display takes); 0 or unset:
//                                 the game's frames only (findings/82)
//   Defaults: the PS2's picture (AGENTS.md s.6).
//
// SMOOTH MOTION (findings/82)
//   With the option on this thread draws two things: each VBlank's work, as
//   always and always first, and in the time between pictures of the last
//   game frames part of the way from one to the next (drawSmooth). A
//   picture is only drawn when the window has taken the one before, so the
//   display sets the pace with vertical sync and no picture is wasted.
//
// THREADS
//   At most kMaxQueued VBlanks wait for the renderer; past that the game
//   waits (counted in the status line), so it never runs further ahead of
//   the picture than that.
//
// PRESENTATION STRAIGHT FROM THE GPU (findings/37, findings/38 s.4)
//   The window's Vulkan presenter (src/host/vk_presenter.cpp, its own
//   device) asks, once this renderer exists, whether pictures may go to it
//   straight from GPU memory (decideSharing: both devices can export and
//   import, the same GPU, no BEN10_NATIVE_PRESENT=readback, no two runs in
//   a row that stopped while trying, presentation_trial.h). When they may, the renderer stops copying pictures
//   back: each picture goes into one of kSharedSlots images
//   (Renderer::presentShared) that the presenter imports and draws. A slot
//   is in one of four states, all under m_pictureLock:
//     Free       the renderer may draw into it (nothing to wait for);
//     Published  holds the newest picture, not yet taken by the presenter;
//     Displayed  the presenter draws it (renderer must not touch it);
//     Released   the presenter stopped drawing it and gave back a done
//                semaphore: the renderer's next copy into it waits for it.
//   With three slots one is always Free or Released (one Displayed, one
//   Published at most). A Published picture the presenter never took is
//   replaced by a newer one (its semaphore closed, its new memory kept for
//   the slot's next picture). When anything fails the renderer goes back
//   to copying pictures back, with a log line saying why.

#include "gs/native/native_install.h"
#include "diagnostics/hitch_log.h"
#include "settings/live_settings.h"

#include "host/vk_presenter.h"

#include "gs/native/motion_worker.h"
#include "gs/native/native_recorder.h"
#include "gs/native/native_renderer.h"
#include "gs/native/presentation_trial.h"

#include "ps2_runtime.h"
#include "ThreadNaming.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_shutdown.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// PS2Recomp's window loop (ps2_runtime.cpp, patch 0128): the most turns a second.
extern std::atomic<uint32_t> g_ps2HostLoopsPerSecond;

namespace ben10::native
{
    namespace
    {
        constexpr size_t kMaxQueued = 3;                 // VBlanks waiting for the renderer
        constexpr uint64_t kReportEvery = 600;           // VBlanks between status lines (10 s)
        constexpr double kSmoothPatience = 0.05;         // without a picture between frames (nextWork)

        struct Job
        {
            std::unique_ptr<Frame> frame;
            uint64_t regs[15] = {};
            uint64_t number = 0;
            double time = 0.0;        // the VBlank, motionSeconds()
            bool presentLate = false; // the VIF1 slack was on (vblank_slack.h): show the previous VBlank's registers
        };

        class Installation final : public host::SharedPictureSource
        {
        public:
            Installation(PS2Runtime &runtime, Recorder &recorder, const RendererOptions &options)
                : m_runtime(runtime), m_recorder(recorder), m_options(options)
            {
                m_readyFuture = m_ready.get_future();
                m_thread = std::thread([this] {
                    ThreadNaming::SetCurrentThreadName("NativeRenderer"); // for profilers (BEN10_PROFILE_THREAD)
                    run();
                });
                m_thread.detach(); // lives until the process exits, as the paraLLEl-GS thread
            }

            bool waitReady() { return m_readyFuture.get(); }

            // The VBlank hook, on the game thread.
            void onVBlank()
            {
                if (m_failed)
                    return;
                Job job;
                job.number = ++m_vblanks;
                job.time = motionSeconds();
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    if (!m_free.empty())
                    {
                        job.frame = std::move(m_free.back());
                        m_free.pop_back();
                    }
                }
                if (!job.frame)
                    job.frame = std::make_unique<Frame>();
                m_recorder.takeFrame(*job.frame);
                job.frame->vblank = job.number;
                job.presentLate = m_runtime.memory().asyncVif1VBlankSlack();
                const GSRegisters &gs = m_runtime.memory().gs();
                const uint64_t regs[15] = {gs.pmode,   gs.smode1,   gs.smode2,  gs.srfsh,    gs.synch1,
                                           gs.synch2,  gs.syncv,    gs.dispfb1, gs.display1, gs.dispfb2,
                                           gs.display2, gs.extbuf,  gs.extdata, gs.extwrite, gs.bgcolor};
                std::copy(std::begin(regs), std::end(regs), job.regs);
                {
                    std::unique_lock<std::mutex> lock(m_lock);
                    if (m_queue.size() >= kMaxQueued)
                    {
                        ++m_gameWaits;
                        hitch_log::Scope timed(hitch_log::Cause::Renderer); // the log's [hitch] lines (findings/77)
                        m_spaceFree.wait(lock, [&] { return m_queue.size() < kMaxQueued; });
                    }
                    m_queue.push_back(std::move(job));
                    m_queued.fetch_add(1u, std::memory_order_release);
                }
                m_workReady.notify_one();
            }

            // The window thread (PS2Runtime::HostFrameSource): the newest
            // picture, or false when there is none newer.
            bool takePicture(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height)
            {
                std::lock_guard<std::mutex> lock(m_pictureLock);
                if (m_pictureSerial == m_takenSerial || m_picture.width == 0u)
                    return false;
                m_takenSerial = m_pictureSerial;
                width = m_picture.width;
                height = m_picture.height;
                rgba.resize(size_t(width) * height * 4u);
                std::memcpy(rgba.data(), m_picture.rgba.data(), rgba.size()); // R8G8B8A8 words: R,G,B,A bytes
                return true;
            }

            // ---- host::SharedPictureSource (window thread) ----

            bool decideSharing(const SharedDevice &presenter, bool &decided) override
            {
                decided = false;
                if (!m_rendererReady.load(std::memory_order_acquire))
                    return false; // asked again with the next frame
                decided = true;
                std::string why;
                if (!m_gpuWanted)
                    why = "BEN10_NATIVE_PRESENT=readback";
                else if (!m_sharedDevice.available)
                    why = "the native renderer's Vulkan device cannot export memory and semaphores";
                else if (!presenter.available)
                    why = "the presenter's Vulkan device cannot import memory and semaphores";
                else if (std::memcmp(presenter.uuid, m_sharedDevice.uuid, sizeof(presenter.uuid)) != 0)
                    why = "the window's presenter and the native renderer run on different GPUs";
                else if (!m_gpuForced && !m_trial.allowed())
                    why = std::string("the last runs stopped while trying presentation from the GPU; slower. Delete ") +
                          kTrialFile + " or set BEN10_NATIVE_PRESENT=gpu to try again";
                if (!why.empty())
                {
                    std::fprintf(stderr, "[gs-native] presentation: copied back to the CPU (%s)\n", why.c_str());
                    m_gpuPath.store(-1, std::memory_order_release);
                    return false;
                }
                // The marker stays until enough pictures were shown or the
                // window closes: a driver crash meanwhile leaves it
                // (findings/37 s.6, 74).
                m_trial.start();
                std::fprintf(stderr, "[gs-native] presentation: straight from the GPU (the renderer's images drawn by "
                                     "the window's Vulkan presenter, no copy back; BEN10_NATIVE_PRESENT=readback "
                                     "turns it off)\n");
                m_gpuPath.store(1, std::memory_order_release);
                return true;
            }

            int takeShared(uint32_t &slot, SharedPicture &picture) override
            {
                std::lock_guard<std::mutex> lock(m_pictureLock);
                if (!m_active.load(std::memory_order_acquire))
                    return 0; // another renderer draws (the PC Settings menu): pixels from the frame source
                if (!m_gpuNewest)
                    return 0; // the newest picture is pixels (nothing displayed: black)
                if (m_publishedSlot < 0)
                    return 1;
                slot = uint32_t(m_publishedSlot);
                picture = m_sharedPictures[slot];
                m_sharedPictures[slot] = SharedPicture{};
                m_publishedSlot = -1;
                m_slotState[slot] = SlotState::Displayed;
                if (++m_gpuShown == kTrialPictures && m_trial.passed())
                {
                    std::fprintf(stderr, "[gs-native] presentation from the GPU: %u pictures shown, trial passed\n",
                                 kTrialPictures);
                }
                if (m_smoothRate.load(std::memory_order_relaxed) != 0)
                    m_workReady.notify_one(); // the next picture may be drawn
                return 2;
            }

            // Smooth Motion: the window shows a picture as soon as it is
            // there instead of looking for one now and then.
            void waitForPicture(uint32_t milliseconds) override
            {
                if (m_smoothRate.load(std::memory_order_relaxed) == 0 || !m_active.load(std::memory_order_acquire))
                    return;
                std::unique_lock<std::mutex> lock(m_pictureLock);
                m_pictureReady.wait_for(lock, std::chrono::milliseconds(milliseconds), [this] { return notTaken(); });
            }

            void releaseShared(uint32_t slot, intptr_t doneHandle) override
            {
                std::lock_guard<std::mutex> lock(m_pictureLock);
                if (slot >= kSharedSlots)
                {
                    host::closeSharedHandle(doneHandle);
                    return;
                }
                host::closeSharedHandle(m_doneHandles[slot]); // none expected
                m_doneHandles[slot] = doneHandle;
                m_slotState[slot] = SlotState::Released;
            }

            void sharingFailed(const std::string &why) override
            {
                std::fprintf(stderr, "[gs-native] presentation from the GPU failed (%s): copied back to the CPU from now\n",
                             why.c_str());
                m_gpuPath.store(-1, std::memory_order_release);
            }

            void presenterStopping() override
            {
                // The window closes before enough pictures were shown: no
                // crash, so no marker (findings/74).
                m_trial.passed();
                closing();
            }

            // The program ends normally (the window's presenter, then a
            // shutdown hook for the runs without it): main() leaves with
            // std::_Exit, so the renderer is never destroyed. Once or more.
            void closing()
            {
                if (Renderer *renderer = m_renderer.load(std::memory_order_acquire))
                    renderer->closing();
            }

        private:
            // Written (in the working folder) when presentation from the
            // GPU starts; removed after kTrialPictures pictures or when the
            // window closes.
            static constexpr const char *kTrialFile = "gpu-presentation-trial.txt";
            static constexpr uint32_t kTrialPictures = 300;

            enum class SlotState
            {
                Free,
                Published,
                Displayed,
                Released,
            };

            // Renderer thread: the picture into a shared image. False when
            // the readback path has to run instead (`nothingShown`: nothing
            // was displayed, which the readback path shows as black).
            bool presentGpu(std::unique_ptr<Renderer> &renderer, const uint64_t (&regs)[15], bool &nothingShown)
            {
                nothingShown = false;
                int slot = -1;
                intptr_t done = -1;
                {
                    std::lock_guard<std::mutex> lock(m_pictureLock);
                    for (int i = 0; i < int(kSharedSlots) && slot < 0; ++i)
                        if (m_slotState[i] == SlotState::Free || m_slotState[i] == SlotState::Released)
                            slot = i;
                    if (slot < 0)
                        return false; // cannot happen with three slots
                    done = m_doneHandles[slot]; // Released: the presenter's last read, waited for below
                    m_doneHandles[slot] = -1;
                    m_slotState[slot] = SlotState::Free;
                }
                SharedPicture picture;
                bool failed = false;
                if (!renderer->presentShared(regs, uint32_t(slot), done, picture, failed))
                {
                    if (failed)
                    {
                        std::fprintf(stderr, "[gs-native] the renderer could not share its picture with the "
                                             "presenter: copied back to the CPU from now\n");
                        m_gpuPath.store(-1, std::memory_order_release);
                        return false;
                    }
                    nothingShown = true;
                    return false;
                }
                std::lock_guard<std::mutex> lock(m_pictureLock);
                if (m_gpuPath.load(std::memory_order_acquire) < 0)
                {
                    // The presenter gave up meanwhile: nobody will import it.
                    host::closeSharedHandle(picture.memoryHandle);
                    host::closeSharedHandle(picture.readyHandle);
                    return false;
                }
                if (m_publishedSlot >= 0)
                {
                    // The window never took the previous picture: dropped.
                    // A new image's memory is kept for that slot's next
                    // picture (the window has not imported it).
                    SharedPicture &old = m_sharedPictures[m_publishedSlot];
                    host::closeSharedHandle(old.readyHandle);
                    if (old.newImage)
                    {
                        host::closeSharedHandle(m_keptMemory[m_publishedSlot].memoryHandle);
                        m_keptMemory[m_publishedSlot] = old;
                    }
                    old = SharedPicture{};
                    m_slotState[m_publishedSlot] = SlotState::Free;
                    ++m_gpuDropped;
                }
                SharedPicture &kept = m_keptMemory[slot];
                if (kept.newImage)
                {
                    if (!picture.newImage && kept.width == picture.width && kept.height == picture.height)
                    {
                        picture.newImage = true;
                        picture.memoryHandle = kept.memoryHandle;
                        picture.memorySize = kept.memorySize;
                    }
                    else
                        host::closeSharedHandle(kept.memoryHandle);
                    kept = SharedPicture{};
                }
                m_sharedPictures[slot] = picture;
                m_slotState[slot] = SlotState::Published;
                m_publishedSlot = slot;
                m_gpuNewest = true;
                ++m_gpuPresented;
                m_pictureReady.notify_one();
                return true;
            }

            void run()
            {
                std::string error;
                std::unique_ptr<Renderer> renderer = Renderer::create(m_options, error);
                if (!renderer)
                {
                    std::fprintf(stderr, "[gs-native] no native renderer: %s\n", error.c_str());
                    m_failed = true;
                    m_ready.set_value(false);
                    return;
                }
                std::fprintf(stderr, "[gs-native] native renderer on %s\n", renderer->description().c_str());
                m_sharedDevice = renderer->sharedDevice(); // the presenter checks it (decideSharing)
                m_renderer.store(renderer.get(), std::memory_order_release); // lives until the process ends
                m_rendererReady.store(true, std::memory_order_release);
                m_ready.set_value(true);

                Picture picture;
                for (;;)
                {
                    applySmooth(*renderer);
                    Job job;
                    double pictureTime = 0.0;
                    if (!nextWork(*renderer, job, pictureTime))
                    {
                        uint64_t regs[15];
                        if (renderer->drawSmooth(pictureTime, regs))
                        {
                            show(renderer, regs, picture);
                            m_lastSmooth = motionSeconds();
                            m_havePresented = false; // the next VBlank shown as it is is another picture
                        }
                        continue;
                    }
                    m_spaceFree.notify_all();
                    // A VBlank with no new work and the same CRT registers
                    // shows the same picture: no presentation (or copy
                    // back) for it. The game draws at 30 fps, so about every
                    // other VBlank.
                    const bool changed = !job.frame->empty() || !m_havePresented ||
                                         std::memcmp(job.regs, m_presentedRegs, sizeof(m_presentedRegs)) != 0 ||
                                         (job.presentLate && std::memcmp(job.regs, m_previousRegs, sizeof(m_previousRegs)) != 0);
                    const uint64_t(&shownRegs)[15] = job.presentLate ? m_previousRegs : job.regs;
                    if (m_smoothOn)
                        renderer->smoothVBlank(shownRegs, job.time);
                    renderer->execute(*job.frame);
                    if (job.number % kReportEvery == 0u)
                        m_reportPending = true; // printed with the next picture
                    if (!m_smoothOn || !renderer->smoothing())
                        m_lastSmooth = motionSeconds();
                    else if (motionSeconds() - m_lastSmooth < kSmoothPatience)
                    {
                        // The pictures come from drawSmooth(). A PC that has
                        // no time left for any shows the game's own instead.
                        std::memcpy(m_previousRegs, job.regs, sizeof(m_previousRegs));
                        report(*renderer, job.number);
                        recycle(std::move(job.frame));
                        continue;
                    }
                    if (!changed)
                    {
                        ++m_presentsSkipped;
                        // Async readback: the picture still in flight is the
                        // newest; it goes to the window now.
                        if (m_options.asyncReadback && m_gpuPath.load(std::memory_order_acquire) != 1 &&
                            renderer->takePending(picture))
                            publish(picture);
                        recycle(std::move(job.frame));
                        continue;
                    }
                    std::memcpy(m_presentedRegs, job.regs, sizeof(m_presentedRegs));
                    m_havePresented = true;
                    // One VBlank late with the VIF1 slack (vblank_slack.h):
                    // the previous VBlank's registers, after this VBlank's
                    // work (the rest of that frame) has been drawn.
                    show(renderer, shownRegs, picture);
                    std::memcpy(m_previousRegs, job.regs, sizeof(m_previousRegs));
                    report(*renderer, job.number);
                    recycle(std::move(job.frame));
                }
            }

            // The picture of the CRT registers `regs`, to the window.
            void show(std::unique_ptr<Renderer> &renderer, const uint64_t (&regs)[15], Picture &picture)
            {
                bool nothingShown = false;
                if (m_gpuPath.load(std::memory_order_acquire) == 1 && presentGpu(renderer, regs, nothingShown))
                    return;
                if (!nothingShown && renderer->present(regs, picture))
                {
                    publish(picture);
                    return;
                }
                if (!nothingShown && m_options.asyncReadback)
                    return; // no picture yet is not "nothing displayed"
                std::lock_guard<std::mutex> lock(m_pictureLock);
                // Nothing displayed: a TV shows black.
                if (m_picture.width == 0u)
                {
                    m_picture.width = 640u;
                    m_picture.height = 448u;
                }
                m_picture.rgba.assign(size_t(m_picture.width) * m_picture.height, 0xFF000000u);
                ++m_pictureSerial;
                m_gpuNewest = false;
            }

            // ---- Smooth Motion (findings/82) ----

            void applySmooth(Renderer &renderer)
            {
                const int rate = m_smoothRate.load(std::memory_order_acquire);
                if (rate == m_smoothApplied)
                    return;
                m_smoothApplied = rate;
                m_smoothOn = rate != 0;
                m_nextPicture = 0.0;
                m_reported = m_lastSmooth = motionSeconds();
                renderer.setSmooth(m_smoothOn, [](void *self) { static_cast<Installation *>(self)->m_workReady.notify_one(); },
                                   this);
                if (rate == 0)
                    std::fprintf(stderr, "[smooth] off\n");
                else if (rate < 0)
                    std::fprintf(stderr, "[smooth] pictures between the game's frames, as many as can be shown "
                                         "(BEN10_SMOOTH_MOTION)\n");
                else
                    std::fprintf(stderr, "[smooth] pictures between the game's frames, up to %d a second "
                                         "(BEN10_SMOOTH_MOTION)\n", rate);
            }

            // The window has not taken the last picture yet (m_pictureLock held).
            bool notTaken() const { return m_gpuNewest ? m_publishedSlot >= 0 : m_pictureSerial != m_takenSerial; }

            bool pictureWaiting()
            {
                std::lock_guard<std::mutex> lock(m_pictureLock);
                return notTaken();
            }

            // Waits for a VBlank's work (true: in `job`) or for the time of
            // the next picture between frames (false: `pictureTime`). A
            // VBlank's work always goes first, so the game never waits for
            // pictures.
            bool nextWork(Renderer &renderer, Job &job, double &pictureTime)
            {
                std::unique_lock<std::mutex> lock(m_lock);
                for (;;)
                {
                    if (!m_queue.empty())
                    {
                        job = std::move(m_queue.front());
                        m_queue.pop_front();
                        m_queued.fetch_sub(1u, std::memory_order_relaxed);
                        return true;
                    }
                    if (!m_smoothOn || !m_active.load(std::memory_order_acquire) || !renderer.smoothing())
                    {
                        m_workReady.wait(lock, [&] {
                            return !m_queue.empty() || m_smoothRate.load(std::memory_order_acquire) != m_smoothApplied;
                        });
                        if (m_queue.empty())
                        {
                            lock.unlock();
                            applySmooth(renderer);
                            lock.lock();
                        }
                        continue;
                    }
                    // Notifications without the lock can be missed: every
                    // wait below is short.
                    if (pictureWaiting())
                    {
                        m_workReady.wait_for(lock, std::chrono::milliseconds(2));
                        continue;
                    }
                    const double now = motionSeconds();
                    const double period = m_smoothApplied > 0 ? 1.0 / m_smoothApplied : 0.0;
                    if (period == 0.0 || now > m_nextPicture + period)
                        m_nextPicture = now; // no limit, or behind: from here on
                    if (!renderer.smoothWants(m_nextPicture))
                    {
                        m_workReady.wait_for(lock, std::chrono::milliseconds(1));
                        continue;
                    }
                    const double left = m_nextPicture - now;
                    if (left > 0.0017)
                    {
                        // The system wakes threads up to a millisecond late.
                        m_workReady.wait_for(lock, std::chrono::duration<double>(left - 0.0015));
                        continue;
                    }
                    if (left > 0.0)
                    {
                        lock.unlock();
                        while (motionSeconds() < m_nextPicture && m_queued.load(std::memory_order_acquire) == 0u)
                            std::this_thread::yield();
                        lock.lock();
                        if (!m_queue.empty())
                            continue;
                    }
                    pictureTime = m_nextPicture;
                    m_nextPicture += period;
                    return false;
                }
            }

            void report(Renderer &renderer, uint64_t number)
            {
                if (m_reportPending)
                {
                    m_reportPending = false;
                    const RecorderStats &r = m_recorder.stats();
                    std::fprintf(stderr,
                                 "[gs-native] VBlank %llu: %llu primitives (%llu points/lines skipped), %llu "
                                 "uploads, %llu other transfers, %llu GS memory reads; game waited %llu times; "
                                 "%llu VBlanks without a new picture; %s; %s\n",
                                 static_cast<unsigned long long>(number),
                                 static_cast<unsigned long long>(r.primitives.load()),
                                 static_cast<unsigned long long>(r.unsupportedPrimitives.load()),
                                 static_cast<unsigned long long>(r.uploads.load()),
                                 static_cast<unsigned long long>(r.otherTransfers.load()),
                                 static_cast<unsigned long long>(r.vramReads.load()),
                                 static_cast<unsigned long long>(m_gameWaits),
                                 static_cast<unsigned long long>(m_presentsSkipped), presentationLine().c_str(),
                                 renderer.statsLine().c_str());
                    if (m_smoothOn)
                    {
                        const double now = motionSeconds();
                        std::fprintf(stderr, "[smooth] %.1f s: %s\n", now - m_reported,
                                     renderer.smoothLine().c_str());
                        m_reported = now;
                    }
                }
            }

            void publish(Picture &picture)
            {
                std::lock_guard<std::mutex> lock(m_pictureLock);
                m_picture.width = picture.width;
                m_picture.height = picture.height;
                m_picture.rgba.swap(picture.rgba);
                ++m_pictureSerial;
                m_gpuNewest = false;
                m_pictureReady.notify_one();
            }

            std::string presentationLine()
            {
                char text[160];
                const int path = m_gpuPath.load(std::memory_order_acquire);
                std::lock_guard<std::mutex> lock(m_pictureLock);
                std::snprintf(text, sizeof(text), "presentation %s: %llu pictures shared, %llu replaced before shown",
                              path > 0 ? "from the GPU" : (path < 0 ? "copied back" : "not decided yet"),
                              static_cast<unsigned long long>(m_gpuPresented),
                              static_cast<unsigned long long>(m_gpuDropped));
                return text;
            }

            void recycle(std::unique_ptr<Frame> frame)
            {
                frame->clear();
                std::lock_guard<std::mutex> lock(m_lock);
                m_free.push_back(std::move(frame));
            }

            PS2Runtime &m_runtime;
            Recorder &m_recorder;
            RendererOptions m_options;
            std::thread m_thread;
            uint64_t m_previousRegs[15] = {};      // the previous VBlank's CRT registers
            std::promise<bool> m_ready;
            std::future<bool> m_readyFuture;
            bool m_failed = false;
            uint64_t m_vblanks = 0;
            uint64_t m_gameWaits = 0;
            uint64_t m_presentsSkipped = 0;            // renderer thread only
            uint64_t m_presentedRegs[15] = {};
            bool m_havePresented = false;
            bool m_reportPending = false;

            std::mutex m_lock; // m_queue, m_free
            std::condition_variable m_workReady;
            std::condition_variable m_spaceFree;
            std::deque<Job> m_queue;
            std::atomic<uint32_t> m_queued{0}; // its size, to look at without the lock
            std::vector<std::unique_ptr<Frame>> m_free;

            // Smooth Motion: pictures a second at most, -1 no limit, 0 off.
            std::atomic<int> m_smoothRate{0};
            int m_smoothApplied = 0;     // renderer thread only, from here
            bool m_smoothOn = false;
            double m_nextPicture = 0.0;  // when the next one is due
            double m_lastSmooth = 0.0;   // when one was last shown, or the game's own were
            double m_reported = 0.0;

            std::condition_variable m_pictureReady; // with m_pictureLock
            std::mutex m_pictureLock; // m_picture, the serials, the slots below
            Picture m_picture;
            uint64_t m_pictureSerial = 0;
            uint64_t m_takenSerial = 0;

            // Presentation from the GPU (see the header comment).
            bool m_gpuWanted = true;                // false: BEN10_NATIVE_PRESENT=readback or no export
            SharedDevice m_sharedDevice;            // set before m_rendererReady
            std::atomic<bool> m_rendererReady{false};
            std::atomic<Renderer *> m_renderer{nullptr}; // for closing()
            std::atomic<int> m_gpuPath{0};          // 0 not decided yet, 1 on, -1 off
            intptr_t m_doneHandles[kSharedSlots] = {-1, -1, -1}; // Released slots' done semaphores
            SlotState m_slotState[kSharedSlots] = {SlotState::Free, SlotState::Free, SlotState::Free};
            SharedPicture m_sharedPictures[kSharedSlots]; // Published slots' pictures
            SharedPicture m_keptMemory[kSharedSlots];     // a dropped picture's new memory
            int m_publishedSlot = -1;
            bool m_gpuNewest = false;               // the newest picture is a shared one
            bool m_gpuForced = false;               // BEN10_NATIVE_PRESENT=gpu: ignore the trial marker
            uint32_t m_gpuShown = 0;                // pictures the presenter took
            PresentationTrial m_trial{kTrialFile};  // window thread only
            uint64_t m_gpuPresented = 0;
            uint64_t m_gpuDropped = 0;

        public:
            void disableGpu() { m_gpuWanted = false; }
            void forceGpu() { m_gpuForced = true; }

            // Any thread: from the renderer's next turn.
            void setSmoothRate(int rate)
            {
                {
                    std::lock_guard<std::mutex> lock(m_lock);
                    m_smoothRate.store(rate, std::memory_order_release);
                }
                m_workReady.notify_one();
                limitWindowLoop();
            }

            // The window's loop: at the pictures' pace while they set it
            // (waitForPicture), else at its own.
            void limitWindowLoop()
            {
                const bool paced = m_active.load(std::memory_order_acquire) && m_smoothRate.load(std::memory_order_acquire) != 0;
                g_ps2HostLoopsPerSecond.store(paced ? 2000u : 240u, std::memory_order_relaxed);
            }

            // Another renderer draws (false) or this one again (true). Game
            // thread, at a VBlank, with no VBlank job being made.
            void setActive(bool active)
            {
                m_active.store(active, std::memory_order_release);
                limitWindowLoop();
                if (active)
                {
                    // The picture shown last was this renderer's before it
                    // stopped: the next one comes from the new work.
                    std::lock_guard<std::mutex> lock(m_pictureLock);
                    m_takenSerial = m_pictureSerial;
                }
            }

        private:
            std::atomic<bool> m_active{true};
        };

        Installation *g_installation = nullptr; // never freed (its thread lives until the process exits)
        Recorder *g_recorder = nullptr;          // the same
        PS2Runtime *g_runtime = nullptr;



        // The window's picture area (pixels) as the presenter last reported
        // it; 0 until then. Window thread.
        uint32_t g_areaWidth = 0;
        uint32_t g_areaHeight = 0;

        // The PS2 picture the game shows: 640x448 (DISPLAY, findings/28).
        constexpr float kPictureWidth = 640.0f;
        constexpr float kPictureHeight = 448.0f;

        bool screenScale()
        {
            const char *scale = std::getenv("BEN10_NATIVE_SCALE");
            return scale && std::strcmp(scale, "screen") == 0;
        }

        // BEN10_NATIVE_SCALE, _SSAA and _MIP_BIAS into `options`.
        void readScale(RendererOptions &options)
        {
            if (screenScale())
            {
                // The picture area's size, one scale across and one down
                // (1x until the presenter has reported it).
                if (g_areaWidth != 0u && g_areaHeight != 0u)
                {
                    options.scale = std::clamp(float(g_areaWidth) / kPictureWidth, 0.5f, 8.0f);
                    options.scaleY = std::clamp(float(g_areaHeight) / kPictureHeight, 0.5f, 8.0f);
                }
            }
            else if (const char *scale = std::getenv("BEN10_NATIVE_SCALE"); scale && *scale)
            {
                options.scale = std::max(0.5f, std::min(8.0f, std::strtof(scale, nullptr)));
                options.scaleY = 0.0f;
            }
            if (const char *ssaa = std::getenv("BEN10_NATIVE_SSAA"); ssaa && *ssaa)
            {
                options.smoothEdges = std::strcmp(ssaa, "smaa") == 0;
                options.superSampling = static_cast<uint32_t>(std::clamp(std::atoi(ssaa), 1, 4)); // 1 for "smaa"
            }
            // BEN10_NATIVE_MIP_BIAS=<levels> or "auto" (-log2 of the scale:
            // textures as sharp, relative to the pixels, as on the PS2).
            if (const char *bias = std::getenv("BEN10_NATIVE_MIP_BIAS"); bias && *bias)
                options.mipBias = std::strcmp(bias, "auto") == 0
                                      ? -std::log2(std::max(1.0f, std::sqrt(options.scale * (options.scaleY > 0.0f
                                                                                                    ? options.scaleY
                                                                                                    : options.scale)) *
                                                                    float(options.superSampling)))
                                      : std::strtof(bias, nullptr);
        }

        // The PC Settings menu changed one of the three (the variable is
        // already set): the renderer takes the new scale at its next frame.
        bool applyScale(const std::string &)
        {
            RendererOptions options;
            readScale(options);
            requestScale(options.scale, options.scaleY, options.superSampling, options.mipBias, options.smoothEdges);
            return true;
        }

        bool envFlag(const char *name)
        {
            const char *value = std::getenv(name);
            return value && *value && std::strcmp(value, "0") != 0;
        }

        // One CRT circuit shown (no anti-flicker merge) unless
        // BEN10_NATIVE_SHARP is set to 0: the merge is the PS2's way to hide
        // interlace flicker on a CRT and only blurs a PC picture, so it is
        // off by default (live_settings.cpp).
        bool sharpPicture()
        {
            const char *value = std::getenv("BEN10_NATIVE_SHARP");
            return !(value && std::strcmp(value, "0") == 0);
        }

        // Anti-flicker (BEN10_NATIVE_SHARP) or Full Colour
        // (BEN10_NATIVE_FULL_COLOUR) changed in the PC Settings menu or by
        // a settings script.
        bool applyPicture(const std::string &)
        {
            requestPictureOptions(!sharpPicture(), !envFlag("BEN10_NATIVE_FULL_COLOUR"));
            return true;
        }

        // BEN10_SMOOTH_MOTION: 0 off, -1 no limit, else pictures a second.
        int smoothRate()
        {
            const char *value = std::getenv("BEN10_SMOOTH_MOTION");
            if (!value || !*value || std::strcmp(value, "0") == 0)
                return 0;
            if (std::strcmp(value, "max") == 0)
                return -1;
            const int rate = std::atoi(value);
            return rate > 0 ? std::clamp(rate, 30, 1000) : 0;
        }

        bool applySmoothMotion(const std::string &)
        {
            if (g_installation)
                g_installation->setSmoothRate(smoothRate());
            return true;
        }

        // The presenter's picture area changed (window thread): with
        // BEN10_NATIVE_SCALE=screen the renderer follows it.
        void pictureArea(uint32_t width, uint32_t height)
        {
            g_areaWidth = width;
            g_areaHeight = height;
            if (!screenScale())
                return;
            RendererOptions options;
            readScale(options);
            std::fprintf(stderr, "[gs-native] picture area %ux%u: drawn at that size (BEN10_NATIVE_SCALE=screen)\n",
                         width, height);
            requestScale(options.scale, options.scaleY, options.superSampling, options.mipBias, options.smoothEdges);
        }

    }

    void registerAppliers()
    {
        // The resolution and the picture options can change while the game
        // runs (findings/41, 49), whichever renderer draws: the native
        // renderer takes the variables' values when it starts.
        settings::registerApplier("BEN10_NATIVE_SCALE", &applyScale);
        settings::registerApplier("BEN10_NATIVE_SSAA", &applyScale);
        settings::registerApplier("BEN10_NATIVE_MIP_BIAS", &applyScale);
        settings::registerApplier("BEN10_NATIVE_SHARP", &applyPicture);
        settings::registerApplier("BEN10_NATIVE_FULL_COLOUR", &applyPicture);
        settings::registerApplier("BEN10_SMOOTH_MOTION", &applySmoothMotion);
        host::setPictureAreaListener(&pictureArea);
    }

    bool create(PS2Runtime &runtime)
    {
        if (g_installation)
            return true;
        g_runtime = &runtime;
        RendererOptions options;
        readScale(options);
        options.mergeCircuits = !sharpPicture();
        if (const char *from = std::getenv("BEN10_NATIVE_SCALE_FROM"); from && *from)
        {
            if (std::isdigit(static_cast<unsigned char>(from[0])))
                options.scaleFromVBlank = std::strtoull(from, nullptr, 10);
            else
                options.scaleFromFile = from;
        }
        if (const char *readback = std::getenv("BEN10_NATIVE_READBACK"); readback && std::strcmp(readback, "async") == 0)
            options.asyncReadback = true;
        options.sixteenBitBuffers = !envFlag("BEN10_NATIVE_FULL_COLOUR");
        // findings/75: in the working folder, beside ben10_poe.ini.
        const char *pipelines = std::getenv("BEN10_NATIVE_PIPELINE_CACHE");
        if (!pipelines || std::strcmp(pipelines, "0") != 0)
            options.pipelineFile = "pipeline-cache.bin";
        const char *ahead = std::getenv("BEN10_NATIVE_PIPELINES_AHEAD");
        options.pipelinesAhead = !ahead || std::strcmp(ahead, "0") != 0;

        auto recorder = std::make_unique<Recorder>();
        auto installation = std::make_unique<Installation>(runtime, *recorder, options);
        if (!installation->waitReady())
        {
            // The renderer's thread has ended; the objects stay (never freed,
            // as on success) so that nothing it touched goes away.
            (void)recorder.release();
            (void)installation.release();
            return false;
        }
        g_recorder = recorder.release();
        g_installation = installation.release();
        g_installation->setActive(false);
        if (const char *present = std::getenv("BEN10_NATIVE_PRESENT"); present && std::strcmp(present, "readback") == 0)
            g_installation->disableGpu();
        else if (present && std::strcmp(present, "gpu") == 0)
            g_installation->forceGpu();
        g_installation->setSmoothRate(smoothRate());
        host::setSharedPictureSource(g_installation);
        ps2_shutdown::add([] { g_installation->closing(); });
        std::fprintf(stderr,
                     "[gs-native] the native renderer is ready (decision D19): scale %s (BEN10_NATIVE_SCALE), "
                     "super-sampling %ux%u%s (BEN10_NATIVE_SSAA), %s (BEN10_NATIVE_SHARP), %s (BEN10_NATIVE_FULL_COLOUR)\n",
                     screenScale() ? "of the screen's picture area" : std::to_string(options.scale).c_str(),
                     options.superSampling, options.superSampling, options.smoothEdges ? ", SMAA" : "",
                     options.mergeCircuits ? "CRT circuits merged as on the PS2" : "one CRT circuit",
                     options.sixteenBitBuffers ? "16-bit display buffer dithered as on the PS2" : "full colour");
        return true;
    }

    GSRasterBackend &backend()
    {
        return *g_recorder;
    }

    void setActive(bool active, const uint8_t *vram, size_t vramBytes)
    {
        if (!g_installation)
            return;
        // Work recorded before (another renderer's turn, or the old turn's
        // last partial frame) is dropped; on activation the renderer first
        // takes GS memory as the previous renderer left it.
        Frame dropped;
        g_recorder->takeFrame(dropped);
        if (active && vram)
            g_recorder->recordVramLoad(vram, vramBytes);
        g_installation->setActive(active);
    }

    void onVBlank()
    {
        if (g_installation)
            g_installation->onVBlank();
    }

    bool takePicture(std::vector<uint8_t> &rgba, uint32_t &width, uint32_t &height)
    {
        return g_installation && g_installation->takePicture(rgba, width, height);
    }

    bool wantsLinearFilter()
    {
        RendererOptions options;
        readScale(options);
        return options.scale > 1.0f || screenScale();
    }

    float windowScale()
    {
        RendererOptions options;
        readScale(options);
        return screenScale() ? 2.0f : std::min(options.scale, 2.0f);
    }
}

// gs_async_install.cpp: installs the GS backend that draws off the game thread (findings/20 s.4, s.18).
//
// What it does
//   A game override, run when the ELF loads, swaps the GS frontend's raster
//   backend (GS::setRasterBackend, a public PS2Recomp API) for the one in
//   gs_async_backend.cpp, with this many row bands:
//     default            6 when the machine has the threads for them, keeping
//                        two for the game thread and the window
//                        (findings/20 s.18: on an 8-core desktop 6 bands drew
//                        the menus about 4 times as fast as 1, and 4 or 6 gave
//                        the same frame rate in the first level); one band on
//                        machines with fewer than 4 hardware threads
//     BEN10_GS_THREADS=N N bands (1..16)
//     BEN10_GS_IDLE_SPIN_US=N how long the dispatcher polls an empty queue
//                        before sleeping (default 100 with 8+ hardware
//                        threads and more than one band, else 0)
//     (builds with paraLLEl-GS) the renderer switch in pgs_mirror.cpp
//                        chooses the renderer (BEN10_GS_GPU, the PC Settings
//                        menu, findings/49) and makes the CPU GS's backend
//                        through makeCpuBackend below when it is needed
//     BEN10_GS_SYNC=1    nothing is swapped: the original synchronous backend
//   With BEN10_GS_RECORD=<file> the backend is wrapped in the GS command
//   recorder (gs_record.h) for tools/gs_replay.

#include "settings/live_settings.h"
#include "ps2_runtime.h"
#include "game_overrides.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_cpu_backend.h"

#include "gs_async_backend.h"
#if defined(BEN10_HAS_PARALLEL_GS)
#include "pgs_mirror.h"
#endif
#include "gs_record.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <functional>
#include <thread>

// raylib's key state (declared here rather than including raylib.h, which
// clashes with the runtime's own declarations in a unity build).
extern "C" bool IsKeyDown(int key);
namespace
{
    constexpr int kRaylibKeyF9 = 298; // KEY_F9 (raylib's number; the SDL3 host keeps it, ps2_host_sdl3.h)
}

namespace ben10::gs_async
{
    namespace
    {
        double envSeconds(const char *name, double fallback)
        {
            const char *text = std::getenv(name);
            return (text && *text) ? std::atof(text) : fallback;
        }

        // The window (patch 0096, findings/32): BEN10_WINDOW=<width>x<height>
        // sizes it, BEN10_FULLSCREEN=1 starts in borderless fullscreen (F11
        // toggles it), BEN10_PRESENT_FILTER=linear|nearest overrides how the
        // picture is scaled to the window (pgs_mirror picks linear for
        // super-sampled pictures).
        // The PC Settings screen's window options (findings/41): both are
        // requests the window thread applies, so any thread may change them.
        PS2Runtime *g_windowRuntime = nullptr;
        bool applyFullscreen(const std::string &value)
        {
            if (!g_windowRuntime)
                return false;
            g_windowRuntime->setHostFullscreen(!value.empty() && value != "0");
            return true;
        }
        bool applyFilter(const std::string &value)
        {
            if (!g_windowRuntime)
                return false;
            // "auto": what the GS mode picked (settings::automaticFilter).
            const bool linear = value == "auto" ? settings::automaticFilter() : (value == "linear" || value == "bilinear");
            g_windowRuntime->setPresentationFilter(linear);
            return true;
        }

        void configureWindow(PS2Runtime &runtime)
        {
            g_windowRuntime = &runtime;
            settings::registerApplier("BEN10_FULLSCREEN", &applyFullscreen);
            settings::registerApplier("BEN10_PRESENT_FILTER", &applyFilter);
            if (const char *size = std::getenv("BEN10_WINDOW"); size && *size)
            {
                int width = 0, height = 0;
                if (std::sscanf(size, "%dx%d", &width, &height) == 2 && width >= 320 && height >= 224)
                {
                    runtime.setHostWindowSize(width, height);
                    std::fprintf(stderr, "[window] %dx%d (BEN10_WINDOW)\n", width, height);
                }
                else
                {
                    std::fprintf(stderr, "[window] BEN10_WINDOW=%s not understood: use <width>x<height>, e.g. 1920x1080\n", size);
                }
            }
            if (const char *full = std::getenv("BEN10_FULLSCREEN"); full && *full && *full != '0')
            {
                runtime.setHostFullscreen(true);
                std::fprintf(stderr, "[window] borderless fullscreen (BEN10_FULLSCREEN; F11 toggles)\n");
            }
            // "auto" (the default) keeps the GS mode's choice; "bilinear"
            // is what the first PC Settings menu wrote for "linear".
            if (const char *filter = std::getenv("BEN10_PRESENT_FILTER");
                filter && *filter && std::strcmp(filter, "auto") != 0)
            {
                const bool linear = std::strcmp(filter, "linear") == 0 || std::strcmp(filter, "bilinear") == 0;
                runtime.setPresentationFilter(linear);
                std::fprintf(stderr, "[window] %s scaling (BEN10_PRESENT_FILTER)\n", linear ? "bilinear" : "nearest-pixel");
            }
        }
    }

    static void installRasteriser(PS2Runtime &runtime);
    static std::unique_ptr<GSRasterBackend> makeCpuBackend();

#if defined(BEN10_HAS_PARALLEL_GS)
    namespace
    {
        // The renderer switch (pgs_mirror.cpp, findings/49) makes the CPU
        // GS's backend itself, when the CPU renderer is first needed (at
        // start or from the PC Settings menu).
        struct RegisterCpuFactory
        {
            RegisterCpuFactory() { ben10::pgs_mirror::setCpuBackendFactory(&makeCpuBackend); }
        };
        const RegisterCpuFactory g_registerCpuFactory;
    }
#endif

    void apply(PS2Runtime &runtime)
    {
        installRasteriser(runtime);
        configureWindow(runtime);
    }

    static void installRasteriser(PS2Runtime &runtime)
    {
        // When paraLLEl-GS draws alone (BEN10_GS_GPU=gpu, the default, and a
        // Vulkan device that works), pgs_mirror.cpp sets a backend that draws
        // nothing: no band threads (D4 steps 3-4, findings/31). setUp()
        // runs the GPU set-up once, whichever override comes first. Builds
        // without paraLLEl-GS always start the bands.
#if defined(BEN10_HAS_PARALLEL_GS)
        if (ben10::pgs_mirror::setUp(runtime))
            return; // the renderer switch has set the backend (or paraLLEl-GS draws alone)
#endif
        if (std::unique_ptr<GSRasterBackend> backend = makeCpuBackend())
            runtime.gs().setRasterBackend(std::move(backend));
    }

    // The CPU GS's backend: the row bands (or, with BEN10_GS_SYNC, the
    // runtime's synchronous one), wrapped in the recorder with
    // BEN10_GS_RECORD.
    static std::unique_ptr<GSRasterBackend> makeCpuBackend()
    {
        if (const char *sync = std::getenv("BEN10_GS_SYNC"); sync && *sync && *sync != '0')
        {
            std::fprintf(stderr, "[gs] BEN10_GS_SYNC set: the rasteriser stays on the submitting thread\n");
            return std::make_unique<GSCpuBackend>();
        }
        const unsigned hw = std::thread::hardware_concurrency();
        uint32_t bands = hw >= 4u ? std::min(6u, hw - 2u) : 1u;
        if (const char *threads = std::getenv("BEN10_GS_THREADS"); threads && *threads)
            bands = static_cast<uint32_t>(std::clamp(std::atoi(threads), 1, 16));
        // The dispatcher polls an empty queue for 100 us before sleeping when
        // there are threads to spare (8 or more hardware threads, more than
        // one band); BEN10_GS_IDLE_SPIN_US=N sets it (0 = off). findings/20 s.42.
        uint32_t idleSpinMicros = (hw >= 8u && bands > 1u) ? 100u : 0u;
        if (const char *spin = std::getenv("BEN10_GS_IDLE_SPIN_US"); spin && *spin)
            idleSpinMicros = static_cast<uint32_t>(std::clamp(std::atoi(spin), 0, 10000));
        // The bands poll for their next segment (and the dispatcher for the
        // bands) for 30 us before sleeping, under the same condition;
        // BEN10_GS_BAND_SPIN_US=N sets it (0 = off). findings/20 s.44.
        uint32_t bandSpinMicros = (hw >= 8u && bands > 1u) ? 30u : 0u;
        if (const char *spin = std::getenv("BEN10_GS_BAND_SPIN_US"); spin && *spin)
            bandSpinMicros = static_cast<uint32_t>(std::clamp(std::atoi(spin), 0, 10000));
        std::unique_ptr<GSRasterBackend> backend = makeAsyncBackend(bands, idleSpinMicros, bandSpinMicros);
        if (const char *record = std::getenv("BEN10_GS_RECORD"); record && *record)
        {
            // BEN10_GS_RECORD_KEY=1: start when F9 is held (raylib's
            // IsKeyDown reads the key state the window thread keeps; read
            // here from the VIF1 worker, as the pad code reads it from the
            // game thread).
            std::function<bool()> startWhen;
            const char *key = std::getenv("BEN10_GS_RECORD_KEY");
            if (key && *key && *key != '0')
                startWhen = []()
                { return IsKeyDown(kRaylibKeyF9); };
            backend = std::make_unique<gs_record::RecordingBackend>(
                std::move(backend), record, envSeconds("BEN10_GS_RECORD_AFTER", 0.0),
                envSeconds("BEN10_GS_RECORD_SECONDS", 10.0), std::move(startWhen));
            std::fprintf(stderr, "[gs-record] will record into %s (BEN10_GS_RECORD_AFTER, BEN10_GS_RECORD_SECONDS%s)\n", record,
                         (key && *key && *key != '0') ? "; starts when F9 is held" : "");
        }
        std::fprintf(stderr, "[gs] rasteriser off the game thread, %u row band(s) (BEN10_GS_THREADS; BEN10_GS_SYNC=1 turns it off), "
                             "idle poll %u us (BEN10_GS_IDLE_SPIN_US), band poll %u us (BEN10_GS_BAND_SPIN_US)\n",
                     bands, idleSpinMicros, bandSpinMicros);
        return backend;
    }
}

PS2_REGISTER_GAME_OVERRIDE("GS rasteriser off the game thread", "SLUS_216.61", 0x00100008u, 0u, &ben10::gs_async::apply);

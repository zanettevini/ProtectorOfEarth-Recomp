// pgs_device.h: the port's small interface to paraLLEl-GS (the GS on the GPU, decision D4, findings/27).
//
// WHAT IT IS FOR
//   paraLLEl-GS (LGPL-3.0+, Arntzen Software AS) emulates the GS with
//   Vulkan compute shaders. It comes with Granite (its Vulkan layer), whose
//   headers pull in the Vulkan headers and, on Windows, <windows.h>. This
//   header keeps all of that inside src/gs/pgs_device.cpp: the rest of the
//   port (src/gs/pgs_mirror.cpp) sees plain C++ types only.
//
// THREADS
//   A Device is used by one thread only: the one that created it (Granite
//   registers that thread as its thread index 0).
//
// BUILT ONLY WITH BEN10_PARALLEL_GS=ON (CMakeLists.txt).

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ben10::pgs
{
    // A picture read back from the GPU: width x height pixels, R8G8B8A8.
    struct Frame
    {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint32_t> rgba;
    };

    // The 15 privileged registers the CRT circuits read, in the order of the
    // PS2's 0x12000000 block (PMODE, SMODE1, SMODE2, SRFSH, SYNCH1, SYNCH2,
    // SYNCV, DISPFB1, DISPLAY1, DISPFB2, DISPLAY2, EXTBUF, EXTDATA,
    // EXTWRITE, BGCOLOR), one 64-bit value each.
    constexpr size_t kPrivilegedCount = 15;

    // Picture quality (findings/32). The defaults are the PS2's own output.
    struct Options
    {
        // Samples per pixel for every primitive (1, 2, 4, 8 or 16): super-
        // sampling anti-aliasing, paraLLEl-GS's SSAA. Clamped to what the
        // GPU supports.
        uint32_t superSampling = 1;
        // Scan out twice the resolution in each direction from the samples
        // (paraLLEl-GS's high_resolution_scanout; needs superSampling >= 4,
        // 8 and 16 add anti-aliasing on top). Works when the game draws its
        // 3D into the frame buffer it displays.
        bool highResolution = false;
        // Textures the game rendered itself (render targets) keep their
        // samples too (paraLLEl-GS's super_sampled_textures).
        bool superSampledTextures = false;
    };

    class Device
    {
    public:
        virtual ~Device() = default;

        // Creates the Vulkan device and paraLLEl-GS on the calling thread.
        // Returns null and fills `error` when no usable Vulkan device exists
        // or paraLLEl-GS refuses it (its minimum requirements, README).
        static std::unique_ptr<Device> create(std::string &error, const Options &options = {});

        // The options in effect after clamping to the GPU (for the log).
        virtual Options options() const = 0;

        // The GPU's name and Vulkan driver, for the log.
        virtual std::string description() const = 0;

        // GIF data in 128-bit units, starting with a GIFtag, as the GS
        // receives it (each packet is complete, see pgs_mirror.cpp).
        virtual void gif(const uint8_t *data, size_t sizeBytes) = 0;

        // The privileged registers for the next scanout.
        virtual void privileged(const uint64_t (&regs)[kPrivilegedCount]) = 0;

        // One field of the CRT output (field = 0 or 1, the interlace phase).
        // With `readBack`, the picture is copied back into `out` (waits for
        // the GPU); otherwise only the GPU work is queued. Returns false when
        // nothing is displayed.
        virtual bool scanout(uint32_t field, bool readBack, Frame &out) = 0;

        // Like scanout with readBack, but without waiting for this field's
        // copy: it is started now and handed out by the next call. `ready`
        // receives the copy started by the previous call (readyValid tells
        // whether there was one), so the picture comes one VBlank later and
        // the calling thread rarely waits. Returns false when this field
        // displays nothing (no copy is started).
        virtual bool scanoutAsync(uint32_t field, Frame &ready, bool &readyValid) = 0;

        // Microseconds the last readback (scanout with readBack, or the copy
        // scanoutAsync handed out) waited for the GPU.
        virtual uint64_t lastReadbackWaitMicros() const = 0;

        // All of GS memory (4 MB, GS address order) after the queued work
        // (waits for the GPU).
        virtual void readVram(std::vector<uint8_t> &out) = 0;

        // All of GS memory (4 MB, GS address order) replaced by `vram`, after
        // the queued work (the renderer switch, findings/49).
        virtual void writeVram(const uint8_t *vram, size_t sizeBytes) = 0;
    };
}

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

    class Device
    {
    public:
        virtual ~Device() = default;

        // Creates the Vulkan device and paraLLEl-GS on the calling thread.
        // Returns null and fills `error` when no usable Vulkan device exists
        // or paraLLEl-GS refuses it (its minimum requirements, README).
        static std::unique_ptr<Device> create(std::string &error);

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

        // All of GS memory (4 MB, GS address order) after the queued work
        // (waits for the GPU).
        virtual void readVram(std::vector<uint8_t> &out) = 0;
    };
}

// native_renderer.h: the native renderer, which draws recorded GS frames with Vulkan (decision D19).
//
// WHAT IT IS FOR
//   Replays the frames native_recorder.h records: the game's primitives as
//   GPU triangles into render targets kept per GS buffer address, at any
//   scale of the PS2's resolution (findings/33 lists what the game uses).
//   Built on Granite (the Vulkan layer paraLLEl-GS brings, MIT); this
//   header keeps Granite and Vulkan out of the files that include it, as
//   pgs_device.h does for paraLLEl-GS.
//
// THREADS
//   A Renderer is used by one thread only, the one that created it
//   (Granite registers it as its thread index 0), except for closing().

#pragma once

#include "gs/native/native_frame.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ben10::native
{
    struct RendererOptions
    {
        // Target pixels per PS2 pixel along each axis (1 = the PS2's
        // resolution; 2.5 gives 1600x1120 for the game's 640x448).
        float scale = 1.0f;
        // Target pixels per PS2 line, when it differs from `scale` (0: the
        // same). A picture of an exact size: 1920x1080 from the game's
        // 640x448 is 3 across and 2.41 down (findings/43).
        float scaleY = 0.0f;
        // Anti-aliasing by super-sampling: everything is drawn at scale x
        // superSampling and each output pixel averages superSampling x
        // superSampling samples (1 = off; 2 and 4 are the usual values).
        uint32_t superSampling = 1;
        // Light anti-aliasing instead: the finished picture's edges smoothed
        // (SMAA, edge_smoother.h, findings/83).
        bool smoothEdges = false;
        // Mip levels added to the level the GS would pick (negative:
        // sharper textures; -log2(scale) keeps the PS2's texel-to-pixel
        // ratio at a higher resolution). 0 is the PS2's choice.
        float mipBias = 0.0f;
        // 16-bit buffers (the game's display buffer) keep 5 bits per
        // channel with the PS2's dithering, as on the console. Off: they
        // keep the full colour (an improvement, D19).
        bool sixteenBitBuffers = true;
        // The CRT circuits merged as PMODE says (the game's anti-flicker
        // blend of two lines, findings/28). Off: only the circuit reading
        // the buffer from its first line is shown (sharper, D19).
        bool mergeCircuits = true;
        // The presented picture is copied back without waiting: present()
        // returns the previous one (one VBlank later on screen, no wait
        // for the GPU).
        bool asyncReadback = false;
        // Tools (BEN10_NATIVE_SCALE_FROM): when not 0, the renderer draws
        // at 1x without super-sampling or mip bias until the frame of this
        // VBlank, then switches to the options above (its surfaces start
        // again from GS memory). For reaching a scene quickly on a slow
        // GPU (Mesa's lavapipe) and looking at it at a high scale. With
        // scaleFromFile set instead, the switch comes each time that file
        // changes, to the "scale ssaa bias" it holds (empty: these options).
        uint64_t scaleFromVBlank = 0;
        std::string scaleFromFile;
        // The pipelines drawn in earlier runs and the driver's cache of
        // them (pipeline_store.h, findings/75); empty: no file is read or
        // written.
        std::string pipelineFile;
        // The pipelines the game is known to use (and the file's) compiled
        // on a thread of their own from create() on, before a draw needs
        // them.
        bool pipelinesAhead = false;
    };

    // Another resolution while the game runs (the PC Settings menu,
    // findings/41): the renderer takes it at its next frame (output scale,
    // super-sampling factor, mip bias, SMAA), as BEN10_NATIVE_SCALE_FROM does;
    // its surfaces start again from GS memory. Any thread.
    // scaleY 0: the same as scale.
    void requestScale(float scale, float scaleY, uint32_t superSampling, float mipBias, bool smoothEdges);

    // The two picture options of the PC Settings menu while the game runs:
    // the CRT circuits merged (anti-flicker) and the 16-bit buffers kept at
    // 5 bits per channel. The renderer takes them at its next frame. Any
    // thread.
    void requestPictureOptions(bool mergeCircuits, bool sixteenBitBuffers);

    // A picture read back from the GPU, R,G,B,A bytes (alpha in the GS's
    // 0-255 scale, 128 = 1.0).
    struct Picture
    {
        uint32_t width = 0;
        uint32_t height = 0;
        std::vector<uint32_t> rgba;
    };

    // Presentation straight from the GPU (findings/37, findings/38 s.4): the
    // picture is copied, on the GPU, into one of kSharedSlots images whose
    // memory the window's Vulkan presenter (src/host/vk_presenter.cpp, a
    // device of its own) imports, with semaphores between the two devices
    // instead of a copy back to the CPU. Handles are file descriptors
    // (Linux, -1 = none) or Windows HANDLEs (0 = none); whoever receives
    // one owns it.
    constexpr uint32_t kSharedSlots = 3;
    struct SharedDevice
    {
        bool available = false;     // the device can export memory and semaphores
        uint8_t uuid[16] = {};      // VkPhysicalDeviceIDProperties::deviceUUID
        uint8_t luid[8] = {};
        bool luidValid = false;
    };
    struct SharedPicture
    {
        uint32_t width = 0;
        uint32_t height = 0;
        bool newImage = false;      // the slot's image was (re)created: import memoryHandle
        uint64_t memorySize = 0;
        intptr_t memoryHandle = -1; // the image's memory (only with newImage)
        intptr_t readyHandle = -1;  // binary semaphore: signalled when the picture is in the image
    };

    class Renderer
    {
    public:
        virtual ~Renderer() = default;

        // Creates the Vulkan device on the calling thread; null and `error`
        // filled when no usable device exists.
        static std::unique_ptr<Renderer> create(const RendererOptions &options, std::string &error);

        virtual std::string description() const = 0;

        // Draws one recorded frame (in order: uploads, CLUT loads, draws).
        virtual void execute(const Frame &frame) = 0;

        // ---- Smooth Motion (findings/82): pictures between the game's
        // frames. The renderer keeps the last game frames as lists of draws
        // and draws them again with every vertex part of the way from where
        // it was a frame before, into images of their own.

        // On or off, from the next execute(). `wake` is called, on another
        // thread, when a frame can be shown.
        virtual void setSmooth(bool on, void (*wake)(void *), void *user) = 0;

        // Before execute(): the CRT registers shown for this VBlank's work
        // and the host time (motionSeconds()) of the VBlank.
        virtual void smoothVBlank(const uint64_t (&regs)[15], double time) = 0;

        // Whether the pictures come from drawSmooth(): the game made a frame
        // it can take apart in the last few VBlanks, and the GPU has time for
        // them (gpu_share.h). Otherwise (a loading screen drawn some other
        // way) present() shows the VBlank's picture.
        virtual bool smoothing() const = 0;

        // Whether the picture of host time `time` differs from the last one
        // and the GPU can take it now.
        virtual bool smoothWants(double time) = 0;

        // Draws the picture of host time `time`; the next present() or
        // presentShared(), with the registers given back in `regs`, shows it.
        virtual bool drawSmooth(double time, uint64_t (&regs)[15]) = 0;

        // Counters since the last call, for the log.
        virtual std::string smoothLine() = 0;

        // Tools: the colour buffer copied by the last Snapshot command,
        // `width` x `height` PS2 pixels from its top-left, at 1x (the
        // centre sample of each PS2 pixel). Waits for the GPU. False when
        // no snapshot was taken since the last call.
        virtual bool takeSnapshot(uint32_t width, uint32_t height, Picture &out) = 0;

        // The CRT output for the privileged registers `regs` (PMODE, SMODE1,
        // SMODE2, SRFSH, SYNCH1, SYNCH2, SYNCV, DISPFB1, DISPLAY1, DISPFB2,
        // DISPLAY2, EXTBUF, EXTDATA, EXTWRITE, BGCOLOR), at the renderer's
        // scale, read back (waits for the GPU; with asyncReadback, returns
        // the previous call's picture instead). False when there is no
        // picture to give.
        virtual bool present(const uint64_t (&regs)[15], Picture &out) = 0;

        // With asyncReadback: the picture still being copied back, if any
        // (for a VBlank that presents nothing new). Waits for it.
        virtual bool takePending(Picture &out) = 0;

        // Presentation straight from the GPU (see SharedPicture).
        virtual SharedDevice sharedDevice() const = 0;
        // Like present(), but into slot `slot`'s image. `doneHandle`: the
        // presenter's exported semaphore, signalled after its last read of
        // the slot's previous picture; the copy waits for it (consumed;
        // -1 / 0 when the presenter never took that picture). False when
        // nothing is displayed or the image could not be made (`failed`
        // then set).
        virtual bool presentShared(const uint64_t (&regs)[15], uint32_t slot, intptr_t doneHandle,
                                   SharedPicture &out, bool &failed) = 0;

        // The game is being closed normally: the pipeline file is settled
        // (findings/75). Any thread, while the renderer works; short (a file
        // write). It may go on drawing.
        virtual void closing() = 0;

        // One line of counters for the log.
        virtual std::string statsLine() = 0;
    };
}

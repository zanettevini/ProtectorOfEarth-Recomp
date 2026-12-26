// vk_presenter.h: the window's Vulkan presenter (SDL3 host, findings/38).
//
// PS2Recomp's SDL3 host (patch 0106) owns the window and its events; this
// presenter draws the picture into it through a Vulkan swapchain (Granite's
// WSI) on the window thread. It shows either:
//   - the runtime's pixels (the CPU GS, paraLLEl-GS, or the native
//     renderer when its pictures are copied back), uploaded to an image; or
//   - the native renderer's pictures straight from its GPU memory: the
//     renderer's Vulkan device exports each picture's image and a "ready"
//     semaphore, this presenter imports them into its own device and, when
//     it stops showing a picture, gives back a "done" semaphore the
//     renderer waits on before writing that image again (findings/37,
//     findings/38 s.4).
//
// Installed by pgs_mirror.cpp's set-up for every GS mode. BEN10_PRESENTER=sdl
// leaves it out: SDL's 2D renderer draws the pixels instead.

#pragma once

#include "gs/native/native_renderer.h" // SharedDevice, SharedPicture, kSharedSlots

#include <cstdint>
#include <string>

class PS2Runtime;

namespace ben10::host
{
    // The native renderer's side of shared pictures (native_install.cpp).
    // Every call is on the window thread.
    class SharedPictureSource
    {
    public:
        virtual ~SharedPictureSource() = default;

        // Once the renderer exists: may its pictures go straight to this
        // presenter, whose device is `presenter`? True starts sharing; false
        // (with the reason logged by the source) keeps the copy back.
        // Called at most once; returns false until the renderer is ready
        // (`decided` false: ask again later).
        virtual bool decideSharing(const native::SharedDevice &presenter, bool &decided) = 0;

        // 0: the newest picture is pixels (use the pixel source);
        // 1: the newest is the shared picture already taken;
        // 2: a new shared picture was taken: `slot`, `picture` (its handles
        //    now belong to the caller).
        virtual int takeShared(uint32_t &slot, native::SharedPicture &picture) = 0;

        // Before each frame: waits up to `milliseconds` for a picture not
        // shown yet when the source sets the pace (Smooth Motion); returns
        // at once otherwise.
        virtual void waitForPicture(uint32_t milliseconds) = 0;

        // The presenter no longer reads `slot`. `doneHandle` is an exported
        // semaphore signalled after its last read (now the source's).
        virtual void releaseShared(uint32_t slot, intptr_t doneHandle) = 0;

        // An import failed: pictures are copied back from now.
        virtual void sharingFailed(const std::string &why) = 0;

        // The window is closing normally (called before the presenter's
        // device goes away).
        virtual void presenterStopping() = 0;
    };

    // Before run(): registers the presenter with the runtime (unless
    // BEN10_PRESENTER=sdl).
    void installPresenter(PS2Runtime &runtime);

    // The native renderer's shared pictures (any time; the window thread
    // asks it from its next frame).
    void setSharedPictureSource(SharedPictureSource *source);

    // The window's picture area (the rectangle the picture fills, in
    // pixels) once it has stayed the same for half a second, and again each
    // time it changes: the native renderer can then draw at exactly that
    // size (BEN10_NATIVE_SCALE=screen, findings/43). Window thread.
    using PictureAreaListener = void (*)(uint32_t width, uint32_t height);
    void setPictureAreaListener(PictureAreaListener listener);

    // Closes an exported handle that nobody will import (Windows HANDLE or
    // file descriptor).
    void closeSharedHandle(intptr_t handle);
}

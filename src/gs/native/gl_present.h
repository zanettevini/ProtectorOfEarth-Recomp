// gl_present.h: the window's side of the native renderer's presentation without a copy back (findings/37).
//
// WHAT IT IS FOR
//   The native renderer (Vulkan) draws the picture into images whose
//   memory it exports (native_renderer.h, SharedPicture). This class, on
//   the window thread with raylib's OpenGL context current, imports that
//   memory as OpenGL textures (GL_EXT_memory_object) and synchronises with
//   Vulkan through exported semaphores (GL_EXT_semaphore): it waits for a
//   picture's "ready" semaphore before the window samples it, and signals
//   its "done" semaphore when the window stops sampling it, so Vulkan can
//   draw into that image again. Nothing goes through the CPU.
//
// WHEN IT IS NOT AVAILABLE
//   init() says why (an extension missing, OpenGL running on another GPU
//   than Vulkan); the renderer then copies the picture back as before.

#pragma once

#include "gs/native/native_renderer.h"

#include <cstdint>
#include <string>

namespace ben10::native
{
    class GlPresenter
    {
    public:
        // Loads the OpenGL functions and checks the extensions and that
        // OpenGL runs on `device`. On the window thread, context current.
        bool init(const SharedDevice &device, std::string &why);

        // Imports `picture` (its memory when the slot's image is new) into
        // slot `slot` and waits (on the GPU) for its ready semaphore. Takes
        // ownership of the picture's handles. False on an OpenGL error.
        bool take(uint32_t slot, SharedPicture &picture, std::string &why);

        // The window no longer samples slot `slot`'s image: its done
        // semaphore is signalled (after the draws already issued).
        bool release(uint32_t slot, std::string &why);

        unsigned int texture(uint32_t slot) const { return slot < kSharedSlots ? m_slots[slot].texture : 0u; }
        uint32_t width(uint32_t slot) const { return slot < kSharedSlots ? m_slots[slot].width : 0u; }
        uint32_t height(uint32_t slot) const { return slot < kSharedSlots ? m_slots[slot].height : 0u; }

        // Closes a handle nobody will import (a file descriptor or a
        // Windows HANDLE).
        static void closeHandle(intptr_t handle);

        // After init(): whether OpenGL's GPU could be compared with Vulkan's.
        bool deviceChecked() const { return m_deviceChecked; }

    private:
        // Every imported object, and on Windows its handle, stays alive
        // until the slot's next picture replaces it: AMD's OpenGL driver
        // works on its own thread after the call returns, and closing a
        // handle (or deleting a semaphore) right after the import most likely crashed
        // it (findings/37 s.6).
        struct Slot
        {
            unsigned int texture = 0;
            unsigned int memory = 0;
            intptr_t memoryHandle = -1; // Windows: kept until the memory object goes
            uint32_t width = 0;
            uint32_t height = 0;
            unsigned int ready = 0;     // the current picture's ready semaphore
            intptr_t readyHandle = -1;
            unsigned int done = 0;      // the last signalled done semaphore
            intptr_t doneOpen = -1;
            intptr_t doneHandle = -1;   // the current picture's, not imported yet
        };
        Slot m_slots[kSharedSlots];
        bool m_deviceChecked = false;
    };
}

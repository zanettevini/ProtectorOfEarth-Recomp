// gl_present.cpp: imports the native renderer's Vulkan images into the window's OpenGL context (findings/37).
//
// See gl_present.h. The OpenGL entry points come from GLFW (inside raylib),
// which falls back to opengl32.dll's exports on Windows for the OpenGL 1.1
// ones. The extensions (Khronos): GL_EXT_memory_object and
// GL_EXT_semaphore, with GL_EXT_memory_object_fd / GL_EXT_semaphore_fd
// (Linux) or the _win32 ones (Windows). The constants below are those
// extensions' values. Compiled outside the unity batches (CMakeLists.txt):
// it declares Windows' CloseHandle itself.

#include "gs/native/gl_present.h"

#include <cstdio>
#include <cstring>

#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall CloseHandle(void *handle);
#define BEN10_GLAPI __stdcall
#else
#include <unistd.h>
#define BEN10_GLAPI
#endif

extern "C" void *glfwGetProcAddress(const char *name); // GLFW, built into raylib

namespace ben10::native
{
    namespace
    {
        using GLenum = unsigned int;
        using GLuint = unsigned int;
        using GLint = int;
        using GLsizei = int;
        using GLuint64 = unsigned long long;
        using GLubyte = unsigned char;

        constexpr GLenum kTexture2D = 0x0DE1;
        constexpr GLenum kTextureBinding2D = 0x8069;
        constexpr GLenum kRgba8 = 0x8058;
        constexpr GLenum kExtensions = 0x1F03;
        constexpr GLenum kNumExtensions = 0x821D;
        constexpr GLenum kTextureMinFilter = 0x2801;
        constexpr GLenum kTextureMagFilter = 0x2800;
        constexpr GLenum kTextureWrapS = 0x2802;
        constexpr GLenum kTextureWrapT = 0x2803;
        constexpr GLint kNearest = 0x2600;
        constexpr GLint kClampToEdge = 0x812F;
        constexpr GLenum kTextureTilingExt = 0x9580;
        constexpr GLint kOptimalTilingExt = 0x9584;
        constexpr GLenum kDedicatedMemoryObjectExt = 0x9581;
        constexpr GLenum kHandleTypeOpaqueFdExt = 0x9586;
        constexpr GLenum kHandleTypeOpaqueWin32Ext = 0x9587;
        constexpr GLenum kLayoutShaderReadOnlyExt = 0x9591;
        constexpr GLenum kNumDeviceUuidsExt = 0x9596;
        constexpr GLenum kDeviceUuidExt = 0x9597;
        constexpr GLenum kDeviceLuidExt = 0x9599;

        struct Gl
        {
            GLenum(BEN10_GLAPI *GetError)() = nullptr;
            void(BEN10_GLAPI *GetIntegerv)(GLenum, GLint *) = nullptr;
            const GLubyte *(BEN10_GLAPI *GetStringi)(GLenum, GLuint) = nullptr;
            void(BEN10_GLAPI *GenTextures)(GLsizei, GLuint *) = nullptr;
            void(BEN10_GLAPI *DeleteTextures)(GLsizei, const GLuint *) = nullptr;
            void(BEN10_GLAPI *BindTexture)(GLenum, GLuint) = nullptr;
            void(BEN10_GLAPI *TexParameteri)(GLenum, GLenum, GLint) = nullptr;
            void(BEN10_GLAPI *Flush)() = nullptr;
            void(BEN10_GLAPI *CreateMemoryObjectsEXT)(GLsizei, GLuint *) = nullptr;
            void(BEN10_GLAPI *DeleteMemoryObjectsEXT)(GLsizei, const GLuint *) = nullptr;
            void(BEN10_GLAPI *MemoryObjectParameterivEXT)(GLuint, GLenum, const GLint *) = nullptr;
            void(BEN10_GLAPI *TexStorageMem2DEXT)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, GLuint64) = nullptr;
            void(BEN10_GLAPI *GenSemaphoresEXT)(GLsizei, GLuint *) = nullptr;
            void(BEN10_GLAPI *DeleteSemaphoresEXT)(GLsizei, const GLuint *) = nullptr;
            void(BEN10_GLAPI *WaitSemaphoreEXT)(GLuint, GLuint, const GLuint *, GLuint, const GLuint *, const GLenum *) = nullptr;
            void(BEN10_GLAPI *SignalSemaphoreEXT)(GLuint, GLuint, const GLuint *, GLuint, const GLuint *, const GLenum *) = nullptr;
            void(BEN10_GLAPI *GetUnsignedBytevEXT)(GLenum, GLubyte *) = nullptr;
            void(BEN10_GLAPI *GetUnsignedBytei_vEXT)(GLenum, GLuint, GLubyte *) = nullptr;
#ifdef _WIN32
            void(BEN10_GLAPI *ImportMemoryWin32HandleEXT)(GLuint, GLuint64, GLenum, void *) = nullptr;
            void(BEN10_GLAPI *ImportSemaphoreWin32HandleEXT)(GLuint, GLenum, void *) = nullptr;
#else
            void(BEN10_GLAPI *ImportMemoryFdEXT)(GLuint, GLuint64, GLenum, GLint) = nullptr;
            void(BEN10_GLAPI *ImportSemaphoreFdEXT)(GLuint, GLenum, GLint) = nullptr;
#endif
        };
        Gl gl;

        template <typename T>
        bool load(T &function, const char *name)
        {
            function = reinterpret_cast<T>(glfwGetProcAddress(name));
            return function != nullptr;
        }

        bool validHandle(intptr_t handle)
        {
#ifdef _WIN32
            return handle != 0 && handle != -1;
#else
            return handle >= 0;
#endif
        }

        void clearErrors()
        {
            for (int i = 0; i < 16 && gl.GetError() != 0u; ++i)
            {
            }
        }

        bool checkError(const char *what, std::string &why)
        {
            const GLenum error = gl.GetError();
            if (error == 0u)
                return true;
            char text[96];
            std::snprintf(text, sizeof(text), "OpenGL error 0x%X after %s", error, what);
            why = text;
            return false;
        }

        // Imports a semaphore handle. Windows: the handle stays open (the
        // caller keeps it until the semaphore is deleted); Linux: the
        // import owns the fd, so `handle` becomes -1.
        GLuint importSemaphore(intptr_t &handle)
        {
            GLuint semaphore = 0;
            gl.GenSemaphoresEXT(1, &semaphore);
#ifdef _WIN32
            gl.ImportSemaphoreWin32HandleEXT(semaphore, kHandleTypeOpaqueWin32Ext, reinterpret_cast<void *>(handle));
#else
            gl.ImportSemaphoreFdEXT(semaphore, kHandleTypeOpaqueFdExt, GLint(handle));
            handle = -1;
#endif
            return semaphore;
        }

        // Deletes an imported semaphore a picture later, then its handle.
        void dropSemaphore(GLuint &semaphore, intptr_t &handle)
        {
            if (semaphore)
                gl.DeleteSemaphoresEXT(1, &semaphore);
            semaphore = 0;
            GlPresenter::closeHandle(handle);
            handle = -1;
        }
    }

    void GlPresenter::closeHandle(intptr_t handle)
    {
        if (!validHandle(handle))
            return;
#ifdef _WIN32
        CloseHandle(reinterpret_cast<void *>(handle));
#else
        close(int(handle));
#endif
    }

    bool GlPresenter::init(const SharedDevice &device, std::string &why)
    {
        if (!device.available)
        {
            why = "the Vulkan device cannot export memory and semaphores";
            return false;
        }
        bool ok = load(gl.GetError, "glGetError") && load(gl.GetIntegerv, "glGetIntegerv") &&
                  load(gl.GetStringi, "glGetStringi") && load(gl.GenTextures, "glGenTextures") &&
                  load(gl.DeleteTextures, "glDeleteTextures") && load(gl.BindTexture, "glBindTexture") &&
                  load(gl.TexParameteri, "glTexParameteri") && load(gl.Flush, "glFlush");
        if (!ok)
        {
            why = "basic OpenGL functions not found";
            return false;
        }
        // The extensions, by name (OpenGL 3 core: one string each).
        bool memoryObject = false, semaphore = false, memoryHandles = false, semaphoreHandles = false;
        GLint count = 0;
        gl.GetIntegerv(kNumExtensions, &count);
        for (GLint i = 0; i < count; ++i)
        {
            const char *name = reinterpret_cast<const char *>(gl.GetStringi(kExtensions, GLuint(i)));
            if (!name)
                continue;
            memoryObject |= std::strcmp(name, "GL_EXT_memory_object") == 0;
            semaphore |= std::strcmp(name, "GL_EXT_semaphore") == 0;
#ifdef _WIN32
            memoryHandles |= std::strcmp(name, "GL_EXT_memory_object_win32") == 0;
            semaphoreHandles |= std::strcmp(name, "GL_EXT_semaphore_win32") == 0;
#else
            memoryHandles |= std::strcmp(name, "GL_EXT_memory_object_fd") == 0;
            semaphoreHandles |= std::strcmp(name, "GL_EXT_semaphore_fd") == 0;
#endif
        }
        if (!memoryObject || !semaphore || !memoryHandles || !semaphoreHandles)
        {
            why = std::string("OpenGL lacks") + (memoryObject ? "" : " GL_EXT_memory_object") +
                  (semaphore ? "" : " GL_EXT_semaphore") + (memoryHandles ? "" : " the memory handle extension") +
                  (semaphoreHandles ? "" : " the semaphore handle extension");
            return false;
        }
        ok = load(gl.CreateMemoryObjectsEXT, "glCreateMemoryObjectsEXT") &&
             load(gl.DeleteMemoryObjectsEXT, "glDeleteMemoryObjectsEXT") &&
             load(gl.MemoryObjectParameterivEXT, "glMemoryObjectParameterivEXT") &&
             load(gl.TexStorageMem2DEXT, "glTexStorageMem2DEXT") && load(gl.GenSemaphoresEXT, "glGenSemaphoresEXT") &&
             load(gl.DeleteSemaphoresEXT, "glDeleteSemaphoresEXT") && load(gl.WaitSemaphoreEXT, "glWaitSemaphoreEXT") &&
             load(gl.SignalSemaphoreEXT, "glSignalSemaphoreEXT") &&
#ifdef _WIN32
             load(gl.ImportMemoryWin32HandleEXT, "glImportMemoryWin32HandleEXT") &&
             load(gl.ImportSemaphoreWin32HandleEXT, "glImportSemaphoreWin32HandleEXT");
#else
             load(gl.ImportMemoryFdEXT, "glImportMemoryFdEXT") && load(gl.ImportSemaphoreFdEXT, "glImportSemaphoreFdEXT");
#endif
        if (!ok)
        {
            why = "the OpenGL interop functions were not found";
            return false;
        }
        // OpenGL must run on the GPU Vulkan draws with (a laptop may give
        // the window its integrated GPU). Some drivers lack the query
        // functions (an AMD report): then it is not checked here, and an
        // import from another GPU fails with an OpenGL error later, which
        // also falls back to the copy back.
        load(gl.GetUnsignedBytevEXT, "glGetUnsignedBytevEXT");
        load(gl.GetUnsignedBytei_vEXT, "glGetUnsignedBytei_vEXT");
        clearErrors();
        bool checked = false;
        bool sameDevice = false;
        GLint devices = 0;
        if (gl.GetUnsignedBytei_vEXT)
        {
            gl.GetIntegerv(kNumDeviceUuidsExt, &devices);
            if (gl.GetError() != 0u)
                devices = 0;
        }
        for (GLint i = 0; i < devices && !sameDevice; ++i)
        {
            GLubyte uuid[16] = {};
            gl.GetUnsignedBytei_vEXT(kDeviceUuidExt, GLuint(i), uuid);
            if (gl.GetError() != 0u)
                break;
            checked = true;
            sameDevice = std::memcmp(uuid, device.uuid, sizeof(uuid)) == 0;
        }
#ifdef _WIN32
        if (!sameDevice && device.luidValid && gl.GetUnsignedBytevEXT)
        {
            GLubyte luid[8] = {};
            gl.GetUnsignedBytevEXT(kDeviceLuidExt, luid);
            if (gl.GetError() == 0u)
            {
                checked = true;
                sameDevice = std::memcmp(luid, device.luid, sizeof(luid)) == 0;
            }
        }
#endif
        clearErrors();
        if (checked && !sameDevice)
        {
            why = "OpenGL (the window) and Vulkan (the renderer) run on different GPUs";
            return false;
        }
        m_deviceChecked = checked;
        return true;
    }

    bool GlPresenter::take(uint32_t slotIndex, SharedPicture &picture, std::string &why)
    {
        if (slotIndex >= kSharedSlots)
        {
            why = "bad slot";
            return false;
        }
        Slot &slot = m_slots[slotIndex];
        clearErrors();
        GLint previous = 0;
        gl.GetIntegerv(kTextureBinding2D, &previous);
        if (picture.newImage)
        {
            if (slot.texture)
                gl.DeleteTextures(1, &slot.texture);
            if (slot.memory)
                gl.DeleteMemoryObjectsEXT(1, &slot.memory);
            slot.texture = 0;
            slot.memory = 0;
            closeHandle(slot.memoryHandle);
            slot.memoryHandle = -1;
            gl.CreateMemoryObjectsEXT(1, &slot.memory);
            const GLint dedicated = 1; // Granite exports dedicated allocations
            gl.MemoryObjectParameterivEXT(slot.memory, kDedicatedMemoryObjectExt, &dedicated);
#ifdef _WIN32
            gl.ImportMemoryWin32HandleEXT(slot.memory, picture.memorySize, kHandleTypeOpaqueWin32Ext,
                                          reinterpret_cast<void *>(picture.memoryHandle));
#else
            gl.ImportMemoryFdEXT(slot.memory, picture.memorySize, kHandleTypeOpaqueFdExt, GLint(picture.memoryHandle));
#endif
            gl.GenTextures(1, &slot.texture);
            gl.BindTexture(kTexture2D, slot.texture);
            gl.TexParameteri(kTexture2D, kTextureTilingExt, kOptimalTilingExt);
            gl.TexStorageMem2DEXT(kTexture2D, 1, kRgba8, GLsizei(picture.width), GLsizei(picture.height), slot.memory, 0);
            gl.TexParameteri(kTexture2D, kTextureMinFilter, kNearest);
            gl.TexParameteri(kTexture2D, kTextureMagFilter, kNearest);
            gl.TexParameteri(kTexture2D, kTextureWrapS, kClampToEdge);
            gl.TexParameteri(kTexture2D, kTextureWrapT, kClampToEdge);
            gl.BindTexture(kTexture2D, GLuint(previous));
#ifdef _WIN32
            slot.memoryHandle = picture.memoryHandle; // closed when the memory object goes
#endif
            picture.memoryHandle = -1; // Linux: the import owns the fd
            slot.width = picture.width;
            slot.height = picture.height;
            if (!checkError("importing the picture's memory", why))
                return false;
        }
        if (!slot.texture)
        {
            why = "a picture for a slot whose image was never imported";
            return false;
        }
        // The picture is in the image once its ready semaphore is signalled.
        // The slot's previous ready semaphore was waited on a whole cycle
        // ago: deleted now.
        dropSemaphore(slot.ready, slot.readyHandle);
        slot.readyHandle = picture.readyHandle;
        picture.readyHandle = -1;
        slot.ready = importSemaphore(slot.readyHandle);
        const GLenum layout = kLayoutShaderReadOnlyExt;
        gl.WaitSemaphoreEXT(slot.ready, 0, nullptr, 1, &slot.texture, &layout);
        closeHandle(slot.doneHandle); // an older picture's, never signalled
        slot.doneHandle = picture.doneHandle;
        picture.doneHandle = -1;
        return checkError("waiting for the picture", why);
    }

    bool GlPresenter::release(uint32_t slotIndex, std::string &why)
    {
        if (slotIndex >= kSharedSlots)
            return true;
        Slot &slot = m_slots[slotIndex];
        if (!validHandle(slot.doneHandle) || !slot.texture)
            return true;
        clearErrors();
        dropSemaphore(slot.done, slot.doneOpen); // the slot's previous one, long signalled
        slot.doneOpen = slot.doneHandle;
        slot.doneHandle = -1;
        slot.done = importSemaphore(slot.doneOpen);
        const GLenum layout = kLayoutShaderReadOnlyExt;
        gl.SignalSemaphoreEXT(slot.done, 0, nullptr, 1, &slot.texture, &layout);
        gl.Flush(); // the signal reaches the GPU before Vulkan waits for it
        return checkError("releasing a picture", why);
    }
}

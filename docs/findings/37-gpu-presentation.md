# 37. The native renderer's picture shown straight from the GPU

> Superseded in part by findings/38: the window is now SDL3 with a Vulkan
> swapchain, and the pictures are shared with the window's Vulkan presenter
> instead of OpenGL. The slots, their states and the trial marker below
> are unchanged; `gl_present.cpp` was removed.

## 1. What was seen

With the native renderer (findings/34) at 3x scale, 2x2 anti-aliasing,
widescreen and 60 fps, the levels ran at 45-60 VBlanks a second on the
maintainer's Windows machine, with the GPU about 70% busy
(findings/35 s.16). The game thread spent 31% of its time waiting for
room in the renderer's queue: the renderer was the limit, but the GPU
was not full.

## 2. Why

Every picture the renderer presented went through the CPU:

1. the CRT output was drawn on the GPU (1920x1344 at 3x);
2. it was copied into a host buffer, and the renderer thread waited for
   the GPU to finish (a fence wait);
3. the 10 MB of pixels were copied into a `std::vector` and handed to the
   window thread;
4. the window thread copied them again and uploaded them to an OpenGL
   texture (raylib's `UpdateTexture`), which crossed the PCI bus back to
   the same GPU.

Step 2 is the expensive one: while the renderer thread waits, it records
no work for the next VBlank, so the GPU and the CPU take turns instead
of overlapping. `BEN10_NATIVE_READBACK=async` hides the wait by one
VBlank, but keeps the copies and the bus traffic.

## 3. The change

The window is raylib (OpenGL 3.3); the renderer is Vulkan (Granite). The
picture stays on the GPU by sharing memory between the two APIs:

- **Vulkan side** (`native_renderer.cpp`, `presentShared`): the CRT output
  is drawn as before (`drawOutput`), then copied on the GPU into one of
  three images created with exportable memory
  (`IMAGE_MISC_EXTERNAL_MEMORY_BIT`, a dedicated allocation). The image is
  released to the external queue family in
  `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`. Two binary semaphores are
  exported with each picture: *ready* (Vulkan signals it after the copy)
  and *done* (OpenGL signals it when the window stops drawing the image;
  the next copy into that image waits for it).
- **OpenGL side** (`gl_present.cpp`, `GlPresenter`): on the window thread,
  with raylib's context current, the image's memory is imported once per
  image (`GL_EXT_memory_object` with `_fd` on Linux, `_win32` on Windows)
  as a texture (`glTexStorageMem2DEXT`, optimal tiling). Each picture's
  *ready* semaphore is imported and waited on (`glWaitSemaphoreEXT`, a GPU
  wait, the CPU does not block); when the window moves to a newer picture
  it signals the old one's *done* semaphore (`glSignalSemaphoreEXT`, then
  `glFlush` so the signal is submitted before Vulkan waits for it). The
  OpenGL functions come from GLFW's `glfwGetProcAddress` (raylib contains
  GLFW); no loader library is added.
- **Window loop** (PS2Recomp patch 0105, `setHostGpuFrameSource`): before
  each draw the window asks the port for a texture; with one, it draws
  that texture where it drew the uploaded pixels (same placement, filter,
  aspect and widescreen pillarboxing); without one, the pixel path runs
  unchanged.
- **Hand-over** (`native_install.cpp`): each slot is Free, Published (the
  newest picture, not yet taken), Displayed (being drawn by the window) or
  Released (the window signalled *done*; the renderer's next copy into it
  waits for that semaphore). With three slots one is always free. A
  Published picture the window never took is replaced by a newer one (its
  semaphore handles closed; a new image's memory handle kept for that
  slot's next picture, since the window never imported it).

This follows Granite's own OpenGL interop test (`tests/gl_interop_test.cpp`
in Granite): one exported semaphore per signal/wait pair, dedicated
memory, `CloseHandle` after `glTexStorageMem2DEXT` on Windows (the import
does not keep the handle), file descriptors consumed by the import on
Linux.

## 4. When it is not used

The first window frame decides, and the log says which path is used
(`[gs-native] presentation: ...`):

- the Vulkan device cannot export memory and semaphores;
- OpenGL lacks `GL_EXT_memory_object`, `GL_EXT_semaphore` or their
  handle extensions;
- OpenGL runs on another GPU than Vulkan (device UUID, or LUID on
  Windows, compared): a laptop can give the window its integrated GPU;
- `BEN10_NATIVE_PRESENT=readback`.

Then the picture is copied back as before. An OpenGL error while
importing or synchronising, or a failure to create or export an image,
switches to the copy back for the rest of the run, with a log line. The
status line every 600 VBlanks counts the pictures shared and the ones
replaced before the window drew them.

## 5. Verified

- Linux, the test machine (Mesa's software Vulkan, lavapipe, and software
  OpenGL, llvmpipe, under Xvfb): lavapipe has no
  `VK_KHR_external_semaphore_fd`, so Granite reports no external support;
  the log says `presentation: copied back to the CPU (the Vulkan device
  cannot export memory and semaphores)` and the game runs to the title
  menus as before, the status line counting 0 pictures shared. The
  shared path itself could not run there.
- The PS2Recomp patch chain (0001-0105) applies in order to a clean
  checkout of the pinned commit.
- Windows: untested at the time of writing. AMD's OpenGL driver has
  exposed `GL_EXT_memory_object(_win32)` and `GL_EXT_semaphore(_win32)`
  since Adrenalin 18.8.1; NVIDIA's has them too. One AMD report says
  `glGetUnsignedBytevEXT` (the device LUID query) was missing: the GPU
  comparison is then skipped (the log says so) rather than turning the
  path off.

## 6. First Windows run: a crash in AMD's OpenGL driver

The first run on Windows (AMD Radeon RX 6750 XT, Adrenalin driver,
OpenGL 3.3 core context) chose the shared path (`presentation: straight
from the GPU`) and stopped about a second later: an access violation
writing near address 0 inside `atio6axx.dll` (AMD's OpenGL driver), on a
thread the driver starts itself (the stack ends in `KERNEL32` thread
start, no port code on it).

The likely cause: the code closed each Windows handle (`CloseHandle`)
right after `glImportMemoryWin32HandleEXT` / `glImportSemaphoreWin32HandleEXT`
returned, and deleted each imported semaphore right after waiting on or
signalling it. That is what the specification allows, and what Granite's
interop test does, but AMD's driver runs OpenGL commands on its own thread
after the call returns; an object or handle gone by then fits a write near
a null pointer. Not confirmed: no driver symbols.

Changed:

- every imported object, and its Windows handle, now stays alive until
  that slot's next picture replaces it (the memory handle until the
  memory object is deleted; a ready or done semaphore until the slot's
  next one);
- a marker file, `gpu-presentation-trial.txt` in the working folder, is
  written when the shared path starts and removed after 300 pictures. A
  run that dies before that leaves it, and the next run copies pictures
  back, with a log line naming the file. Deleting it, or
  `BEN10_NATIVE_PRESENT=gpu`, tries the shared path again. A driver crash
  cannot be caught inside the program, so this keeps one crash from
  turning into a game that never starts.

Linux (fallback path) checked again. Windows, after this change (AMD
Radeon RX 6750 XT, 3x scale, 2x2 anti-aliasing, widescreen, 60 fps): the
shared path ran, every 1-second window of the frame-rate log showed 60
game frames in 60 VBlanks (longest frame 18-24 ms), the game waited for
the renderer once per 10 s, and the maintainer reported a large
improvement over the copy back.

Later (findings/74): a normal close removes the marker, and the copy back
takes over after two stopped runs in a row instead of one.

## 7. Open

- The window still waits for the monitor's refresh (raylib's swap); the
  game paces itself by VBlanks, not by the window.
- The 2D overlay of the port (debug UI) is drawn by raylib over the same
  texture and is unaffected.
- Further costs once the copy is gone: the GS frontend's parse on the
  game thread, the renderer's draws (8,000 a VBlank in fights), VU1.

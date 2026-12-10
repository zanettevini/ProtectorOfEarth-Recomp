# 38. The window on SDL3, the picture through a Vulkan swapchain

## 1. What was seen

The port's window came from PS2Recomp's runtime, built on raylib. raylib
always opens the window with an OpenGL context: keyboard, gamepads and
sound also went through it. Every GPU renderer of the port is Vulkan
(paraLLEl-GS, findings/27; the native renderer, findings/34), so each
picture had to cross into OpenGL:

- copied back to the CPU and uploaded again (findings/35 s.16: the native
  renderer's thread waited for the GPU, the GPU ran at about 70%);
- or shared between the two APIs (findings/37), which removed the copy and
  held 60 VBlanks a second on the maintainer's machine, but first crashed
  inside AMD's OpenGL driver (findings/37 s.6) and depends on the OpenGL
  driver's interop extensions.

On Windows one window cannot have both an OpenGL context and a Vulkan
swapchain, so drawing with Vulkan into the window means replacing raylib.

## 2. What replaced what

| raylib (before) | now |
|---|---|
| window, events, F11 fullscreen | SDL 3.4.22 window (`SDL_WINDOW_VULKAN`), PS2Recomp patch 0106 |
| keyboard, gamepads (GLFW) | SDL keyboard state (by key position) and SDL's gamepad API, under raylib's names so PS2Recomp's pad code is unchanged |
| OpenGL texture drawn each frame | `src/host/vk_presenter.cpp`: Granite's WSI swapchain on the window, a device of its own |
| `AudioStream` callback for the SPU2 output | `SDL_OpenAudioDeviceStream` with a callback (`src/audio/spu2_device.cpp`) |
| ImGui debug panel (rlImGui) | left out (it needs raylib; it was already off in this port) |

SDL is downloaded at configure time (pinned commit, static library, zlib
licence), like raylib before it.

## 3. The presenter

PS2Recomp's SDL3 host (patch 0106) owns the window loop: it pumps SDL's
events, applies the window requests (`setHostWindowSize`,
`setHostFullscreen`, F11) and calls a *presenter* set with
`PS2Runtime::setHostPresenter`. The port's presenter
(`src/host/vk_presenter.cpp`, installed by `pgs_mirror.cpp`'s set-up for
every GS mode):

- creates a Vulkan instance with SDL's surface extensions, picks a device
  that can present to the window's surface, and lets Granite's WSI make
  the swapchain (FIFO: vertical sync, the loop runs at the display's
  refresh rate; `BEN10_VSYNC=0` presents without waiting). The swapchain
  format is UNORM: the picture's bytes go to the display unchanged;
- draws one triangle over a viewport that keeps the picture's aspect ratio
  (`setDisplayAspect`: 4:3, or 16:9 in the game's widescreen mode,
  findings/36), black around it, with nearest or bilinear sampling
  (`setPresentationFilter`);
- shows either the runtime's pixels (CPU GS, paraLLEl-GS, the native
  renderer copying back), uploaded to an image of the picture's size, or
  the native renderer's pictures straight from GPU memory (s.4).

Without a presenter (`BEN10_PRESENTER=sdl`, or a build without the native
renderer), or when it cannot start (no Vulkan device can draw into the
window), the host draws the pixels with SDL's 2D renderer (Direct3D 11 or
12, OpenGL or Vulkan, whichever SDL finds), with vertical sync. The log
says which (`[host] presenter: Vulkan on ...` or `[host] SDL 2D
renderer: ...`).

## 4. The native renderer's pictures without a copy

Findings/37's machinery stays (three slots, the slot states, the trial
marker), with the presenter's Vulkan device in place of OpenGL:

- the renderer copies each picture into a slot image with exportable
  memory and releases it to the external queue family in
  `READ_ONLY_OPTIMAL` (the layout Granite samples in); it exports a binary "ready" semaphore
  signalled after the copy;
- the presenter imports the image's memory once per image (Vulkan
  external memory, a dedicated allocation, the renderer's exact creation
  parameters), imports the ready semaphore and waits on it, and acquires
  the image from the external queue family before sampling it;
- when the presenter stops showing a picture it creates an exportable
  semaphore, signals it after the frame that last read the picture, and
  hands it to the renderer, which imports it and waits on it before its
  next copy into that image. (With OpenGL the renderer created this
  semaphore and OpenGL signalled an import of it; Granite's own interop
  test uses this direction, the signalling side creating the semaphore.)

Granite's imports take the handles and close them themselves, right after
the synchronous Vulkan import: the early-close problem of AMD's OpenGL
driver (findings/37 s.6) does not arise.

Sharing is decided once both devices exist (`decideSharing` in
`native_install.cpp`): both must support external memory and semaphores
and be the same GPU (device UUID), `BEN10_NATIVE_PRESENT=readback` must
not be set and the trial marker (`gpu-presentation-trial.txt`) must not
be there. Otherwise the renderer copies pictures back and the presenter
uploads them; the log names the reason.

## 5. Verified

- Linux (Xvfb, X11 video driver, Mesa's software Vulkan, lavapipe):
  - the Vulkan presenter starts (`[host] presenter: Vulkan on llvmpipe`),
    makes a 640x448 swapchain and shows the title screen with the right
    colours (byte order R, G, B, A kept);
  - the keyboard works through SDL: Enter on the title opens the main
    menu (X11 key events from `xdotool`);
  - `BEN10_WINDOW=1280x720` resizes the window: the swapchain is made
    again at 1280x720; with `BEN10_WIDESCREEN=1` the picture fills it at
    16:9, nothing stretched;
  - `BEN10_PRESENTER=sdl`: SDL's 2D renderer (OpenGL there) shows the same
    picture;
  - the native renderer reports `presentation: copied back to the CPU (the
    native renderer's Vulkan device cannot export memory and semaphores)`:
    lavapipe has no external semaphores, so the shared path (s.4) cannot
    run there; the copied-back pictures go through the presenter;
  - memory stays flat with the CPU GS and the native renderer (about 300
    MB after a minute); with paraLLEl-GS it grows about 55 MB a second
    until the sandbox stops the run, with the presenter and with SDL's 2D
    renderer alike: the known paraLLEl-GS-on-lavapipe growth (findings/29
    s.4, findings/31 s.4), not the window;
  - no sound device in the sandbox: `[spu2] no sound output (ALSA: ...)`,
    the game runs on;
  - F11 could not be checked (Xvfb has no window manager).
- Windows: untested at the time of writing.

## 6. Notes

- SDL's configure on Linux stops for any missing optional X11 extension;
  the two whose headers are often missing and that the runtime does not
  use (XScrnSaver, XTest) are turned off in patch 0106. Sound on Linux
  uses what SDL finds at configure time (ALSA at least; PulseAudio or
  PipeWire need their development packages installed).
- Gamepad rumble is available to the runtime (`ps2HostRumble`); the
  game's vibration commands are not connected to it yet.

## 7. Open

- The Windows run: picture, F11, window resizing, controls (keyboard and
  gamepad), sound, the native renderer's shared pictures.
- High refresh-rate displays: the loop runs at the display's rate and
  draws the newest picture each time (the game still makes 60 or 30).

# 29. paraLLEl-GS draws the window (decision D4 step 2)

Status: works on Linux (Mesa lavapipe) and on Windows (AMD RDNA2, Vulkan 1.4).

## 1. What was asked

Decision D4 moves the GS to the GPU in three steps. Step 1
([findings/27](27-parallel-gs-mirror.md)) runs paraLLEl-GS beside the CPU
GS and compares them. Step 2, this finding: the window shows paraLLEl-GS's
picture, behind an option, with the CPU GS's picture as the default. Step 3
(later) has paraLLEl-GS answer everything the CPU GS does, so the CPU GS
can be turned off.

## 2. Where the window's picture comes from

The runtime's window loop (`PS2Runtime::run`, `ps2_runtime.cpp`, the
window thread) calls `UploadFrame` once per host frame. `UploadFrame`
latches the CPU GS's presentation frame once per guest VBlank
(`GS::latchHostPresentationFrame`), copies it as R8G8B8A8
(`copyLatchedHostPresentationFrame`, which applies PMODE, the two CRT
circuits and the interlace handling of [findings/28](28-interlace-presentation.md)),
pads it into a 640x512 texture and uploads it; the loop then draws the
texture scaled to the window, keeping the aspect ratio.

Nothing in that path could take a picture from elsewhere, so PS2Recomp
patch 0090 adds one hook: `PS2Runtime::setHostFrameSource(source, userData)`.
When a source is set, `UploadFrame` calls it instead of the CPU GS's latch
and copy. The source returns true with a new picture (width, height, R,G,B,A
bytes, top row first) or false to keep the last one on screen. The upload,
the 640x512 clipping and the scaling are shared with the CPU path. With no
source (the default) the old code runs unchanged.

A callback rather than a second GS backend, because only the picture
changes source in this step: the game still reads GS memory back
(local-to-host transfers), waits on CSR events (FINISH, SIGNAL, VSINT) and
the runtime still uses its GIF shortcuts, all answered by the CPU GS.

## 3. The show mode

`src/gs/pgs_mirror.cpp` (built with `BEN10_PARALLEL_GS=ON`) gets a second
mode, `BEN10_GS_GPU=show`:

- The mirror of step 1 runs as before: every GIF packet goes to both GS,
  and the game's VBlank handler (0x0012E5F8) queues a scanout with the
  privileged registers (SMODE1 filled in as 0x4504, findings/27).
- On its own thread, paraLLEl-GS's scanout is read back at every VBlank
  (`force_progressive` and `anti_blur`, the same as the mirror's dumps)
  and handed to the window under a small lock. Every pixel is made opaque:
  the CRT output has no alpha and the window draws with blending.
- With nothing displayed (both circuits off), the window shows black, as a
  TV would.
- The window takes the newest frame; frames it misses are skipped, so the
  window never falls behind the GPU.
- Comparisons (`BEN10_GS_GPU_CHECK_EVERY`) are off by default in this
  mode: each one waits for the GPU and copies both GS memories.
  `BEN10_GS_GPU_CHECK_EVERY=300` turns them back on, with
  `BEN10_GS_GPU_DUMP` as in findings/27.
- Startup waits for paraLLEl-GS's Vulkan device. When none can be used,
  the log says so and the CPU GS keeps drawing the window.
- The status line every 600 VBlanks also counts the frames scanned out
  and the frames the window uploaded.

The cost over the mirror: one 640x448 copy from GPU to host memory per
VBlank, on the GPU thread (not on the game's threads). Two ways to take
it, chosen by `BEN10_GS_GPU_READBACK`:

- `wait` (default): the GPU thread waits for each VBlank's copy, so the
  window gets that VBlank's picture as soon as the GPU has drawn it.
- `async`: the copy is started at the VBlank and taken at the next one
  (`Device::scanoutAsync`), so the GPU thread does not wait for the GPU
  but the picture reaches the window one VBlank (16.7 ms) later.

The status line reports which is used and how long the GPU thread waited
for the copies (mean and worst), to choose between them on a real GPU.

## 4. How it was checked

On Linux with lavapipe (Mesa's CPU Vulkan driver, no GPU), under Xvfb,
with the same scripted run as findings/27: the boot notices, the logos and
the title screen, with window screenshots every 30 seconds.

## 5. Results

- `BEN10_GS_GPU=show`: the log reports paraLLEl-GS running on lavapipe and
  drawing the window. The window showed, in order, black, the "Loading"
  notice, the auto-save notice, the legal text and the title screen
  ("Press Start"), drawn by paraLLEl-GS: the status lines count 1,666
  scanouts read back and 1,511 frames uploaded by the window (the window
  skips the frames it misses, s.3). No scanout had nothing displayed. No
  vertical jump was seen in the screenshots (paraLLEl-GS's
  `force_progressive` weaves the fields, as the CPU path does since
  patch 0089).
- lavapipe draws on the CPU, so it falls behind: the GPU queue reached its
  64 MB limit and the game waited for it 435 times in about two minutes.
  At about 130 seconds the run was stopped by the sandbox's memory limit
  (7 GB), as the mirror's long runs were on lavapipe (findings/27); this
  says nothing about a real GPU.
- Default (no `BEN10_GS_GPU`), same build: the log says paraLLEl-GS is
  built but off, and the window shows the CPU GS's picture (the ESRB
  screen at 31 s), as before.
- PS2Recomp's tests with patches 0001-0090: 457/457.
- Second run (patches 0001-0093, findings/27 s.9): SMODE1 now comes from
  the runtime's `SetGsCrt` (0x740804504 at every VBlank in
  `BEN10_TRACE_DISPLAY`) and paraLLEl-GS still draws the boot screens.
  Readback waits on lavapipe, where the "GPU" is the CPU and the numbers
  say little about a real GPU: `wait` mean 25.8 ms (worst 226 ms),
  `async` mean 13.6 ms (worst 205 ms); both showed the same screens.

## 5b. Windows (2026-12-04)

Run by the maintainer on Windows with an AMD RDNA2 GPU (Vulkan 1.4), clang
build with patches 0001-0094, through the menus and into the first level:

- `BEN10_GS_GPU=show` (readback `wait`): the game at 30 frames a second
  throughout, the GPU never fell behind (`the game waited for the GPU 0
  times`, queue empty). Readback wait per VBlank: mean 1.2 ms in the menus
  rising to 2.0 ms in the level, worst 5.8 ms. The window uploaded about
  89% of the scanouts (it skips the ones it misses, s.3). ALASD.IRX not
  loaded, sound as before.
- `BEN10_GS_GPU_READBACK=async`: mean wait 0.01-0.03 ms, worst 7.8 ms,
  30 frames a second; the maintainer felt no difference in the controls.
  The default stays `wait` (the picture one VBlank sooner, for about 2 ms
  of the GPU thread's time, not the game's).

## 6. Open

- ~~Windows on the AMD GPU: the picture, the frame rate, and any added
  input lag.~~ Done, s.5b.
- Upscaling (paraLLEl-GS's super-sampling) would give pictures larger than
  the runtime's 640x512 texture; the hook would need the texture to follow
  the source's size first.
- Step 3: paraLLEl-GS answers readbacks and events, and the CPU GS is off.

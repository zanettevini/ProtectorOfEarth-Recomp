# patches/ps2recomp/

Our fixes to [PS2Recomp](https://github.com/ran-j/PS2Recomp). The
`thirdparty/PS2Recomp` submodule stays at the pinned commit (`e563698`); the
`CMakeLists.txt` applies these patches in order at configure time, only the
ones not applied yet. Each file starts with a header: what broke, why, the
fix and how it was found.

| Patch | What | Found in |
|---|---|---|
| `0001-cmake-paths-as-submodule.patch` | CMake paths relative to the file itself, so it works as a submodule | findings/14 s.2 |
| `0002-lq-sq-align-address.patch` | LQ/SQ align the address to 16 bytes | findings/14 s.5 |
| `0003-sqrt-s-reads-ft.patch` | SQRT.S reads its operand from `ft` (R5900), not `fs` | findings/14 s.5 |
| `0004-cvt-w-s-truncate-and-saturate.patch` | CVT.W.S truncates toward zero and saturates | findings/14 s.5 |
| `0005-padduh-psubuh-saturate.patch` | PADDUH/PSUBUH saturate | findings/14 s.5 |
| `0006-kernel-data-in-kernel-ram.patch` | The runtime's own guest data (RPC/TLS pools, SIF command packets, callback stacks) moves to EE kernel RAM; the game's heap may grow up to the main stack | findings/15 s.15 |
| `0007-vu-max-mini-raw-bits.patch` | VU1 MAX/MINI compare raw bits and do not flush denormals (games use MAX as a move of integer data) | findings/18 s.9 |
| `0008-vu0-discard-vf0-writes.patch` | VU0 macro mode: writes to VF0 (QMTC2, LQC2, macro ops) and VI0 are discarded, as on hardware | findings/18 s.11 |
| `0009-mmi-word-halfword-permutes.patch` | MMI PROT3W, PEXEW, PEXCW, PEXEH, PEXCH move the right elements | findings/18 s.12 |
| `0010-vu0-macro-memory-ops.patch` | VU0 macro VLQI/VSQI/VLQD/VSQD/VILWR/VISWR use VU0 data memory; VSQI/VSQD operand fields | findings/18 s.12 |
| `0011-pad-keyboard-wasd-left-stick.patch` | Pad backend: W/A/S/D drive the left analog stick (arrows stay the D-pad) | findings/18 s.13 |
| `0012-cd-shared-sector-numbers.patch` | CD: sceCdSearchFile on the EE uses the IOP's virtual-disc LSNs, so LSNs the game passes to IOP modules match; faster `ownsRamRange` | findings/19 s.3 |
| `0013-vu-interpreter-hot-path.patch` | VU interpreter: cheaper hot path (pipeline commit only when due and only valid slots, fast XGKICK drain, decoded pairs by reference and decoded lazily after a code upload, bit scans for VI/lanes, inline operand normaliser); same results and cycle counts | findings/19 s.9, findings/20 |
| `0014-gs-cpu-row-bands.patch` | GS CPU backend: `SetRowBand` draws only some rows, so several backends can draw one picture on several threads with the same bytes | findings/20 s.7 |
| `0015-pad-only-port-0.patch` | Pad: only port 0, slot 0 has a controller; other ports report DISCONNECTED and read nothing (they mirrored player 1 before) | findings/20 s.9 |
| `0016-gs-cpu-palette-cache.patch` | GS CPU backend: the final colour of each CLUT index (after TEXA) is kept per draw state and rebuilt after a CLUT load; same results | findings/20 s.11 |
| `0017-pad-keyboard-with-gamepad.patch` | Pad backend: the keyboard is read even when a host gamepad is connected (it was switched off entirely); logs which gamepad was found | findings/20 s.16 |
| `0018-vu1-shared-pair-step.patch` | VU1 interpreter: the per-pair step is a header function shared with translated code; a resolver can hand the interpreter one function per pair (VU1 only); decoded-pair types public | findings/21 |
| `0019-vu1-inline-upper-and-hazards.patch` | VU1 interpreter: `execUpper`, `calculatePairReadyCycle` and `markPairWrites` inline in headers, so translated pairs fold through them; same results | findings/21 s.3 |
| `0020-vu1-inline-fmac-shared-upper.patch` | VU1 interpreter: FMAC result/flag helpers inline; `execPairWith` takes the upper executor (translated code shares one per upper word); the commit pass clears only the valid flag; same results | findings/21 s.3 |
| `0021-vu1-inline-lower-executor.patch` | VU1 interpreter: lower executor in an inline header (`execLowerInline`, not included by `ps2_vu1.h`); `execPairWith` takes the lower executor too; same results | findings/21 s.3 |
| `0022-vu1-immediate-vf-acc-writes.patch` | VU1 interpreter: translated pairs write VF/ACC results at issue (hazard tracking and the end-of-program flush unchanged); the interpreter keeps its queues; same results and cycle counts | findings/21 s.3 |
| `0023-vu1-fmac-inline-msvc.patch` | VU1 interpreter: the FMAC result/flag model is forced inline on GCC/Clang only; on MSVC plain `inline` (forcing it into every opcode case made one translated file need over 30 GB to compile); same results | findings/21 s.6 |
| `0024-vu1-xgkick-reset-without-buffer.patch` | VU1 interpreter: resetting the XGKICK state at each program start and each XGKICK no longer zeroes its 64 KB packet buffer (only read below what was copied in); same results | findings/21 s.8 |
| `0025-vu1-executors-per-word-templates.patch` | VU1 interpreter: upper and lower executors as templates on the instruction word (`execUpperT`/`execLowerT`, every opcode case under `if constexpr`), so translated code compiles only its word's case on any compiler; FMAC model forced inline again; same results | findings/21 s.9 |
| `0026-vu1-fmac-fast-path.patch` | VU1 interpreter: exact fast path for the FMAC flag model (no extended-precision recomputation when the float result is a comfortably normal number); same results | findings/21 s.10 |
| `0027-vu1-translated-writes-at-issue-flags-on-demand.patch` | VU1 interpreter: translated code writes stores and latency-1 VI writes at once; the flag pipeline is an issue-order ring applied when flags are read; same results and cycle counts | findings/21 s.14 |
| `0028-vu1-inline-cycle-checks-const-hazards.patch` | VU1 interpreter: per-cycle commit/XGKICK checks inline; translated pairs get the hazard check and write marking unrolled at compile time (pair as a template argument); same results | findings/21 s.15 |
| `0029-vu1-unroll-lanes-loophead-check.patch` | VU1 interpreter: 4-lane loops of the executors and FMAC model unrolled on GCC/Clang; loopHead checks the commit's due cycle inline; same results | findings/21 s.16 |
| `0030-vu1-fmac-operands-once-normalize-fast.patch` | VU1 interpreter: product operands read once per FMAC instruction; normalizeOperand returns at once for exponents 1..254; same results | findings/21 s.17 |
| `0031-vu1-immediate-write-sequence-only-when-queued.patch` | VU1 interpreter: immediate VF/ACC/VI writes take a write sequence only when an older write is queued; same results | findings/21 s.18 |
| `0032-vu0-native-resolver.patch` | VU interpreter: a second resolver hook for the VU0 instance (setNativeResolverVu0), so VU0 microprograms can run translated pairs too; none by default | findings/21 s.19 |
| `0033-vu1-fmac-flags-four-lanes.patch` | VU interpreter: FMAC flags and operand normalisation four lanes at a time with SSE2 when every written lane is in the plain range; same results | findings/21 s.20 |
| `0034-async-vif1-worker.patch` | Optional VIF1/VU1 worker thread (`PS2Memory::setAsyncVif1`, off by default): a VIF1 transfer runs beside the EE and completes for it at fixed points of the EE's execution (register accesses, idle, the next VBlank) | findings/21 s.22 |
| `0035-vu1-fmac-operands-zero-results-in-place-writes.patch` | VU interpreter: FMAC product operands four lanes at a time, exact model out of line, zero results with a zero operand on the fast path, no save/restore around in-place immediate writes; same results | findings/21 s.23 |
| `0036-gs-bilinear-inline-rounding.patch` | GS CPU backend: bilinear filter rounds channels inline instead of calling `lround`; same results | findings/20 s.20 |
| `0037-vu1-translated-blocks.patch` | VU interpreter: the per-pair step for the body of a translated block (no PC/branch/end tail, only the checks that can matter, hazard check on the lanes not settled at build time); for translated code only | findings/21 s.24 |
| `0038-vu1-immediate-vi-loads-cheaper-fmac-entry.patch` | VU interpreter: VI loads (ILW/ILWR) written at issue in translated code, FMAC flag entry written once, operand normalisation without blends in the common case, `readBranchVi` inline; same results | findings/21 s.25 |
| `0039-gs-bilinear-four-channels.patch` | GS CPU backend: the four channels of a bilinear texture sample filtered at once with SSE2; same results bit for bit | findings/20 s.22 |
| `0040-gs-texel-reads-and-constant-fills.patch` | GS CPU backend: the four texels of a bilinear sample read with one format dispatch, the palette key checked once per sample, untextured sprites whose writes do not depend on memory written with values worked out once; same results bit for bit | findings/20 s.23 |
| `0041-gs-triangle-four-pixels.patch` | GS CPU backend: triangle edge tests four pixels at a time with SSE2, colour and S/T/Q interpolated as vectors; same results bit for bit | findings/20 s.24 |
| `0042-gs-per-primitive-setup-inline-pixel-steps.patch` | GS CPU backend: buffer and texture state decoded once per primitive, the palette key checked once per primitive, the per-pixel steps forced inline, Z tested before the frame is read; same results bit for bit | findings/20 s.25 |
| `0043-vif1-worker-thread-name.patch` | The optional VIF1/VU1 worker thread names itself `VIF1Worker`, for profilers and thread lists | findings/20 s.26 |
| `0044-vif1-unpack-fast-paths.patch` | VIF1 UNPACK: V4-32 copied in bulk, other formats stored whole, when there is no write mask and no row addition; same results | findings/20 s.27 |
| `0045-vu-flag-ring-compact-entries.patch` | VU flag ring: compact entries (due cycle, MAC, ready-to-apply status word, one byte of write bits); materializeFlags loads and stores the registers once per read; same results | findings/20 s.28 |
| `0046-vu-flag-results-left-out-in-blocks.patch` | VU: translated blocks may mark upper instructions whose MAC and status no flag instruction reads; their flag entry is left out when it would set only sticky bits already set; such blocks start only when they cannot run out of cycles | findings/20 s.28 |
| `0047-vu-block-bodies-without-budget-checks.patch` | VU: translated block bodies skip the cycle-budget checks (blocks start only when the body fits in the budget); no per-cycle copy of the cycle count; same results | findings/20 s.29 |
| `0048-vu-native-coverage-counters.patch` | VU: counts, per unit, the calls into translated code and the pairs the run loop hands to the interpreter (in total, by reason and per PC), readable from any thread | findings/21 s.27 |
| `0049-gs-one-address-per-pixel.patch` | GS CPU backend: the frame and Z addresses of a pixel computed once each (32-, 24- and 16-bit formats), the word read and written in place; same results | findings/20 s.30 |
| `0050-iop-kernel-one-pass-scheduling.patch` | IOP kernel: the next thread and the earliest wake cycle found in one pass over the threads; dead threads looked for only after one was marked; same scheduling | findings/20 s.31 |
| `0051-gs-texture-read-overlay.patch` | GS CPU backend: the texture page buffer can take pages from an overlay of page copies (texture and CLUT reads), so a banded renderer can run an upload ahead of draws that still read the old pages; nothing changes without one | findings/20 s.32 |
| `0052-vu-skip-zero-register-reset.patch` | VU: translated block pairs that never write VF0 or VI0 (asked of the executors at translation time) skip resetting them; same results | findings/20 s.33 |
| `0053-gs-quad-texel-reads-fewer-pixel-checks.patch` | GS CPU backend: bilinear texel addresses by row and column, fog interpolated only with FGE, no per-pixel scissor/band checks where the loops already clip; same results | findings/20 s.34 |
| `0054-mmi-128-bit-hi-lo.patch` | MMI: HI and LO as 128 bits in PMFHI/PMFLO/PMTHI/PMTLO/PMTHL/PMFHL and the parallel multiplies and divides (they were treated as 32-bit; the game's 36 PMULTH + PMFHL.UW got wrong values) | findings/14 s.8 |
| `0055-fpu-compares-and-max-min-in-ps2-order.patch` | FPU: C.EQ/C.LT/C.LE and MAX.S/MIN.S order the bits as PS2 floats (0x7FFFFFFF is the largest value, not NaN; exponent 0 compares as zero) | findings/14 s.8 |
| `0056-vu0-macro-div-sqrt-rsqrt.patch` | VU0 macro mode: VRSQRT divides fs (it computed 1/sqrt(ft)); VDIV by zero and roots of negatives as PCSX2's and the runtime's VU interpreters | findings/14 s.8 |
| `0057-gs-alpha-blend-three-channels-at-once.patch` | GS CPU backend: alpha blending of R, G and B in one SSE4.1 vector, each selector chosen once; same results | findings/20 s.35 |
| `0058-gs-palette-filled-once-per-clut-key.patch` | GS CPU backend: the palette (CLUT after TEXA) filled for all 256 indices when its key changes, no per-texel lookup check; same results | findings/20 s.36 |
| `0059-gs-c32-quad-read-inline.patch` | GS CPU backend: C32 bilinear quads read inline in the sampler (quad templates in the header); same results | findings/20 s.37 |
| `0060-gs-wrap-mode-once-per-coordinate-pair.patch` | GS CPU backend: the wrap mode of a bilinear sample's two columns and two rows dispatched once per pair; same results | findings/20 s.38 |
| `0061-gs-indexed-quad-reads-inline.patch` | GS CPU backend: indexed (P8, P4, P8H, P4HL, P4HH) bilinear quads read inline as C32 already was; same results | findings/20 s.39 |
| `0062-gs-bits-per-pixel-table.patch` | GS: `bitsPerPixel` as a constexpr table instead of a switch (asked per pixel); same results | findings/20 s.40 |
| `0063-vu-translator-probes-call-upper-out-of-line.patch` | VU: the translator's probes call the upper executor out of line (MSVC needed over 6 GB for the translator); same translated code | findings/19 s.11 |
| `0064-ee-scheduler-no-vblank-catch-up.patch` | EE scheduler: a late VBlank leaves no debt, so the game no longer runs too fast after a slow stretch | findings/20 s.43 |
| `0065-gs-skip-setup-for-bands-without-rows.patch` | GS: a row band skips the per-primitive setup of a primitive with no row in it; a 4-bit palette is looked up once (16 entries); same pixels | findings/20 s.44 |
| `0066-release-mode-options-for-clang-cl.patch` | Build: release options clang-cl accepts (it stopped at `/Qspectre-`), so the Windows build can use clang-cl; MSVC builds unchanged | findings/19 s.12 |
| `0067-gs-cpu-backend-clut-hash.patch` | GS: `ClutHash()` (the palette as a hash), for the async backend's check that a render-target pass repeats the previous one | findings/20 s.47 |
| `0068-vu-translated-pair-lambdas-inline.patch` | VU: the lambdas that run a translated pair's instructions are forced inline (GCC/Clang); same code, fewer calls | findings/21 s.30 |
| `0069-vu-xgkick-step-inline.patch` | VU: the per-cycle XGKICK step inline when the cycle only adds credit; same results | findings/21 s.30 |
| `0070-vu-block-local-ready-cycles.patch` | VU: translated block bodies keep the ready cycles of their writes in locals and write them when the body ends; same results | findings/21 s.31 |
| `0071-vu-fmac-product-operands-once.patch` | VU: the FMAC flag check takes the product operands the executor already normalised; broadcast lanes normalised once; same results | findings/21 s.32 |
| `0072-vu-upper-known-normalised-operands.patch` | VU: translated upper instructions copy operands the translator knows are normalised instead of normalising them again; same results | findings/21 s.32 |
| `0073-vu-xgkick-step-as-event.patch` | VU: one event check per VU cycle (commits and PATH1); the PATH1 (XGKICK) step only at the cycles a qword moves; same results | findings/21 s.33 |
| `0074-vu-block-flag-elide-and-branch-backup-at-build-time.patch` | VU: translated block bodies give the flag-elide choice to the executor at build time and record the VI branch backup only where a branch can read it; same results | findings/21 s.34 |
| `0075-vu-external-runner-hook.patch` | VU: a hook that lets a port run the VU programs on its own VU model (execute/resume/reset handed to it); nothing changes without one | findings/21 s.35 |
| `0076-iop-native-import-libraries.patch` | IOP: a port can answer an IOP library's imports (for example libsd) with native functions while the module calling it is interpreted; scheduled guest callbacks get a second argument; nothing changes without a registered library | findings/23 |
| `0077-iop-lwl-lwr-merge-pending-load.patch` | IOP interpreter: LWL/LWR in each other's load delay slot merge with the pending load (an unaligned word read lost half its bytes: the game's right-channel volumes) | findings/23 s.7 |
| `0078-iop-one-memory-arena.patch` | IOP: modules and AllocSysMemory/sceSifAllocIopHeap share one first-fit arena from 0x10000 (the heap had 832 KB above a fixed module area, never reused freed blocks, and ran out: the game skipped its movies) | findings/25 |
| `0079-iop-module-buffer-from-iop-ram.patch` | IOP: sceSifLoadModuleBuffer reads the IRX from IOP RAM (where the EE sent it with sceSifSetDma), then EE memory (it read EE memory only and failed: the Bink movie player's sound module never loaded) | findings/25 |
| `0080-iop-module-start-argc-argv.patch` | IOP: IRX entries are called as start(argc, argv) with argv[0] = the module path, as loadcore does (they got the argument byte count and the raw bytes: the Bink sound module saw the wrong argc and quit) | findings/25 |
| `0081-sif-ee-to-iop-commands.patch` | SIF: the EE's sceSifSendCmd reads its extra-data arguments from $t0/$t1 (EE ABI, not the stack) and delivers the packet to the handler an IOP module registered with sceSifAddCmdHandler (the IOP side kept no handlers: the Bink sound module never got its commands) | findings/25 |
| `0082-iop-native-import-timed-callbacks.patch` | IOP: native import libraries can schedule a native callback at a future IOP cycle (scheduleNativeCall), for modelling DMA such as libsd's looping sceSdBlockTrans | findings/25 |
| `0083-iop-sysclib-wmem-byte-sizes.patch` | IOP sysclib: _wmemcopy/_wmemset take their size in bytes, as PS2SDK's do (ps2xIOP used it as a word count and wrote 4x too much: the Bink sound module erased itself) | findings/25 |
| `0084-ee-cop0-count-follows-ee-clock.patch` | EE: MFC0/MTC0 Count go through the runtime, which keeps Count on the EE scheduler's cycle counter (it was a field nothing advanced: the Bink player's timer stood still) | findings/25 |
| `0085-iop-native-rpc-servers-and-disc-reads.patch` | IOP: a program can serve an RPC SID natively (registerNativeRpcServer, before any guest server) and read disc sectors into host memory (NativeImportCall::readDisc), for native IOP modules such as ALASD | findings/26 |
| `0086-mmi-pinth-pinteh.patch` | EE MMI: PINTH interleaves rt's lower halfwords with rs's upper ones, PINTEH the even halfwords of both (the macros unpacked the wrong halves); the movie player's colour conversion uses PINTEH, so every other pixel lost its colour (vertical stripes in the cutscenes); tests EeTest.Pinth/Pinteh | findings/25 s.9 |
| `0087-gs-cpu-dithering.patch` | CPU GS: DTHE/DIMX dithering on 16-bit frame buffers, after blending and before the clamp and the 5-bit cut (PCSX2's order); the game draws its movies and screens into PSMCT16S with DTHE on; test "DTHE dithers 16-bit frame writes..." | findings/27 s.7 |
| `0088-gs-cpu-integer-sampling-top-left.patch` | CPU GS: triangles and sprites sampled at integer pixel positions with the top-left fill rule (exact 1/16-pixel integers), sprites cover left <= x < right, FST sprite UV keeps its fraction; the boot screens now match paraLLEl-GS exactly; new rasterisation test, eleven tests adjusted to the hardware rules without changing what they check | findings/27 s.7 |
| `0089-gs-present-field-mode-whole-frame.patch` | Host presentation: interlaced FIELD mode (SMODE2 INT 1, FFMD 0) shows the whole frame buffer at every VBlank instead of one field's lines doubled, which made the picture jump one line at 60 Hz; test replaced | findings/28 |
| `0090-host-frame-source.patch` | Runtime: `PS2Runtime::setHostFrameSource`, a callback that supplies the window's picture instead of the CPU GS's latched frame (used by the port's `BEN10_GS_GPU=show` to show paraLLEl-GS's scanout); unchanged when no source is set | findings/29 |
| `0091-setgscrt-smode1.patch` | Kernel: `GsSetCrt` writes SMODE1 for NTSC (mode 2) and PAL (mode 3) as the BIOS does (values from NetBSD's PS2 GS driver), so GPU GS renderers know the video format; mode-number comment corrected; new test | findings/27 s.9 |
| `0092-iop-native-modules.patch` | IOP: `registerNativeModule(name)`: a module the program serves natively is given a module ID (HLE-style, stoppable) without loading or starting its IRX; for modules with no export library; new test | findings/26 s.9 |
| `0093-gs-cpu-colclamp-wrap.patch` | CPU GS: COLCLAMP 0 keeps the low 8 bits of the blended and dithered colour (wraps) instead of saturating, as the GS manual, PCSX2 and paraLLEl-GS do; new test | findings/27 s.10 |
| `0094-gs-cpu-gouraud-colour-rule.patch` | CPU GS: Gouraud colour is floor(value + 1/256), computed exactly from the rasteriser's integer edge values (paraLLEl-GS's rule); random Gouraud triangles go from 1.1% of pixels one step lower than paraLLEl-GS to 0.002%; new test | findings/30 s.4 |
| `0095-gs-cpu-texture-rules-switch.patch` | CPU GS: `GSCpuBackend::SetTextureRules`, two switches (off by default) for paraLLEl-GS's texture rules: `sixteenths` (coordinates and bilinear weights in sixteenths of a texel, halves rounded to even) and `mipmaps` (TEX1 level of detail, MIPTBP1/2 levels, filter by LOD sign); new test | findings/30 s.8 |
| `0096-host-window-presentation.patch` | Runtime window: the texture grows to a host frame source's picture size instead of clipping it to 640x512; `setPresentationFilter` (bilinear or nearest), `setHostWindowSize`, `setHostFullscreen`; F11 toggles borderless fullscreen; unchanged otherwise | findings/32 |
| `0097-async-vif1-delivery-at-slice-end.patch` | EE scheduler: with an async VIF1 delivery limit, the limit is also checked at every time-slice end (`asyncVif1DeliveryDue`), so a guest spinning on its DMAC handler's flag gets the transfer ended on time instead of at the next VBlank; nothing changes without a limit | findings/35 s.6-7 |
| `0098-async-vif1-decoupled-completion.patch` | Async VIF1, opt-in `setAsyncVif1Decoupled`: the worker runs a queue of kicks; the cycle limit, the EE idling and a new kick complete a transfer for the EE without waiting for the worker; register/VU1/GS-CSR accesses and the next VBlank start wait for the queue to drain (`vif1Pending`) | findings/35 s.10 |
| `0099-gif-fqc-clear-on-demand.patch` | `advanceEeTimers` looks GIF_STAT up to clear the FIFO count only after a GIF kick set it (the lookup ran every few dozen EE cycles) | findings/35 s.10 |
| `0100-iop-batched-cycles.patch` | IOP: `runEeCycles` keeps EE cycles until 128 IOP cycles are due, then runs them at once (the scheduler pass ran every 4 IOP cycles) | findings/35 s.10 |
| `0101-async-vif1-vblank-slack.patch` | Async VIF1, opt-in `setAsyncVif1VBlankSlack` (with decoupled completion): at a VBlank start the EE waits only for the kicks made before the previous VBlank start (one frame of slack for the worker); `markVif1VBlank` | findings/35 s.13 |
| `0102-display-aspect.patch` | `PS2Runtime::setDisplayAspect`: the ratio of the picture in the window (4:3, 16:9; 0 keeps the pixels' ratio, the default) | findings/36 |
| `0103-chain-buffer-pool.patch` | DMA chain buffers recycled: the chain walk and `startVif1Job` take a cleared buffer from a pool, the VIF1 worker gives its buffers back (allocation and growth were about a tenth of the EE thread in busy frames) | findings/35 s.15 |
| `0104-second-controller.patch` | `PSPadBackend::setSecondController`: an optional second host gamepad as the controller in port 1 (keyboard stays with port 0); off by default | src/overrides/second_player.cpp |
| `0105-gpu-frame-source.patch` | `PS2Runtime::setHostGpuFrameSource`: the window draws an OpenGL texture the port gives it (the native renderer's Vulkan image, imported) instead of uploading pixels; without a source, or when it has none, the pixel path runs as before | findings/37 |
| `0106-host-sdl3.patch` | `PS2X_HOST_SDL3`: the desktop host on SDL3 instead of raylib (window, events, F11, keyboard and gamepads under raylib's names, rumble), a presenter hook (`setHostPresenter`, `ps2_host_presenter.h`) with SDL's 2D renderer as the fallback; downloads SDL 3.4.22. Makes 0105's OpenGL path unused in this port | findings/38 |
| `0107-main-stack-at-top-of-ram.patch` | SetupThread with stack = -1: the main stack in [RAM end - size, RAM end), the stack pointer 0x2A0 below the top, the heap (SetupHeap -1) up to the stack's base, as the console kernel does; the heap ended one stack size (64 KB) too early and the game froze at Area 51's "Loading" (findings/45) |

Patches 0002-0010, 0012, 0015, 0017, 0054-0056, 0064, 0077-0081, 0083, 0084 fix PS2 behaviour (0011 is a keyboard-mapping fix of the runtime, 0013, 0014, 0016 and 0019-0022 and 0024-0031, 0033, 0035-0042, 0044, 0045, 0047, 0049, 0050, 0052, 0053, 0057-0062, 0065, 0067-0074 speed-ups, 0034 an optional speed-up that moves the end of VIF1 transfers later in EE time, 0023 and 0063 MSVC build fixes with the same results, 0018, 0032, 0046 and 0048 hooks for translated VU code, 0075 a hook for a port's own VU model, 0076, 0082 and 0085 hooks for native IOP import libraries and RPC servers, 0051 a hook for the port's banded GS renderer) and should also go to upstream
PS2Recomp.

CMake keeps a stamp (`thirdparty/PS2Recomp/.ben10_patches_applied`, the
SHA-256 of the patch set). When the set changes (a patch added, edited,
merged or renamed), configure resets the submodule's files to the pinned
commit and applies every patch again, so work kept in the submodule itself
is lost: make it a patch. Any change to `CMakeLists.txt` also makes the
next build reconfigure and do the same, so write the patch file before
touching it (findings/21 s.25).

To undo them all: `git -C thirdparty/PS2Recomp checkout .`, then
`git -C thirdparty/PS2Recomp clean -fd` (removes the new files, such as
`ps2xRuntime/include/ps2_kernel_ram.h` from 0006, and the stamp).

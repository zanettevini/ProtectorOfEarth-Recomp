# Architecture decisions

Each decision: what, why, alternatives, and status
(**accepted** / **proposed** / **rejected**).

## D1. Recompiler base: PS2Recomp

- **Status**: accepted.
- **Why**: it covers ELF parsing, R5900 decoding, MMI, VU0 macro mode, C++
  generation, syscalls and overrides; it has already taken three games to a
  playable or nearly playable state.
- **Alternative**: our own recompiler from scratch. Rejected for cost.
- **Consequence**: the project is GPL-3.0.
- See [findings/01](findings/01-ps2recomp.md).

## D2. IOP: `ps2xIOP` now, native services later

- **Status**: accepted as **temporary**. The maintainer asked for "the
  easiest path for now".
- **Now**: use PS2Recomp's `ps2xIOP` as it comes (it runs the disc's IRX
  modules). It is the fastest way to a boot.
- **Later (before phase 8)**: replace it with native services, as master
  prompt s.3 requires. The change is small: only 8 modules are loaded, 5 of
  them standard Sony modules ([findings/10](findings/10-iop-modules.md)).
- **Recorded debt**: T1 in [KNOWN_ISSUES](KNOWN_ISSUES.md).
- See [findings/06](findings/06-master-prompt-conflicts.md) s.2.

## D3. Interpreters

- **Status**: accepted as **temporary** ("the easiest path for now").
- **EE**: no interpreter needed. All EE code is static
  ([findings/09](findings/09-executable.md) s.8); an unresolved call stops
  the run with an error.
- **VU**: for the first frame, use the VU0/VU1 implementation already in the
  PS2Recomp runtime, which interprets
  ([findings/13](findings/13-first-recompilation.md) s.5). Static
  translation comes later and already has the closed list of microprograms
  ([findings/11](findings/11-vu-microprograms.md)). Debt T2.
- **Rule that does not change**: every use of an interpreter writes a
  warning to the log at start-up, so it never goes unnoticed (master prompt:
  "do not silently fall back to interpretation").
- See [findings/06](findings/06-master-prompt-conflicts.md) s.4-5.

## D4. GS in Vulkan via paraLLEl-GS

- **Status**: accepted (maintainer, 2026-12-03), to start after D18 step 3
  (ALASD native). First checks: the licence in paraLLEl-GS's official
  repository and how BT2 Recomp feeds it GIF data (findings/05 s.5); an
  early run on an AMD RDNA GPU on Windows (KNOWN_ISSUES R2). It comes in
  behind an option, with the current CPU GS as the default and the
  reference for image comparisons until it matches.
- **Steps**: 1. built behind `BEN10_PARALLEL_GS` and run beside the CPU GS
  as a mirror that compares their pictures (`BEN10_GS_GPU=mirror`); 2. the
  window shows paraLLEl-GS's picture; 3. paraLLEl-GS answers everything
  the CPU GS does (reads of GS memory, local-to-host transfers, GS events)
  and the CPU GS is off. Step 1 done on Linux (2026-12-03,
  [findings/27](findings/27-parallel-gs-mirror.md)): licence LGPL-3.0+
  confirmed, pinned at commit `cc6184af`. Step 2 built (2026-12-04,
  [findings/29](findings/29-parallel-gs-show.md)): `BEN10_GS_GPU=show`
  draws the window with paraLLEl-GS's scanout through the runtime's host
  frame source (patch 0090); the CPU GS stays the default and still
  answers the game's readbacks and events. Step 3 built (2026-12-04,
  [findings/31](findings/31-parallel-gs-alone.md)): `BEN10_GS_GPU=gpu`
  lets paraLLEl-GS draw alone; the CPU GS draws nothing and its band
  threads are not started; what the CPU side reads from GS memory is
  copied from the GPU first (none up to the first level). Step 4
  (2026-12-05, findings/31 s.6): after the Windows check, paraLLEl-GS is
  the default (built by default, mode `gpu` without `BEN10_GS_GPU`); the
  CPU GS draws when no Vulkan device works or with `BEN10_GS_GPU=cpu`.
- **Why**: Vulkan, LGPL-3.0, already integrated in a Windows port.
- **Risk**: AMD drivers. See [KNOWN_ISSUES](KNOWN_ISSUES.md).
- See [findings/05](findings/05-vulkan-renderer.md).

## D5. Target version: SLUS-21661 (NTSC-U), revision 1.01

- **Status**: accepted (it is the available disc; confirmed by `SYSTEM.CNF`).
- See [findings/03](findings/03-the-game.md).

## D6. First platform: Windows x64, MSVC, CMake, SDL3, GoogleTest

- **Status**: accepted (master prompt s.5).
- Linux too; nothing Windows-only outside platform code.

## D7. Documentation format of Mind over Recomp, in English

- **Status**: accepted (maintainer's request).
- Everything in the repository is English: docs, findings, comments, script
  messages, commits (AGENTS.md s.0). The early study notes were first
  written in Portuguese and translated when the repository was created.

## D8. Pin PS2Recomp at commit `e563698`

- **Status**: accepted.
- **Why**: the project moves fast; the results of
  [findings/13](findings/13-first-recompilation.md) and
  [findings/14](findings/14-repository-build-and-tests.md) hold for this
  commit. Updating is a task of its own, with a new recompilation and
  comparison.

## D9. Repository organised like Mind over Recomp

- **Status**: accepted (maintainer's request).
- **What**: `ben10_poe.toml` (commented recompiler config), `src/` (port
  code), `generated/` (local), `patches/ps2recomp/`, `tools/`,
  `docs/findings/`, `tools/native_progress.py` + the README board.
- **Difference from master prompt s.5**: the structure suggested there
  (`recomp/`, `runtime/ee/`...) assumes our own recompiler. With PS2Recomp
  as a submodule, the recompiler and runtime live in `thirdparty/PS2Recomp`,
  and what is ours goes to `src/` (by topic, once it exists) and `patches/`.
  The tracking files required by master prompt s.9 stay in `docs/`.

## D10. PS2Recomp patches applied by CMake

- **Status**: accepted.
- **Why**: the submodule stays at the pinned commit (D8); fixes live in
  `patches/ps2recomp/NNNN-*.patch`, each with a header; configure applies
  them in order ([findings/14](findings/14-repository-build-and-tests.md)
  s.2). Nobody applies anything by hand. Since findings/20, a stamp with
  the patch set's hash decides: when the set changes, configure resets the
  submodule's files and reapplies every patch (checking each patch alone
  failed when a new patch touched the same lines as an older one).

## D11. Sony library functions are bound to runtime handlers by address

- **Status**: accepted.
- **Why**: the executable is stripped, and the PS2Recomp runtime answers the
  Sony libraries (libsif, libcdvd...) by name instead of emulating the IOP at
  hardware level. Each function is identified with evidence and bound with
  `"name@0xADDRESS"` in `ben10_poe.toml`, a whole library family at a time
  ([findings/15](findings/15-first-boot.md)).

## D12. The game's IOP modules become native services, CDARB first

- **Status**: accepted (maintainer: native code is always the priority).
- **What**: `CDARB.IRX` and `ALASD.IRX` stop running in the IOP interpreter
  and are replaced by native services in `src/iop/`
  ([findings/17](findings/17-cdarb-and-alasd.md)). CDARB first, because
  the boot is stuck in its disc reads; while ALASD still runs interpreted,
  the two `CDArb` exports it imports are provided natively.
- **How**: a `ps2xIOP` patch adds an extension point so the game can
  register native services by module name, preferred over loading the
  IRX. The services reproduce each module's RPC protocol, read from the
  IRX with `tools/analyzer/irx_imports.py`.
- **Instead of**: fixing the interpreter's disc-read path, which would only
  make the temporary debt T1 run better.

## D13. Screenshots of the port may be published, credited

- **Status**: accepted (maintainer approval, with the condition that the
  credit is correct and says the content is not the maintainer's work).
- **What**: a few screenshots captured from the port go in
  `docs/images/screenshots/` and the README, to document milestones and
  findings.
- **How**: each is listed in `docs/images/screenshots/README.md`, which
  credits the game's developer, publisher and trademark owner and says the
  content is theirs, not the project's; `CREDITS.md` says the same.
- **Instead of**: describing the screen in words only. Everything else in
  the "no game data" rule stays (AGENTS.md s.2).

## D14. Native VU1: the .vutext programs translated to C++, the interpreter as the reference

- **Status**: in progress. Phase 1 done (findings/21): every pair of
  every overlay chunk is translated to a function running the
  interpreter's own step with the pair decoded as a constant; same
  checksums as the interpreter. Phase 2a-2d done (patches 0019-0022:
  executors folded per upper and lower word, VF/ACC results written at
  issue, findings/21 s.3). Static timing for the remaining queues and
  flags only where read to do.
- **What**: the game's VU1 microprograms (closed list in `.vutext`,
  [findings/11](findings/11-vu-microprograms.md); the first level runs
  group F, entries #13-#20, [findings/20](findings/20-vu1-census-and-gs-thread.md)
  s.1) are translated to C++ at build time by our own translator, like the
  EE code, and run instead of PS2Recomp's VU1 interpreter (debt T2).
- **How**:
  - Identification: when VIF1 starts or resumes a program (MSCAL/MSCNT),
    the runtime checks that the VU1 code memory holds a translated group
    (by content hash of the uploaded chunks, which come from known `.vutext`
    entries); otherwise the interpreter runs and the log says so (D3).
  - The translated code works on the interpreter's own state (registers,
    pipeline queues, cycle counter, XGKICK), so switching between native
    and interpreted code at a pair boundary is always possible.
  - Exactness first: the first translation keeps the interpreter's timing
    model (FMAC/FDIV/EFU latencies, delayed flags, stalls) with every
    decision the interpreter takes per pair made at translation time
    (decode, hazard sets, latencies, branch delay slots). Then, block by
    block, the translator computes the pipeline timing statically where
    the state at block entry is known (it is empty at every MSCNT resume
    seen, findings/20 s.2) and drops the queues where no result is
    observed early.
  - Reference: `tools/vu1_replay` replays workloads captured in the game;
    a translation is accepted only when every workload gives bit-identical
    results with the interpreter (registers, flags, cycle count, VU memory,
    GS memory). The interpreter stays in the source as that reference.
  - Where the time goes and what group F reads (MAC and clipping flags in
    a few places, no status flags, no EFU): [findings/20](findings/20-vu1-census-and-gs-thread.md)
    s.14; it sets the order of the work (bookkeeping first, then flags).
- **Instead of**: a run-time JIT (the master prompt forbids generating code
  at run time), or a translation that ignores VU timing (programs read
  flags and Q/P with fixed delays; results would differ from the
  interpreter and from the hardware).

## D15. VIF1/VU1 on a worker thread by default

- **Status**: accepted (maintainer decision, 2026-11-28).
- **What**: the VIF1 transfers and the VU1 programs they run go to a
  worker thread beside the game thread (patch 0034,
  [findings/21](findings/21-vu1-translation.md) s.22) unless
  `BEN10_ASYNC_VU1=0` is set. Until now it was opt-in
  (`BEN10_ASYNC_VU1=1`).
- **Why**: on Windows the first level, a fight with several enemies
  included, runs at the game's own 30 frames per second with it
  ([findings/20](findings/20-vu1-census-and-gs-thread.md) s.41); without
  it the game thread also does all the VU1 work.
- **How**: `src/vu/async_vu1_install.cpp`. A transfer still ends for the
  EE at fixed points of the EE's own execution (an access to VIF1/GIF/DMA/
  VU1/GS-control state, the EE going idle, the next VBlank), so the result
  does not depend on which thread is faster.
- **Instead of**: keeping it opt-in. `BEN10_ASYNC_VU1=0` stays, to compare
  and to rule it out when something looks wrong.

## D16. clang-cl is the recommended Windows compiler

- **Status**: accepted (2026-11-28, after the maintainer's measurement).
- **What**: Windows builds use clang-cl, the LLVM compiler Visual Studio
  installs as "C++ Clang Compiler for Windows" (`windows-clang` preset;
  the maintainer's `build-clang.bat`). MSVC (`windows-release`) stays
  supported and is checked to give the same results.
- **Why**: on the same PC the translated VU1 code of a fight runs at 57-58
  M VU cycles per second built with clang-cl against 38-41 M with MSVC,
  with identical checksums; in the game the first level's fights went
  from dips to 20-26 fps (MSVC) to 29-31 almost all the time
  ([findings/19](findings/19-windows-build-and-speed.md) s.12).
- **How**: patch 0066 (release options clang-cl accepts), `-msse4.2
  -mpopcnt` for clang-cl in `CMakeLists.txt`.
- **Instead of**: making the MSVC build faster by hand (forcing the
  inlining MSVC declines). That remains possible but buys less than the
  compiler change did.

## D17. Order of work: the complete VU block rewrite, then native audio

- **Status**: accepted (maintainer decision, 2026-11-29).
- **What**: first the translated VU blocks get their own execution model
  ([findings/21](findings/21-vu1-translation.md) s.30, last point), in
  this order: (1) pipeline state in locals inside a block, written back at
  its exits; (2) exact early exits; (3) FMAC flags computed only where an
  instruction reads them; (4) branches, delay slots and loops inside the
  generated code, blocks chained without the run loop; (5) XGKICK copied in
  batches; (6) FDIV/EFU timing at translation time; (7) more VU captures
  (the end of level 2, the cave, later levels) and the VU0 programs through
  the same path; (8) no dependence on the interpreter, so the programs
  count as native on the README board. Every step must give the
  interpreter's checksums (registers, flags, VU memory, GS output, cycle
  count) on all captures. Then native audio: why the game is silent
  (KNOWN_ISSUES B17), then ALASD and CDARB's audio streams as port
  services (D12).
- **Why**: the end of level 2 is still limited by the VU1 work
  ([findings/20](findings/20-vu1-census-and-gs-thread.md) s.46); the game
  has no sound.
- **Instead of**: the GPU (Vulkan) GS right after the VU: left until the
  whole game can be played, so that every level's effects can be recorded
  and compared (the GS on the CPU stays the exact reference).
- **Update (maintainer, 2026-11-29)**: the VU rewrite stops after step 8's
  first rounds ([findings/21](findings/21-vu1-translation.md) s.35-38: the
  programs run on the port's own VU model, both levels at 30-31 fps for
  97.5% of the time on Windows); the smaller VU optimisations and step 7
  (captures of the level-2 end) are left for later. Native audio is next.


## D18. Native audio in three layers: SPU2 model, libsd, ALASD

- **Status**: accepted (maintainer, 2026-11-29). Steps 1 and 2 done
  ([findings/23](findings/23-spu2-model-and-native-libsd.md)); step 3 done
  on Linux (2026-12-03, [findings/26](findings/26-alasd-native.md)):
  `ALASD.IRX` is still loaded but idle, `CDARB.IRX` still serves its other
  users.
- **Why**: the game is silent because nothing models the SPU2
  ([findings/22](findings/22-audio-alasd.md) s.3). Its driver ALASD is a
  thin layer: it turns the EE's commands into libsd parameter lists every
  10 ms (s.4-7).
- **What**, in this order:
  1. An SPU2 model in `src/audio/` (port's own code, like the GS on the
     CPU): 2 cores x 24 voices, ADPCM, pitch, ADSR, volume slides, key
     on/off, loop and end flags, reverb later; 48 kHz stereo to the host
     device. Tested offline against known ADPCM blocks and envelopes.
  2. libsd as native functions on the model. While ALASD is still
     interpreted, a `ps2xIOP` patch lets an interpreted module's `libsd`
     imports call these native functions instead of `LIBSD.IRX` (one
     interpreted module less, and the first audible result).
  3. ALASD as a native service on the same libsd functions: the 17
     functions and the batch, the 10 ms tick, the streams read from
     `GAME.WAD` directly. Its parameter lists are compared with the
     interpreted ALASD's from step 2 (same commands in, same lists out).
     Then `ALASD.IRX` (and `CDARB.IRX` for audio) leave the interpreter.
- **Instead of**: writing native ALASD first (no audible result until all
  of it works, and no reference to compare with), or a high-level
  "sample player" that guesses what the game meant (the way PS2Recomp's
  sdrdrv backend works): ALASD's own logic is small and readable, so
  keeping it exact is cheaper than guessing.

## D19. A native renderer: the game's primitives drawn as GPU triangles

- **Status**: accepted (maintainer, 2026-12-05). Census done
  ([findings/33](findings/33-gs-usage-census.md)); steps 1-3 built on
  Linux ([findings/34](findings/34-native-renderer.md)): the game runs
  with `BEN10_GS_GPU=native` at any scale (`BEN10_NATIVE_SCALE`); opt-in.
- **Why**: paraLLEl-GS emulates the GS pixel by pixel; its highest
  resolution is twice the PS2's (1280x896, [findings/32](findings/32-higher-resolution.md))
  and it costs super-sampling. The project also aims to improve the game:
  any resolution (1080p, 1440p, 4K), sharper presentation without the
  anti-flicker blur, better texture filtering, later widescreen. The
  game uses a small part of the GS (findings/33: PSMCT32 buffers, five
  blend equations, two alpha tests, PSMT8/PSMT4/PSMCT32 textures, no
  fog, no lines, no readbacks), so a renderer for this game alone is
  bounded work.
- **What**:
  - **Where it plugs in**: a `GSRasterBackend` (PS2Recomp's interface
    between its GS frontend and a rasteriser) in `src/gs/native/`. The
    frontend already parses the GIF stream and hands over each primitive
    with its full draw state; transfers, CLUT loads and presentation
    requests go through the same interface. paraLLEl-GS and the CPU GS
    stay as references and fallbacks (`BEN10_GS_GPU=native|gpu|cpu`); the
    native renderer is opt-in until it matches them.
  - **GPU API: Vulkan** (maintainer's choice, 2026-12-05; a first draft
    of this decision said OpenGL 3.3, the window's API, to avoid a
    readback and a shader toolchain). Through Granite, the Vulkan layer
    paraLLEl-GS already brings into the build (MIT licence; device,
    render passes, pipelines and descriptors handled for us), on the same
    kind of device `src/gs/pgs_device.cpp` creates. Shaders are GLSL
    compiled to SPIR-V at build time by glslang, fetched and built by
    CMake like paraLLEl-GS (no Vulkan SDK needed).
  - **Presentation**: the runtime's window is OpenGL (raylib). First, the
    finished picture is copied back and given to the window through the
    host frame source (patch 0090), as paraLLEl-GS's is (about 8 MB a
    frame at 1920x1080). Later, the picture is shared with the window
    without a copy (Vulkan external memory imported in OpenGL,
    `GL_EXT_memory_object`), with the copy as the fallback.
  - **Threads**: the backend runs where the GS frontend runs (the game's
    threads); it only records a frame's work (draws, texture uploads,
    clears) into a command list. At each presentation request the list
    goes to the renderer's own thread (it owns the Vulkan device, like
    the paraLLEl-GS thread), which executes it and publishes the
    displayed picture.
  - **Buffers**: render targets keyed by frame buffer address, width and
    format, at the chosen scale (any factor: 2.5x gives 1600x1120, 5x
    gives 3200x2240); depth buffers keyed by address. The tricks of
    findings/33 s.4 are recognised by address: colour drawn into a known
    depth buffer is a depth clear, FBMSK 0xFFFFFF is an alpha-only write,
    a texture at a render target's address samples that render target.
  - **Textures**: a CPU copy of GS memory kept by the uploads; textures
    decoded from it (swizzled PSMT8/PSMT4/PSMCT32, CLUT) into a cache
    invalidated by uploads to their pages.
  - **Pixels**: positions from the GS's 1/16-pixel coordinates scaled to
    the target; S, T, Q interpolated linearly in screen space and divided
    per pixel (as the GS does); depth = Z / 2^24 with GEQUAL; blending in
    float targets with the PS2's alpha scale (128 = 1.0, dual-source
    blending for the factor); alpha test FB_ONLY in two draws; texture
    functions and region clamp in the shader.
  - **Improvements, each an option with the PS2's look as default**: the
    display buffer kept at 32 bits (no 16-bit dithering), one circuit
    shown instead of the anti-flicker merge, mipmaps generated with
    trilinear and anisotropic filtering.
  - **Checked against the references**: at 1x the native picture is
    compared with the CPU GS's on the recordings of findings/30
    (`tools/pgs_compare`), the same way paraLLEl-GS was.
- **Steps**: (1) the backend records the frame and draws untextured
  primitives into the right buffers at 1x, compared with the CPU GS;
  (2) textures and CLUTs; (3) the tricks (clears, render targets as
  textures, display copy) and presentation in the window; (4) the scale
  option and the improvements; (5) Windows, then the default.
- **Instead of**: going further with paraLLEl-GS (twice the resolution
  at most, findings/32 s.6), or a general PS2 hardware renderer like
  PCSX2's (years of work for every game's tricks; this game needs a
  handful).
- **Risk**: the copy back to the window costs bus time at 4K until the
  shared image is done. Games drawing at 1/16-pixel precision show seams and
  half-pixel shifts when scaled (PCSX2 has many per-game fixes for this);
  the copies of s.4 are full-screen sprites aligned to pixels, which may
  need a special case (copy the render target directly).

## D20. Releases are a setup kit: a launcher builds the port from the player's disc

- **Date**: 2026-12-16. **Decided by**: the maintainer. **Changed by D24**:
  since 0.1.3 a Windows release brings the finished program.
- **What**: a release is the source at a tag plus a launcher
  (`launcher/`, C++ with SDL3, Windows first). The launcher reads the
  player's own disc image, checks it and takes the files the port needs,
  installs the build tools (Git, Python, Visual Studio Build Tools with
  clang-cl, through winget), downloads the source of the release, builds
  it and starts the game; it also updates and rebuilds. No release
  contains the game's code or data: the recompiled code is made on the
  player's machine, as the README has always said.
- **The function list is versioned** (`data/functions.csv`): the names
  and addresses Ghidra found (findings/12), no code and no bytes of the
  game. Without it every player would need Java, Ghidra and its PS2
  extension and several minutes of analysis before the build. AGENTS.md
  s.2 lists it as the one exception to "nothing derived from the game".
- **Updates without a new launcher** (2026-12-17): on the release channel
  the launcher builds the newest `v*` tag whose
  `launcher/REQUIRED_LAUNCHER.txt` (the oldest launcher version that can
  build it) it meets, and offers "Update now" for a newer one. A release
  raises that file only when the launcher's own work changes (new build
  steps, new tools, a new layout); then players download the new
  launcher.
- **Instead of**: a prebuilt executable (it would contain the game's
  translated code); a plain build script (needs the tools installed by
  hand); an existing third-party launcher framework (depends on another
  project in beta).


## D21. Bug reports go from the launcher to a private Discord channel through a relay

- **Date**: 2026-12-19. **Decided by**: the maintainer.
- **What**: the launcher's "Report a bug" sends the chosen session's log,
  the player's description, an optional contact, `ben10_poe.ini` and the
  versions. It posts them to a Cloudflare Worker (`tools/report-relay`,
  free plan). The Worker posts them to the project's private Discord
  channel through a webhook. The Worker's address is built into the
  launcher (`launcher/REPORT_URL.txt`); the webhook is a secret of the
  Worker only.
- **Privacy**: reports are private, not public issues. Before anything
  leaves the computer, the player's user folder in the texts becomes
  `%USERPROFILE%`. The window says what is sent. Nothing from the game
  disc is sent. Each report stays in the install folder's `reports/`.
- **Only unchanged logs, only text** (2026-12-19, the maintainer: no use
  of reports to send malware):
  - The launcher seals each log when the game's session ends (and
    `setup.log` when it writes it): HMAC-SHA-256 with a key made once per
    install. A log without a valid seal (changed afterwards, or never
    sealed) is not sent.
  - The relay accepts only UTF-8 text without control characters, from a
    session named as the launcher names logs, that starts as a game or
    setup log does. Settings that do not read as an ini file are dropped.
    The files' names in Discord are the relay's own.
  - The seal stops edits after the fact and stray files. It cannot stop
    someone who rewrites the seal with their own install's key: the
    launcher is open source and runs on their computer. The relay's text
    check does not depend on the launcher, and it is what keeps programs
    out.
- **Instead of**: public GitHub issues filled in by the player (needs a
  GitHub account and a manual upload, and logs become public); a Discord
  webhook in the launcher itself (the launcher is open source: anyone
  could flood or delete the webhook); a signing key built into release
  launchers (it can be read out of the program, so it would only look
  safer).

## D22. Fast VU math is on by default

- **Date**: 2026-12-19. **Decided by**: the maintainer.
- **What**: the fast VU math option (findings/57, `BEN10_VU_FAST_MATH`,
  "Fast VU Math" in PC Settings) is on unless the player turns it off
  (`fast_vu_math = 0`). It runs the lean VU0 and VU1 bodies without the
  PS2's float edge-case checks.
- **Why**: effect-heavy scenes (Mount Rushmore, findings/61) are where the
  port slows down; the replays of every capture gave the same checksums
  with the option on.
- **Against AGENTS.md s.6** (the original's behaviour by default): the
  results can differ from the PS2's in the last bits of some products and
  sums, with infinity, NaN or denormal operands, and in the VU's overflow
  and underflow flags, which no microprogram was seen reading. The exact
  model stays one setting away.

## D23. More than 60 fps through pictures between the game's frames

- **Date**: 2026-12-26. **Decided by**: the maintainer asked for physics that
  do not depend on the frame rate; the way is the agent's (findings/82 s.1).
- **What**: the game's logic stays at 60 updates a second (or its own 30) and
  the native renderer draws pictures between its frames ("Smooth Motion",
  `BEN10_SMOOTH_MOTION`), at 120, 144, 165, 240 a second or as many as it can.
  Experimental, off by default.
- **Instead of**: the logic at 120 or 144. Parts of the scripts count updates
  instead of time (findings/35 s.12, s.14), so every rate would need its own
  round of finding and fixing, and the VIF1 worker does not fit in the time.
- **Price**: the picture is one game frame and some milliseconds later.

## D24. Windows releases bring the finished game program

- **Date**: 2026-12-31. **Decided by**: the maintainer. Changes D20 for the
  release channel on Windows.
- **What**: a release has the game's program already built
  (`ProtectorOfEarthRecomp-<version>-game-windows.tar.gz`) and a manifest
  (`game-windows.txt`). The launcher downloads it (about 19 MB), checks its
  size and SHA-256 and unpacks it into `program/`: no build tools, no source,
  nothing compiled. The player's own disc still gives every file of the game,
  and only the supported one (its executable's SHA-1) is accepted.
- **Why**: the first install took 20 to 60 minutes and about 20 GB (Visual
  Studio's tools, downloads, the build), and each step could fail on somebody
  else's PC. Mind over Recomp, Zelda 64: Recompiled and Unleashed Recompiled
  ship their programs the same way.
- **What it costs, known when it was decided**: the program is the game's own
  code, translated. D20 kept that out of releases. The rights to the game are
  its owners', and they can object to the program being offered. It also holds
  GPL-3.0 (PS2Recomp) and LGPL-3.0 (paraLLEl-GS) code: the licences and the
  address of the exact source go with it, but the generated C++ is not
  published, only the means to make it from the disc.
- **What does not change**: nothing from the disc, and nothing generated from
  it, is ever in the **repository** (AGENTS.md s.2). The program is only a file
  of a release, uploaded by the maintainer.
- **How it is made**: `tools/release/make_game_package.bat`, on a PC that
  built the game (the build needs the disc's executable, so GitHub's machines
  cannot). It refuses a build that is not the source on `main`.
- **Still built on the PC**: the development channel, Linux, and a release
  without the two files.
- **Instead of**: a kit with the engine's libraries and a small compiler, the
  game's code compiled on the player's PC (some minutes, nothing of the game
  given out; offered and not chosen).

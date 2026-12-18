# 58. Where a build's time goes, and rebuilds that compile only what changed

## 1. The question

The launcher builds the port on the player's PC (decision D20), so the
build's length is part of the install, and every "Update now" builds
again. How long does each part take, and what can be cut?

## 2. Measured: a Windows clang-cl Release build

From the `.ninja_log` of a Windows build (clang-cl, Release, `-j` 16 on a
16-thread CPU; per object, the latest compile). CPU seconds per part:

| Part | Objects | CPU s | Share |
|---|---|---|---|
| Granite / paraLLEl-GS (Vulkan layer) | 59 | 2,681 | 47% |
| Game code (generated, unity batches of 32 functions) | 660 | 1,518 | 27% |
| VU1 microprograms (generated, `ben10_vu1_native`) | 132 | 626 | 11% |
| PS2Recomp runtime | 48 | 185 | 3% |
| SDL3 | 279 | 171 | 3% |
| glslang | 41 | 144 | 3% |
| recompiler, raylib, libdwarf, ImGui, the port's own code, other | ~200 | ~350 | 6% |

- The last full rebuild of the game code and the VU1 code (765 jobs) took
  **146 s of wall time** (2,136 CPU s); a game code unity file takes 1.1 s
  (median), the largest 36 s.
- The Granite objects took 45 s each on average (110-154 s for the
  largest), in a session of their own (257 s wall). The same 58 files take
  51 CPU s in total in a Linux GCC build. Why the Windows compile is about
  50 times slower is **not known** (to check: the compile flags Granite
  gets with clang-cl, and whether something else ran then).
- Codegen (`ps2_recomp`) is 40 s.

## 3. Found: every rebuild compiled the whole game

Two things made each build after an update (or the launcher's "Build
again"-less phases) compile all the game code, whatever had changed:

1. **`ps2_recomp` rewrote every generated file** (about 21,000) on each
   run: new modification times, so all 660 unity objects compiled again.
   The launcher runs the `ben10_codegen` target in every build.
2. **The PS2Recomp patches were re-applied from scratch** whenever the
   patch set changed (CMakeLists.txt resets the submodule and applies
   every patch), and the launcher also reset the submodule before every
   update. Every patched runtime header got a new modification time, and
   the generated code includes those headers.

## 4. The changes

- Patch `0113-write-generated-files-only-when-changed.patch`:
  `PS2Recompiler::writeToFile` reads the existing file and does not write
  when it already holds the content (text mode both ways, so `\r\n` on
  Windows compares equal and existing outputs are kept).
- `tools/vu1_translate`: the same for its 65 files (`writeIfChanged`).
  The custom command's outputs keep their times, and Ninja's `restat`
  skips their dependants.
- CMakeLists.txt, the patch step: before the reset, the files the
  previous patch set produced are copied aside with their times
  (`file(COPY)` keeps them); after the new set is applied, a file that
  came out byte for byte the same gets the old copy (and time) back. A
  patch change recompiles what it really changed.
- The launcher's update no longer resets the PS2Recomp submodule: when
  the source's pinned PS2Recomp commit stays the same, the patched
  submodule is kept and CMake decides; when it changes, the submodule is
  reset and updated as before.

## 5. Checks

- Linux: `ps2_recomp` over an existing output left every generated
  file's time as it was.
- Linux: changing a patch (a new patch set hash) made the configure
  re-apply all patches; only the file whose text changed got a new time
  (section 6).
- The launcher's update, against a local repository with a submodule:
  a new commit with the same pinned submodule kept a changed file in the
  submodule; a new pinned commit reset and updated it.
- Windows: not run. The first build after these changes still compiles
  the game code once: the launcher of that build resets the submodule
  before updating (the old code), and the patch step then starts from a
  clean submodule.

## 6. Results (Linux build folder with everything built)

| Change | Compiled afterwards |
|---|---|
| vu1_translate edited (the translator runs again, same output) | the translator only; its 65 outputs kept their times, nothing depending on them ran |
| codegen run again (same output) | nothing |
| the patch 0113 edited (patch set changed, all 13 patches re-applied) | `ps2_recompiler.cpp` (the one file whose patched text changed) and the recompiler's links; "79 of 80 patched files unchanged, their times kept"; no runtime or game object |

Before these changes, each of the three meant compiling all of the game
code (about 2.5 minutes of a 16-thread PC, more on smaller ones), and the
patch step also the whole runtime.

## 7. Not done (options, measured cost above)

- **Optimise only the hot code.** The game code and the VU1 code (38% of
  the CPU time) are all compiled at `/O2`; profiles (tools/perf) say which
  functions and blocks are hot. Compiling the rest at a low level would
  cut most of that part; the performance cost needs a measurement.
- **Granite's 45 s per file on Windows** (47% of the CPU time): find why
  first; it may be a flag.
- **Prebuilt third-party libraries** (SDL3, Granite, glslang: no game
  code, licences allow it) in the release zip: the player would compile
  only the runtime and the generated code.

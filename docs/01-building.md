# Building

From your `.iso` to the `ben10_poe` executable, plus the tests. Four stages:
take the executable off the disc, analyse it in Ghidra, translate it to C++
and compile.

| Stage | Linux | Windows |
|---|---|---|
| Take the files off the disc | `bsdtar`/`7z` (s.3) | `tools\collect_disc.ps1` |
| Headless Ghidra | `tools/ghidra_analyze.sh` (**tested**) | `tools\ghidra_analyze.ps1` (untested) |
| Configure, translate, compile | `linux-*` presets (**tested**, GCC 13) | `windows-clang` (clang-cl, the fastest; tested with the same options from a script) and `windows-release` (**tested**, MSVC 17.14); `windows-debug` untested |
| Tests | `ctest --preset linux-tests` (**tested**: 33/33) | `ctest --preset windows-tests` (untested) |

## 1. What to install

| Tool | Version | For |
|---|---|---|
| Git | any recent | the repository and submodule; CMake uses it to apply the patches |
| CMake | 3.21+ | the build |
| Ninja | any recent | the build generator |
| Python | 3.10+ | tools and test generation |
| C++20 compiler | Windows: Visual Studio 2022 (or just its "Build Tools"), with "Desktop development with C++"; Linux: GCC 13+ or Clang 17+ | |
| JDK | 21 (Eclipse Temurin, for example) | Ghidra (only to make the function list again, s.4) |
| Ghidra | 12.1.x | the function list (only to make it again) |
| ghidra-emotionengine-reloaded | the same version as Ghidra | PS2 CPU support in Ghidra (only to make the function list again) |

Players do not need any of this: on Windows the launcher installs the
finished program of a release (decision D24). On its development channel the
launcher installs Git, Python and the Visual Studio Build Tools and builds
the game (decision D20).

Linux (Ubuntu/Debian): the libraries SDL3 needs for the window, the
gamepads and the sound (SDL3 is downloaded and built by CMake; findings/38):

```bash
sudo apt install build-essential cmake ninja-build git python3 unzip \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev \
    libxfixes-dev libxkbcommon-dev libwayland-dev libasound2-dev \
    libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev
```

The picture goes to the window through Vulkan: a Vulkan driver is needed
(on a machine without one, SDL's own 2D renderer draws instead).

Memory and disk: the generated C++ is ~160 MB in ~20,000 files. The `-O0`
build used little memory with 2 parallel jobs; with more jobs, watch the
RAM. Keep ~10 GB free.

## 2. Clone

```bash
git clone --recursive https://github.com/zanettevini/ProtectorOfEarth-Recomp.git
cd ProtectorOfEarth-Recomp
```

Already have the folder but `thirdparty/PS2Recomp` is empty?

```bash
git submodule update --init
```

Don't apply patches by hand: CMake's configure applies the ones in
`patches/ps2recomp/` by itself (docs/DECISIONS.md D10). When the patch
set changes it re-applies them all, and the files that come out the same
keep their modification times, so only what a patch really changed is
compiled again (findings/58). The recompiler and the VU1 translator also
leave unchanged output files alone.

## 3. The disc files

USA release only: **SLUS-21661** (`SYSTEM.CNF` with `VER = 1.01`). The
runtime treats the ELF's folder as the disc's root, so the disc files go in
`game/` next to `game/SLUS_216.61` (findings/15 s.5).

**Windows**: put the `.iso` in an `iso\` folder at the repository root and
run, in PowerShell at the root:

```powershell
powershell -ExecutionPolicy Bypass -File tools\collect_disc.ps1
```

It mounts the `.iso` read-only, copies the ELF, the IRX modules,
`GAME.DIR` and `IOPRP300.IMG` into `game\`, and writes the SHA-1, the file
list and an environment report into `out\disc\`. `GAME.WAD` (2.4 GB) is not
copied by default; copy it into `game\` by hand to run the game.

**Linux**:

```bash
mkdir -p game
bsdtar -xf /path/to/game.iso -C game
```

(or `7z x /path/to/game.iso -ogame`)

## 4. The function list (Ghidra)

The recompiler needs to know where each function starts and ends; the
executable has no symbols. Ghidra finds them, and a script of ours names the
1,586 functions of the game's script API (docs/findings/12).

**The list is in the repository** (`data/functions.csv`, decision D20): a
normal build skips this step. Run the analysis again only after changing
`tools/ghidra_scripts/`, then copy `generated/ghidra/functions.csv` to
`data/functions.csv` in the same commit.

Put the zip of the ghidra-emotionengine-reloaded extension in
`<Ghidra>/Extensions/Ghidra/` (the script installs it from there).

**Linux**:

```bash
GHIDRA_DIR=/path/to/ghidra_12.1.4_PUBLIC tools/ghidra_analyze.sh
```

**Windows** (PowerShell, at the root):

```powershell
powershell -ExecutionPolicy Bypass -File tools\ghidra_analyze.ps1 -GhidraDir "C:\path\to\ghidra_12.1.4_PUBLIC"
```

It takes a few minutes and writes `generated/ghidra/functions.csv`. The log
should show `created=845 renamed=1586 ... failed=0`, `switch tables=91
split=84 chunked=4 case entries added=348` and `Exported 4801 functions and
16232 executable labels`.

## 5. Translate and compile

**Windows**: open the **"x64 Native Tools Command Prompt for VS 2022"**
(Start menu). It puts Microsoft's 64-bit compiler on the PATH; in a plain
prompt `cl` does not exist. At the repository root:

```bat
cmake --preset windows-release
cmake --build --preset windows-release --target ben10_codegen
cmake --preset windows-release
cmake --build --preset windows-release --target ben10_poe
```

`windows-release` is the tested one (optimised; about 8.5 minutes the first
time on a desktop, findings/19 s.1).

**Faster: clang-cl.** With Visual Studio's LLVM compiler the game's VU1
code runs about 1.45 times faster than with MSVC, and the first level's
fights stay at 30 fps (findings/19 s.12, decision D16). Install it once:
Visual Studio Installer, Modify, Individual components, "C++ Clang
Compiler for Windows" and "MSBuild support for LLVM (clang-cl) toolset".
Then, in the same prompt, use the `windows-clang` preset instead
(`clang-cl` must be on the PATH; the installer puts it in
`VC\Tools\Llvm\x64\bin`):

```bat
cmake --preset windows-clang
cmake --build --preset windows-clang --target ben10_codegen
cmake --preset windows-clang
cmake --build --preset windows-clang --target ben10_poe
``` `windows-debug` builds without
optimisation and runs much slower. If `vcvars64.bat` is called from a
script with its output redirected and seems to hang, set
`VSCMD_SKIP_SENDTELEMETRY=1` first and give it `< nul`.

**Linux**:

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug --target ben10_codegen
cmake --preset linux-debug
cmake --build --preset linux-debug --target ben10_poe
```

Why configure twice: the executable is made from the files in
`generated/default/`, which only exist after `ben10_codegen`. The second
configure finds them (the message says `ben10_poe: 20235 generated files`).

What to expect:

- configure: `PS2Recomp: applied 0001-...` up to `0005-...` (the first time
  only);
- `ben10_codegen`: the report ends with `Unhandled instructions: 0` and
  `errors: 0`;
- `ben10_poe`: on Linux, ~5 minutes on 2 cores; the executable is
  `out/build/<preset>/ben10_poe` (`ben10_poe.exe` on Windows).

## 6. Run

```bash
out/build/linux-debug/ben10_poe game/SLUS_216.61
```

Windows: `out\build\windows-release\ben10_poe.exe game\SLUS_216.61`.

The game reaches its first level, but runs at about 5-6 frames per second
(KNOWN_ISSUES B13). Set `BEN10_FPS_LOG=1` to print the frame rate about once
a second (findings/19 s.2).

### The settings file

Every option below is an environment variable (`BEN10_...`). They can
also be written in `ben10_poe.ini` (`src/settings/settings_file.cpp`),
one per line, `name = value`, `#` for comments: short names for the
common ones (`widescreen`, `fps60`, `fps60_fallback`, `renderer`,
`scale`, `antialiasing`, `mip_bias`, `no_flicker_blur`, `full_colour`,
`fullscreen`, `window`, `present_filter`, `aspect`, `save_folder`,
`fps_log`, `player2`) and the variable's own name for any other. The file is looked
for in this order: the path in `BEN10_SETTINGS`, `ben10_poe.ini` in the
current folder, `ben10_poe.ini` next to the executable. When there is
none, a commented one (every option off) is written next to the
executable. A variable set in the environment wins over the file; the
log lists what the file set (`[settings] ...`).

### The GPU GS (paraLLEl-GS, the default, D4)

The game draws with paraLLEl-GS, the GS on the GPU through Vulkan
(findings/27-31). Configure downloads paraLLEl-GS and its Vulkan layer the
first time (internet needed once); the game's generated code is not
rebuilt for it. A Vulkan 1.3 driver is needed at run time; without one
the log says so and the CPU GS draws instead. `-DBEN10_PARALLEL_GS=OFF`
builds the CPU GS alone.

`BEN10_GS_GPU` chooses at run time:

| Value | What draws |
|---|---|
| (unset) or `native` | the native renderer, the game's renderer (findings/51); without a working Vulkan device the CPU GS draws instead |
| `gpu` | paraLLEl-GS alone; the CPU GS draws nothing and starts no threads (findings/31). For comparisons only |
| `cpu` | the CPU GS, as before D4. For comparisons only |
| `mirror` | the CPU GS, with paraLLEl-GS drawing beside it; every 5 seconds the log compares them (`[gs-gpu] check ...`); `BEN10_GS_GPU_DUMP=<folder>` saves the pictures, `BEN10_GS_GPU_CHECK_EVERY=<VBlanks>` changes the interval (findings/27) |
| `show` | both; the window shows paraLLEl-GS's picture (findings/29) |
| `record` | the CPU GS; with `BEN10_GS_GPU_RECORD=<file>` the GS's input goes to a file for `ben10_pgs_compare` (tools/pgs_compare, findings/30); the file is game data and stays out of the repository |

Higher resolution and anti-aliasing (findings/32), with paraLLEl-GS
drawing (`gpu` or `show`); off by default, the game keeps the PS2's
640x448 picture:

| Variable | Effect |
|---|---|
| `BEN10_GS_SSAA=8` | 8 samples per pixel: twice the resolution (1280x896) with anti-aliasing. `4` gives the resolution without anti-aliasing, `16` the smoothest edges (the most GPU work), `2` anti-aliasing at 640x448 |
| `BEN10_GS_HIRES=0` | keeps 640x448 with 4 or more samples (anti-aliasing only) |
| `BEN10_GS_SSAA_TEXTURES=0` | render textures keep one sample (the 3D is then pixel-doubled; for comparisons) |
| `BEN10_WINDOW=1920x1080` | the window's size |
| `BEN10_FULLSCREEN=1` | starts in borderless fullscreen; **F11** switches at any time |
| `BEN10_PRESENT_FILTER=nearest` | sharp pixels when the picture is scaled to the window; `linear` smooth; `auto` (default): bilinear with super-sampling or a picture larger than the PS2's, nearest without |
| `BEN10_VSYNC=0` | the window does not wait for the display's refresh (lower latency, may tear) |
| `BEN10_PRESENTER=sdl` | SDL's 2D renderer draws the picture instead of the Vulkan presenter (for a machine where the Vulkan presenter misbehaves; the log says which one draws) |

The native renderer (decision D19, findings/34) draws the game's
primitives as Vulkan triangles at any resolution. It is the default
renderer and the only one in the PC Settings menu (findings/51):

| Variable | Effect |
|---|---|
| `BEN10_NATIVE_SURFACE_MB=2048` | the most GPU memory its render targets may use (default: a quarter of the GPU's memory, between 768 MB and 4 GB); past it the least recently used ones are freed (findings/51) |
| `BEN10_GS_THREAD=0` | the GS front end (GIF packet parsing, the recording of each primitive) runs where the packets arrive (the VIF1 worker, the game thread) instead of on its own thread (findings/51 s.4) |
| `BEN10_VU_FAST_MATH=0` | the fast VU math option (`fast_vu_math` in `ben10_poe.ini`, "Fast VU Math" in PC Settings; findings/57): the lean VU bodies without the FMAC edge-case checks, faster in effect-heavy scenes, results may differ slightly from the PS2's; **on by default** since 2026-12-19 (decision D22), `0` gives the exact PS2 math |
| `BEN10_VU1_LEAN=1` | the lean bodies of the translated VU1 loop blocks (findings/56): exact, measured no faster, off by default; `BEN10_VU1_LEAN_TRACE=1` prints the bodies that gave up |
| `BEN10_NATIVE_SURFACE_LOG=1` | logs every new render target (`[gs-native] new colour surface at page ...`); without it, only the first 48 made while 12 or more exist |
| `BEN10_NATIVE_SCALE=3` | resolution as a multiple of the PS2's: `2.5` is 1600x1120, `3` is 1920x1344, `5` is 3200x2240 (default 1) |
| `BEN10_NATIVE_SCALE=screen` | the picture drawn at exactly the size it fills on the screen (1920x1080 in a 1080p screen with widescreen, 1440x1080 in 4:3), one scale across and another down, so it reaches the screen pixel for pixel; follows the window when it is resized (findings/43) |
| `BEN10_NATIVE_SSAA=smaa` | light anti-aliasing: the edges of the finished picture smoothed (SMAA, findings/83) |
| `BEN10_NATIVE_SSAA=2` | anti-aliasing: drawn at 2 (or 3, 4) times the scale, averaged per pixel (4 times the GPU work at 2) |
| `BEN10_NATIVE_MIP_BIAS=auto` | sharper textures at a higher scale (mip levels chosen as if at the PS2's pixel size) |
| `BEN10_NATIVE_SHARP=0` | the game's two-line anti-flicker blend (both CRT circuits); unset or `1` (the default): one circuit, a sharp picture. Only in the .ini (`no_flicker_blur`), not in the PC Settings menu |
| `BEN10_NATIVE_READBACK=async` | the picture is copied back from the GPU without waiting (shown one VBlank later) |
| `BEN10_NATIVE_PRESENT=readback` | the picture is copied back to the CPU and uploaded to the window, as before findings/37. Default: the window's Vulkan presenter draws the renderer's image straight from the GPU when both are on the same GPU (the log says which: `[gs-native] presentation: ...`) |
| `BEN10_NATIVE_PRESENT=gpu` | tries presentation from the GPU even when `gpu-presentation-trial.txt` (left in the working folder by a run that died while trying it) says that two runs in a row did |
| `BEN10_NATIVE_FULL_COLOUR=1` | the 16-bit display buffer keeps full colour (no dithering) |
| `BEN10_NATIVE_PIPELINE_CACHE=0` | no `pipeline-cache.bin`. By default the renderer keeps this file in the working folder (beside `ben10_poe.ini`): the drawing states used in earlier runs and the graphics driver's compiled copies of them, so that nothing has to be compiled in the middle of a level (findings/75). It holds nothing of the game, is made again when it is missing, damaged or from another driver, and can be deleted at any time |
| `BEN10_NATIVE_PIPELINES_AHEAD=0` | nothing is compiled ahead of time. By default a thread of its own compiles the known drawing states in the first seconds, while the game starts (findings/75) |

`BEN10_WINDOW`, `BEN10_FULLSCREEN` and F11 work the same way with it.

`BEN10_60FPS=1` runs the levels at 60 frames per second when the PC keeps
up (findings/35): the game's own frame-rate setting, as its menus use it.
When the PC cannot keep up, the port goes back to 30 fps for a few
seconds (a `[60fps] ... 30 fps for N s` line) and then tries again.
Experimental: whether everything keeps its speed is not checked yet.
With `BEN10_FPS_LOG=1` the log shows the frame rate: at 60 fps, as many
game frames as VBlanks. With the native renderer, a frame's VU1/GS work may
run into the next frame and the picture is shown one VBlank (16.7 ms) late
(findings/35 s.13); `BEN10_VBLANK_SLACK=0` turns that off.

`BEN10_WIDESCREEN=1` turns on the game's own 16:9 mode (findings/36): the
3D shows more at the sides, the HUD, menus and text keep their shape, and
the picture is shown at 16:9 (4:3 movies at 4:3). Without it the picture
is shown at 4:3, as on a 4:3 TV; `BEN10_ASPECT=source` shows it with the
ratio of its pixels instead (10:7 for 640x448). In a window that is not
16:9 a 16:9 picture has black bars; fullscreen on a 16:9 monitor fills it.

`BEN10_PLAYER2=1` makes a second gamepad the controller of player 2 (the
game's co-op) while it is connected; the keyboard and the first gamepad
stay with player 1. Off by default: a device the system wrongly reports
as a gamepad would otherwise join as player 2. `BEN10_PLAYERS=3` or `4`
prepares controllers for players 3 and 4 (the game itself has two; a base
for later, findings/40), and `BEN10_PLAYER<n>_GAMEPAD=<0-3>` picks which
host gamepad a player uses (in the order they were connected).

The controllers vibrate as the game asks (findings/39); `BEN10_VIBRATION=0`
turns it off, `BEN10_TRACE_VIBRATION=1` logs it.

**Remapping** (findings/62 s.2): `key_<input> = <keys>` (player 1's
keyboard) and `pad_<input> = <buttons>` (every player's gamepad) in
`ben10_poe.ini`, or `BEN10_KEY_<INPUT>` / `BEN10_PAD_<INPUT>`; the inputs
and their defaults are in `src/input/controls.h` (`cross`, `circle`,
`square`, `triangle`, `up`, `down`, `left`, `right`, `l1` ... `r3`,
`start`, `select`, `lstick_up` ... `rstick_right`). Keys are SDL scancode
names (`Space`, `Left Shift`, `Keypad 0`), buttons SDL gamepad names (`a`,
`b`, `x`, `y`, `dpup`, `leftshoulder`, `lefttrigger`, `back`, `start` ...),
several separated by commas; `none` binds nothing. The launcher's Controls
page writes these lines.

`BEN10_SKIP_INTRO=1` (`skip_intro`, "Skip Intro Videos") skips the five
logo movies at boot; the story movies still play (findings/63).

The launcher's Settings page has the game's options (Game tab) and
`src/settings/option_table.h`'s experimental ones (Experimental tab: fast
VU math, renderer, `vu1_lean`, `gs_thread`, `fps60_fallback`, `presenter`,
`gpu_presentation`, `readback`, `surface_mb`, `no_flicker_blur`, and the
diagnostics `fps_log`, `profile`, `vulkan_log`, `trace_mc`, `raw_stdout`).

The mouse cursor hides over the window after 3 seconds without mouse
movement (findings/62 s.1); `BEN10_CURSOR_HIDE_MS` (`cursor_hide`, "Hide
Mouse" in PC Settings) sets the delay in milliseconds, `0` never hides it.

**PC Settings** (findings/44): the game's pause menu has one more item,
"PC Settings", after "Options". It opens a screen in the game's own style
(its font, layout, sounds and green bars) with the options above in three
sections: Display, Graphics, Controls. Up/down choose, left/right (or
Cross) change a value, Cross opens a section, Triangle goes back. Most
options take effect at once; the others at the next start (the screen
says so). "Accept Settings" writes the changes to `ben10_poe.ini` (the
previous file stays as `ben10_poe.ini.bak`); Triangle on the first page
leaves and puts the values back. An option set in the environment (a
`.bat` file) still wins at the next start. `BEN10_PAUSE_PC_SETTINGS=0`
leaves the pause menu as it is; `BEN10_TRACE_PAUSE_PC_SETTINGS=1` logs the
patch.

For reverse engineering: `BEN10_RAM_DUMP=<folder>` saves the EE RAM to
`<folder>/ram_<n>.bin` each time a file `<folder>/request` is created
(`tools/analyzer/ram_diff.py` compares such copies,
`tools/analyzer/strat_dump.py` lists script bytecode in them; findings/41,
42). The copies are the game's memory: never commit them.

Freezes (findings/46): when the game stops (its VBlank handler has not run
for 8 seconds, `BEN10_HANG_SECONDS` to change), the log gets `[hang]`
lines (the game's heap: break, limit, refused allocations; each EE
thread's pc, ra and what it waits for) and two RAM
copies are written, `hang_<n>.bin` and, 10 s later, `hang_<n>_later.bin`,
in `BEN10_HANG_DIR` (the current folder without it). Wait about 20 seconds
before closing a frozen game. Every allocation the game's heap refuses is
logged at once (`[heap] sbrk refused ...`). `BEN10_HANG_WATCH=0` turns both
off. A wait of 100 ms or more in the game's GS wait (`sceGsSyncPath`) is
logged as `[gs-sync] ...` and names the path it waited for (findings/47).

The log (findings/61) has one section per level, each starting with a
line such as `[MOUNT RUSHMORE] level 32 starts` and ending with a
summary: the time in the level, the frames drawn per second (on average
and in the slowest second), the game's speed (under 100% is slow
motion), how long the 60 fps option held 30 fps, and the number of
hitches. The last level's summary is written when the game is closed.
Each hitch, a frame of a level that took much longer than it should, has
a line of its own that says where the time went, such as `[hitch] CANYON
0:35: a frame took 123 ms: 98 ms waiting for the renderer (shader compile
88 ms), 12 ms disc read, 13 ms other work` (findings/77; at most 20 a
level; `BEN10_HITCH_LOG=0` turns them off). Some output is left out by
default: the memory card's `[MC]` lines (`BEN10_TRACE_MC=1` keeps them)
and Granite's Vulkan `[INFO]` lines (`BEN10_VULKAN_LOG=1`). The
runtime's stdout is rewritten as one line per message;
`BEN10_RAW_STDOUT=1` leaves it as it was. `BEN10_GAME_PRINT=1` adds the
game's own debug messages as `[game] ...` (findings/25).

A VU program that runs into a reserved instruction logs
`[VU1 reserved lower] ...` and the unit's latest program starts;
`BEN10_VU_RESERVED_DUMP=<folder>` also writes the unit's micro and data
memory there for the first 4 such reports (findings/61 s.8). They are
the game's code and data: never commit them.

Every option of the in-game PC Settings screen takes effect at once,
the renderer included (findings/49). For tests, the same changes without
the menu: `BEN10_SETTINGS_SCRIPT=<vblank>:<VARIABLE>=<value>;...` (e.g.
`1800:BEN10_GS_GPU=native;2400:BEN10_WIDESCREEN=1`) or
`BEN10_SETTINGS_FILE=<file>`, whose `VARIABLE=value` lines are applied
each time the file changes. Nothing is saved to `ben10_poe.ini` by these.

The libpad, memory-card, CDARB and LIBSD IRX modules are not loaded: the
port answers for them (findings/40). For comparisons:
`BEN10_NATIVE_PADMAN=0` (PS2Recomp's pad stubs and PADMAN.IRX),
`BEN10_NATIVE_MCSERV=0` (MCMAN and MCSERV), `BEN10_NATIVE_CDARB=0`
(CDARB.IRX serves the disc reads). `BEN10_NATIVE_SAVES=0` gives the
memory card back to PS2Recomp's handlers: same folder and same files, but
written in place, so stopping the program in the middle of a save can
damage it (findings/78). The movie player's IOP sound module is
the port's code too (findings/48): `BEN10_NATIVE_BINK_SND=0` runs its IRX
in the IOP interpreter instead.

`BEN10_GS_GPU_READBACK=async` takes each picture one VBlank later without
waiting for the GPU (findings/29). The CPU GS uses paraLLEl-GS's texture
rules (mip levels, sixteenths of a texel) by default;
`BEN10_GS_TEX_RULES=none`, `sixteenths` or `mipmaps` chooses others, for
comparisons (findings/30 s.8-9).

## 7. Tests

No game needed.

```bash
cmake --preset linux-tests          # Windows: windows-tests
cmake --build --preset linux-tests
ctest --preset linux-tests
```

Expected result: all pass and 1 shows as disabled
(`MulsDenormalOperandIsZero`, a known difference: KNOWN_ISSUES R10).

## 8. Known build problems

| Message | Cause | What to do |
|---|---|---|
| `include could not find requested file: .../ps2xRuntime/cmake/ReleaseMode.cmake` | patch 0001 not applied | configure again; if it persists, `git -C thirdparty/PS2Recomp status` and check the submodule is at commit `e563698` |
| `Patch 00NN-... did not apply` | the submodule is at another commit | `git submodule update --init`, then configure again (configure resets the submodule's files and reapplies the patches when the patch set changes) |
| `inlining failed ... target specific option mismatch` (GCC/Clang) | SSE4 flags missing | `CMakeLists.txt` already sets `-march=x86-64-v2`; check `BEN10_ARCH_FLAGS` was not cleared from the cache |
| `ben10_poe: generated/default/ is empty` | codegen has not run | step 5, `ben10_codegen`, then configure again |
| `C1002: compiler is out of heap space` on `generated/vu1/vu1_native_*.cpp` (MSVC), or the machine slows down while those compile | too many translated VU1 files compiling at once (findings/21 s.6) | configure prints `Translated VU1 code: at most N files compile at once`; lower it with `-DBEN10_VU1_COMPILE_JOBS=2` (Ninja generators only) |

## 9. Making a release (maintainer)

1. `VERSION.txt` and `CHANGELOG.md` hold the new version, and everything is on
   `main`.
2. In an install on the launcher's **Development** channel, press **Update
   now** and play the build.
3. Double-click `source\tools\release\make_game_package.bat` in that install.
   It makes `release\<version>\` with `game-windows.txt` and
   `ProtectorOfEarthRecomp-<version>-game-windows.tar.gz` (and `keep\`, which
   stays at home), or says why not.
4. On GitHub, a new release with the tag `v<version>` on `main`: drag both files
   into it **before** publishing. Without them the launcher builds the source.
5. The workflow adds the launcher's `.zip` some minutes later.

`$OldestLauncher` in the tool is the oldest launcher that can install the
package. `launcher/REQUIRED_LAUNCHER.txt` is the same for building from source.

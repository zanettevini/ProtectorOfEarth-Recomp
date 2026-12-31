# launcher/

The launcher a release ships: a small program, with no game code or data in
it, that installs Protector of Earth Recomp with the files of the player's own
disc and starts it. On Windows' release channel it downloads the finished
program (decision D24); on the development channel, on Linux and for a release
without one it builds the port (decision D20).

| File | What |
|---|---|
| `src/main.cpp` | the window (SDL3's 2D renderer, Dear ImGui): a side rail with three pages, Home (a banner, PLAY or INSTALL with the version and the running task beside it, then three cards or the setup steps), Settings and Report a bug; and `--setup`/`--check`/`--play` without a window |
| `src/settings_page.h`, `settings_page.cpp` | Settings' Game and Experimental tabs: the options of `src/settings/option_table.h` (shared with the game), written to `ben10_poe.ini` (findings/63) |
| `src/controls_page.h`, `controls_page.cpp` | the Controls page: each input's keys and gamepad buttons (`src/input/controls.h`, shared with the game), bound by pressing them, saved as `key_<input>`/`pad_<input>` lines in `ben10_poe.ini` (findings/62) |
| `src/ui.h`, `ui.cpp` | the window's look: the dark palette with a green accent, the built-in fonts (`assets/fonts`: Inter and Space Grotesk, SIL Open Font License), the banner's starfield computed at run time from a fixed seed, the rail's icons drawn as lines, the buttons and cards |
| `cmake/embed_files.cmake` | builds the fonts and the window's icon into the executable (one file, nothing next to it) |
| `launcher.rc` | the .exe's icon on Windows (`assets/icons/launcher.ico`, the project's own drawing; `tools/launcher_icon/make_icon.py` makes it from the SVG) |
| `src/setup.h`, `setup.cpp` | the work, on a worker thread: the disc, the build tools, the source, the build, the game; the install folder's layout is in `setup.h` |
| `src/ready_made.h`, `ready_made.cpp` | the finished program of a release: its manifest (`game-windows.txt`), the download, the AVX2 check (findings/84) |
| `src/iso9660.h`, `iso9660.cpp` | reads the disc image's files without mounting it |
| `src/process.h`, `process.cpp` | runs git, winget, CMake and the game (Windows and POSIX) |
| `src/sha1.h` | SHA-1 of the executable, to recognise the supported disc (USA 1.01) |
| `src/report.h`, `report.cpp` | "Report a bug": the game's sessions from `logs/` (when, how long, version, levels, problems seen in the log), and a report sent with curl to the bug report relay (`tools/report-relay`), which posts it to the project's private Discord channel |
| `src/log_seal.h`, `log_seal.cpp`, `sha256.h` | the seal on each finished log (HMAC-SHA-256 with a per-install key, `seal.key`): written when a game session ends (the launcher stays without its window until the game closes) and with `setup.log`; a log without a valid seal is not sent |
| `REPORT_URL.txt` | the relay's address, built in (the first `https://` line); without one, reports are only saved in `reports/` |
| `README.txt` | the player's instructions, zipped with the release |
| `cmake/mingw-w64.cmake` | a toolchain file to build the Windows launcher on Linux |

## What it does

Everything goes into the install folder: the launcher's own folder, or the
one the player chose with "Change..." (remembered in `install-folder.txt`
next to the launcher; `BEN10_LAUNCHER_ROOT` overrides both). Changing it
moves nothing; the launcher looks at what the new folder holds. The window
shows the free space there, and on Windows warns when the folder's path is
longer than 50 characters (dependencies hold paths of about 200, and
Windows' limit is 260); every program the launcher starts gets Git's
`core.longpaths` through `GIT_CONFIG_*`.

1. **Disc**: reads the `.iso` (ISO 9660), checks that `SLUS_216.61` has
   the supported SHA-1 (`ac2ef382...`, USA 1.01) and copies every file of
   the disc into `game/`. An interrupted copy resumes.
   With a **ready-made** game the only other step is the download into
   `program/` (findings/84 s.2); steps 2 to 4 are for a build.
2. **Tools** (Windows): Git, Python 3, Visual Studio 2022 Build Tools
   with the C++ tools and clang-cl (decision D16, found with `vswhere`),
   and CMake and Ninja (Visual Studio's own when it has "C++ CMake tools",
   else the ones in PATH or from `Kitware.CMake` / `Ninja-build.Ninja`);
   missing ones are installed with `winget`, and a second pass installs
   what the first did not bring. A winget exit code other than 0 is
   logged, and the tools are detected again to decide. The build runs
   cmake with the environment `vcvars64.bat` leaves (read through
   `cmd /u`), clang-cl as the compiler and MSVC's `link.exe` as the
   linker. On Linux it only checks for git, python3, cmake, ninja and a
   C++ compiler.
3. **Source**: `git clone` into `source/`, or `git fetch --tags` there,
   then a checkout of `main` (the development channel) or, on the release
   channel, of the newest `v*` tag whose `launcher/REQUIRED_LAUNCHER.txt`
   is not newer than the launcher's own version (a tag without the file
   needs none); the tag is remembered in `launcher.ini` (`release = `).
   The PS2Recomp submodule is kept as it is (patched) when the pinned
   commit did not change, so CMake re-applies patches only if the patch
   set changed and an update compiles only what changed (findings/58);
   with a new pinned commit it is reset and updated. `source/game` is a link (a junction
   on Windows) to `game/`.
4. **Build**: configure, `ben10_codegen`, configure again, `ben10_poe`
   (docs/01-building.md s.5), with clang-cl inside `vcvars64.bat` on
   Windows, into `source/out/build/launcher`. One compiler per 3 GB of
   memory, at most one per core.
5. **Play**: `ben10_poe <game>/SLUS_216.61` with the install folder as the
   working folder, `BEN10_SETTINGS` set to `ben10_poe.ini` there (at the
   first start, when it does not exist, the launcher writes it with the
   recommended settings: widescreen, 60 fps, 3x resolution with light
   anti-aliasing, sharp textures, no anti-flicker blur, full colour,
   borderless fullscreen; the game alone starts as on a PS2), the
   output in `logs/game-<date>.log` (the newest 10 kept).
6. **Updates** (at start and with "Check for updates"): on the release
   channel the launcher fetches the tags and offers "Update now" for a
   newer release it can build, or, when the newest needs a newer launcher,
   points to the releases page; on the development channel, new commits
   on `main` are built with "Update now". Before the first release (no
   `v*` tag at all) a launcher whose channel was not chosen uses the
   development channel.

`launcher/REQUIRED_LAUNCHER.txt` holds the oldest launcher version that
can build this source. Raise it in a release only when the launcher's own
work changes (new build steps or tools, a new layout) or every player
should get a launcher fix (0.1.1, findings/69); `BEN10_LAUNCHER_REPO`
points the launcher at another repository for tests.

## Build it

```bash
cmake -S launcher -B out/build/launcher-app -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/build/launcher-app
```

The Windows launcher from Linux: add
`-DCMAKE_TOOLCHAIN_FILE=launcher/cmake/mingw-w64.cmake`. The workflow
`.github/workflows/launcher.yml` builds it with MSVC and attaches it to a
draft release for a `v*` tag.

For tests, `BEN10_LAUNCHER_PROGRAM_URL` is the address of a folder with a
ready-made game's two files (it also turns ready-made games on outside
Windows); `BEN10_LAUNCHER_ROOT` chooses another install folder,
`BEN10_LAUNCHER_BUILD_TYPE` and `BEN10_LAUNCHER_CMAKE_ARGS` change the
build (Linux), and `ben10_launcher --setup <disc.iso> [--channel
development] [--install-folder <folder>]` runs the whole setup without a
window (`--install-folder` also remembers the folder); `--update` does
what "Update now" does; `--check` only
detects what is there and `--play` starts the installed game (a shortcut
can point at it).

Screenshots of the window's states without an install: configure with
`-DLAUNCHER_PREVIEW=ON` (never for a release) and start it with
`BEN10_LAUNCHER_PREVIEW` = `ready`, `busy`, `error`, `setup` or `download` (made-up
states and sessions), `BEN10_LAUNCHER_PAGE` = `settings` or `report`, and
`BEN10_LAUNCHER_SHOT=<file.bmp>` to save the window after a few frames and
quit (under `xvfb-run` on Linux).

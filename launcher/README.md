# launcher/

The launcher a release ships (decision D20): a small program, with no game
code or data in it, that builds Protector of Earth Recomp on the player's
machine from their own disc and starts it.

| File | What |
|---|---|
| `src/main.cpp` | the window (SDL3's 2D renderer, Dear ImGui) and `--setup`/`--check`/`--play` without a window |
| `src/setup.h`, `setup.cpp` | the work, on a worker thread: the disc, the build tools, the source, the build, the game; the install folder's layout is in `setup.h` |
| `src/iso9660.h`, `iso9660.cpp` | reads the disc image's files without mounting it |
| `src/process.h`, `process.cpp` | runs git, winget, CMake and the game (Windows and POSIX) |
| `src/sha1.h` | SHA-1 of the executable, to recognise the supported disc (USA 1.01) |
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
2. **Tools** (Windows): Git, Python 3 and Visual Studio 2022 Build Tools
   with clang-cl and CMake (decision D16), found with `vswhere` and the
   usual install folders, installed with `winget` when missing. On Linux
   it only checks for git, python3, cmake, ninja and a C++ compiler.
3. **Source**: `git clone --recursive` at the tag `v<VERSION.txt>` (the
   release channel) or `main` (the development channel) into `source/`;
   an update resets the PS2Recomp submodule (CMake applies the project's
   patches again) and checks out the new reference. `source/game` is a
   link (a junction on Windows) to `game/`.
4. **Build**: configure, `ben10_codegen`, configure again, `ben10_poe`
   (docs/01-building.md s.5), with clang-cl inside `vcvars64.bat` on
   Windows, into `source/out/build/launcher`. One compiler per 3 GB of
   memory, at most one per core.
5. **Play**: `ben10_poe <game>/SLUS_216.61` with the install folder as the
   working folder, `BEN10_SETTINGS` set to `ben10_poe.ini` there, the
   output in `logs/game-<date>.log` (the newest 10 kept).
6. **Updates**: on the release channel, a newer `v*` tag means a new
   launcher (it builds its own version); on the development channel, new
   commits on `main` are built with "Update now".

## Build it

```bash
cmake -S launcher -B out/build/launcher-app -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/build/launcher-app
```

The Windows launcher from Linux: add
`-DCMAKE_TOOLCHAIN_FILE=launcher/cmake/mingw-w64.cmake`. The workflow
`.github/workflows/launcher.yml` builds it with MSVC and attaches it to a
draft release for a `v*` tag.

For tests, `BEN10_LAUNCHER_ROOT` chooses another install folder,
`BEN10_LAUNCHER_BUILD_TYPE` and `BEN10_LAUNCHER_CMAKE_ARGS` change the
build (Linux), and `ben10_launcher --setup <disc.iso> [--channel
development] [--install-folder <folder>]` runs the whole setup without a
window (`--install-folder` also remembers the folder); `--check` only
detects what is there and `--play` starts the installed game (a shortcut
can point at it).

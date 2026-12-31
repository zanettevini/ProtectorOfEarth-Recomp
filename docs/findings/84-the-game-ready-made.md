# 84. The game ready-made in a release

Decision D24. What the finished program needs on another PC, how the launcher
installs it, and what was tested.

## 1. What the program needs

`ben10_poe.exe` of a Windows build (c2b6d05, clang-cl, 72 MB, 18 MB packed):

- One file: SDL3, the renderers and the shaders are inside. It reads nothing
  from the source or the build folder.
- Windows' own DLLs, and `MSVCP140.dll`, `VCRUNTIME140.dll`,
  `VCRUNTIME140_1.dll` (Microsoft's C++ runtime), which not every PC has: the
  package has them next to the program, from Visual Studio's redistributable
  files.
- AVX2. The launcher now asks the processor before an install; before, the
  game was built for an hour and closed at once.
- No folder or user name of the PC that built it is in it (searched as bytes
  and as 16-bit text), and none of 9,001 64-byte pieces from the first part of
  the disc's executable is in it as it is. Its code is that executable's,
  translated (D24).

## 2. The install

`launcher/src/ready_made.h` (the manifest) and `Setup::stepProgram()`:

1. `releases/latest/download/game-windows.txt`, with curl (part of Windows
   since 2018). 404: that release has none, and the source is built as before.
   No connection: said so; the build tools are not installed because of it.
2. The program into `program.download/`; an interrupted download goes on where
   it stopped, a damaged one starts over once.
3. Size and SHA-256, then unpacked into `program.new/` (Windows' own `tar`).
4. `program/` is renamed to `program.old/`, the new one takes its place, and
   the old one goes. If anything fails before that, the old version stays.

A game built on the PC keeps running; its next update brings the ready-made
one. The development channel still builds.

## 3. Tested (2026-12-31)

- Linux launcher with a local server: clean install, start, update, a damaged
  file on the server (the old version stays), an interrupted download (goes on
  at 4,000,000 bytes), a wrong part left over, a release that needs a newer
  launcher, no connection with and without an install, a release without the
  files (the source path), four wrong manifests, an update from a game built
  here, the development channel and back. Saves untouched.
- Windows launcher (MinGW) under Wine, in a folder with a space and an accent,
  with the real program packed by the tool; `curl.exe` and `tar.exe` were
  stand-ins. The packed program starts from `program/` and reads its settings
  (with Wine's C++ runtime; the disc's files were not there to go further).
- `make_game_package.ps1` with PowerShell 7.4 on Linux: a good package, and it
  stops for another commit, a changed file, this PC's folder in the program, a
  version already out, a newer `main`; a newer document alone does not stop it.

- The release 0.1.3 itself (2026-12-31): the tool ran on Windows; its two files
  have the size and SHA-256 of the manifest, the program says 0.1.3 (2153e05)
  and has no folder of the PC in it, and the release's launcher installed them
  under Wine.
- The install of 0.1.3 on Windows from the release's page works, reported by the
  maintainer (2026-12-31; no log read). That PC also builds the port, so it has
  the build tools already.

## 4. Not tested

- An install on a Windows PC that never had the build tools.
- An update from one ready-made version to the next (the first will be the
  release after 0.1.3).
- What antivirus programs say about an unsigned program that was downloaded.

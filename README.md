<div align="center">

# Protector of Earth Recomp

**An unofficial native PC port of *Ben 10: Protector of Earth***<br>
<sub>PlayStation 2 · 2007 · High Voltage Software: statically recompiled, then rebuilt piece by piece with native code</sub>

<br>

![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux-blue)
![Status](https://img.shields.io/badge/status-playable%20from%20start%20to%20end-brightgreen)
[![Release](https://img.shields.io/github/v/release/zanettevini/ProtectorOfEarth-Recomp?label=release)](https://github.com/zanettevini/ProtectorOfEarth-Recomp/releases/latest)
![License](https://img.shields.io/badge/license-GPL--3.0-green)
![Built with PS2Recomp](https://img.shields.io/badge/built%20with-PS2Recomp-8A2BE2)

**[About](#-about)** · **[Features](#-features)** · **[Screenshots](#-screenshots)** · **[Installing](#-installing)** · **[Going native](#-going-native)** · **[Building](#%EF%B8%8F-building)** · **[Documentation](#-documentation)** · **[Contributing](#-contributing)**

<img width="1920" height="620" alt="image" src="https://github.com/user-attachments/assets/cdbb1857-d102-478c-afb1-c35df26b8d5c" />
<sub>Sebatime</sub>

</div>

<br>

> [!NOTE]
> **The game can be played from start to end** (on Windows, by the maintainer), at 60 fps, in widescreen and at the screen's resolution, and it installs in a few minutes with nothing to compile. The port is young: few PCs have tried it, and some small problems are known ([Known limits](#-known-limits)). If something goes wrong, the launcher's **Report a bug** sends what is needed to find it.

> [!IMPORTANT]
> **No game files are included.** You need your own disc of *Ben 10: Protector of Earth* (PS2, **USA**, SLUS-21661) dumped to an `.iso`: the levels, models, sound and everything else come from it.

## 📖 About

*Ben 10: Protector of Earth* came out on PlayStation 2, PSP and Wii, but never on PC. **Protector of Earth Recomp** aims to preserve it as a real PC game.

It isn't an emulator: the PS2 program is [translated into C++ ahead of time](docs/02-how-the-port-works.md) by [PS2Recomp](https://github.com/ran-j/PS2Recomp) and built as a native Windows or Linux program. The parts of a PS2 the game needs around it (the I/O processor's modules, the vector units' programs, the graphics chip, the sound, the controllers, the memory card) are the port's own code too: all 28 of them, [listed below](#-going-native).

The project follows the organisation of [Mind over Recomp](https://github.com/Maxilure/MindOver-Recomp): everything learned about the game becomes a note in [docs/findings/](docs/findings/README.md).

## ✨ Features

The launcher starts the game in widescreen, at 60 fps, 3x the PS2's resolution and with light anti-aliasing; with every option off it looks and plays like the PS2 game. Everything below is an option, set in the **launcher's Settings**, in the game's **PC Settings**, in **`ben10_poe.ini`** (in the install folder) or as an environment variable; the full list is in [Building](docs/01-building.md).

| | |
|---|---|
| 🖥️ **Resolution** | the port's own Vulkan renderer draws the game's triangles at the screen's resolution or several times the PS2's 640x448, with sharper textures and full colour (`scale`, `mip_bias`, `full_colour`; [findings/34](docs/findings/34-native-renderer.md)) |
| ✨ **Anti-aliasing** | SMAA, which smooths the finished picture for about 0.2 ms a frame, or 2x2 and 4x4 super-sampling for GPUs with time to spare (`antialiasing`; [findings/83](docs/findings/83-light-anti-aliasing.md)) |
| 🎞️ **60 fps** | the levels at 60 frames per second, the game's own frame-rate setting, with gameplay timing kept; when a PC cannot keep up, the game goes to 30 fps for a moment instead of slowing down (`fps60 = 1`; [findings/35](docs/findings/35-frame-rate.md), [64](docs/findings/64-oil-derrick-boss-pacing-and-sound-gaps.md), [74](docs/findings/74-the-measurements-themselves.md)) |
| 🌊 **Smooth Motion** | experimental, off by default: 120, 144, 165, 240 or unlimited pictures a second, drawn between the game's own frames, so its physics and speed stay the same (`smooth_motion`; [findings/82](docs/findings/82-pictures-between-the-games-frames.md)) |
| ↔️ **Widescreen** | the game's own complete 16:9 mode: more of the world on the sides, nothing stretched (`widescreen = 1`; [findings/36](docs/findings/36-widescreen.md)) |
| 🎮 **Controllers** | keyboard and any gamepad through SDL3, with vibration; every key and gamepad button can be remapped in the launcher's Controls page; two-player co-op with a second gamepad (`player2 = 1`), and a base for up to four ([findings/39](docs/findings/39-vibration.md), [40](docs/findings/40-controllers-players-iop-modules.md), [62](docs/findings/62-idle-cursor-and-remappable-controls.md)) |
| 🪟 **Window** | SDL3 with a Vulkan swapchain, vertical sync, borderless fullscreen with **F11**, any window size; the mouse cursor hides when idle ([findings/38](docs/findings/38-sdl3-host-vulkan-presenter.md)) |
| ⏭️ **Skip intro videos** | the five logo movies at boot skipped (`skip_intro = 1`; [findings/63](docs/findings/63-skip-intro-and-launcher-settings.md)) |
| ⚡ **Fast VU Math** | the vector units' float math without the PS2's edge cases, for busy scenes (on by default, `fast_vu_math = 0` for the exact math; [findings/57](docs/findings/57-fast-vu-math-option.md)) |
| 💾 **Saves** | plain files on the PC, always whole even if the game closes while saving, with the save before the last one kept (`save_folder`; [findings/78](docs/findings/78-the-ports-own-saves.md)) |
| ⚙️ **PC Settings** | a real item in the game's pause menu, with a screen in the game's own style (its font, sounds and bars) that changes these options while playing, most at once, and saves them to `ben10_poe.ini` ([findings/44](docs/findings/44-pc-settings-in-the-pause-menu.md)) |
| 🚀 **Launcher** | installs the finished game (no build tools), updates it, starts it, and has the options (Game and Experimental tabs), the controls and a **Report a bug** page that sends a session's log to the project ([launcher/README.md](launcher/README.md)) |

## 📸 Screenshots

<div align="center">

<img src="docs/images/screenshots/12-null-void-heatblast.jpg" alt="Heatblast between two large enemies in the Null Void" width="100%"><br>
<sub>Heatblast in the Null Void: the port on Windows, 1920x1080, the game's own widescreen mode.</sub>

<img src="docs/images/screenshots/13-null-void-armageddon.jpg" alt="Heatblast's Armageddon attack: a column of fire, smoke and lightning" width="49%"> <img src="docs/images/screenshots/14-first-level-1080p.jpg" alt="Ben in the first level, beside the RV at the Grand Canyon" width="49%"><br>
<img src="docs/images/screenshots/15-world-map.jpg" alt="The world map with every region open" width="49%"><br>
<sub>Heatblast's "Armageddon", the first level, and the map with every region open. The first pictures the port ever drew, and how these were taken, are in <a href="docs/images/screenshots/README.md">docs/images/screenshots/</a>.</sub>

</div>

<sub>Screenshots show content from *Ben 10: Protector of Earth* (High Voltage Software / D3 Publisher, 2007; *Ben 10* is a trademark of Cartoon Network). It is their work, not this project's or its maintainer's; see [docs/images/screenshots/](docs/images/screenshots/README.md).</sub>

## 🧩 Going native

The game's code is translated to C++. The **PS2 around it** was emulated at first; each piece was then replaced by the port's own code, and the last one, the memory card, went in December 2026.

<!-- native-progress:begin -->
<!-- Written by tools/native_progress.py --readme: edit the tool, not this block. -->

| Milestone | | Status |
|---|---|---|
| Executable analysis | ✅ | 4,420 functions; the script API table (findings/09-12) |
| Translation to C++ | ✅ | 0 unsupported instructions (findings/13) |
| Full build | ✅ | the generated C++ + runtime compile and link on Linux (findings/14) and Windows, MSVC Release (findings/19 s.1) |
| Per-instruction tests | 🔧 | 111 instruction cases (106 pass, 5 disabled for documented differences) plus PS2Recomp's 457; translator bugs found and fixed: 4 (findings/14), then VF0 writes, 5 MMI permutes, the VU0 macro memory ops (findings/18 s.11-12), 128-bit HI/LO, FPU compares, VU0 DIV/SQRT/RSQRT (findings/14 s.8), PINTH/PINTEH (findings/25 s.9) |
| Boot | ✅ | loads the 8 IOP modules and its data, runs past 3,000 frames once the runtime's own data left the game's heap (findings/15 s.15) |
| First frame | ✅ | the memory card warning, drawn by the game under Xvfb, Linux (findings/15 s.16); not compared with PCSX2 |
| Main menu | ✅ | memory card found (libmc bound), save created, title screen and main menu (findings/18) |
| Playable levels | ✅ | first the opening levels (findings/20 s.43), then busy ones and bosses, Mount Rushmore and the Oil Derrick among them (findings/61, 64); movies, sound and saves work (findings/23-26, 78) |
| 60 fps | ✅ | levels at 60 without falling back to 30, boss fights included, measured on Windows (findings/74, 83); more frames than that are drawn between the game's own (Smooth Motion, findings/82) |
| The whole game | ✅ | played from start to end on Windows by the maintainer; not compared scene by scene with a PS2 |
| An install without compiling | ✅ | Windows releases bring the finished program (0.1.3, findings/84) |

**PS2 pieces replaced by the port's own code: 28 of 28 (100%)** `▰▰▰▰▰▰▰▰▰▰`

| PS2 piece | Replaced | Becomes |
|---|---|---|
| IOP modules | `▰▰▰▰▰▰▰▰▰▰` 10 / 10 | port services answering each request (RPC) of the game, without running the IRX |
| VU microprograms | `▰▰▰▰▰▰▰▰▰▰` 9 / 9 | C++ translated at build time from the .DVP.ovlytab table (findings/11), run on the port's own VU model, src/vu/core (findings/21 s.35) |
| Graphics (GS) | `▰▰▰▰▰▰▰▰▰▰` 4 / 4 | Vulkan renderers: the port's own native renderer (any resolution, decision D19, findings/34) or paraLLEl-GS (LGPL, Arntzen Software, decision D4); the window on SDL3 with a Vulkan swapchain (findings/38) |
| Sound | `▰▰▰▰▰▰▰▰▰▰` 2 / 2 | each audio frame straight to the PC's output |
| Controllers | `▰▰▰▰▰▰▰▰▰▰` 2 / 2 | SDL3: keyboard and any gamepad, up to four players, vibration |
| Saves | `▰▰▰▰▰▰▰▰▰▰` 1 / 1 | save files on the PC, no memory card |

Not counted: 42 EE kernel syscalls (threads, semaphores, interrupts), already translated 1:1 by the runtime; not used by the game (measured): IPU / MPEG.
<!-- native-progress:end -->

## 📥 Installing

On Windows, the **launcher** does everything: download it from the [Releases](https://github.com/zanettevini/ProtectorOfEarth-Recomp/releases) page, unzip it in a folder of its own, start `ben10_launcher.exe`, choose your `.iso` and press **Install**. It checks your disc, copies the game's files, downloads the finished program (about 19 MB) and checks it, then **Play** starts it. It takes a few minutes and needs no other programs.

You need Windows 10 or 11 (64-bit), a processor with AVX2 (most from 2015 on), a graphics card with Vulkan 1.3 drivers, about 4 GB of disk and your own disc, **USA version**.

**Update now** installs a newer version; if that fails, the one you had stays.

The **Development** channel (Settings) has the newest changes and builds them on your computer: it installs the build tools (Git, Python, Visual Studio 2022 Build Tools with clang-cl, through winget), 20 to 60 minutes and about 20 GB the first time.

- **Settings**: the install folder and the update channel (Release, or Development for the newest changes), the game's options (**Game** tab) and switches for testing and diagnostics (**Experimental** tab). The game's own **PC Settings**, in its pause and options menus, has the game's options too.
- **Controls**: any key or gamepad button for each PS2 button and stick direction.
- **Report a bug**: pick a session, say what happened, and its log goes to the project's private bug channel. Only logs the game wrote, unchanged since, can be sent (they are sealed when the game closes).
- Your saves are in the install folder's `game/saves`, your logs in `logs/`.

More in [launcher/README.txt](launcher/README.txt), and what changed in each version in the [changelog](CHANGELOG.md).

## 🚧 Known limits

- **USA disc only** (SLUS-21661, version 1.01). The European and other versions have another program and are not supported.
- **Windows** has ready-made releases; on **Linux** the game is built from source.
- **Lines between polygons**: at high resolutions thin dark lines can show in the sky or the sea; "Close Gaps" in PC Settings closes the sky's ([findings/65](docs/findings/65-oil-derrick-profile-and-black-lines.md) s.11).
- **The results screen** has a black band at the bottom after some levels (seen after Oil Refinery).
- **Smooth Motion** can still draw particles that are close together in the wrong place for an instant.
- **Not compared with a PS2** scene by scene: if something looks or behaves differently from what you remember, please report it.

The full list is in [Known issues](docs/KNOWN_ISSUES.md).

## 🛠️ Building

The full walkthrough, Windows and Linux, is in **[Building](docs/01-building.md)**. You need CMake 3.21+, Ninja, Python 3, Git and a C++20 compiler (Visual Studio 2022 with MSVC or clang-cl, the faster build; GCC 13+ or Clang 17+ on Linux); the game's function list is in the repository ([data/](data/README.md)), so Ghidra is only needed to make it again. CMake downloads the rest (SDL3, paraLLEl-GS, Granite...) at pinned versions. To run the game: a GPU with a Vulkan driver (without one, the CPU draws, more slowly).

<details>
<summary><b>Build commands</b></summary>
<br>

```bash
git clone --recursive https://github.com/zanettevini/ProtectorOfEarth-Recomp.git
cd ProtectorOfEarth-Recomp

# 1. the files from YOUR disc in game/ (Windows: tools/collect_disc.ps1)
# 2. the function list is in data/functions.csv (Ghidra only to make it again:
#    tools/ghidra_analyze.sh, Windows: tools/ghidra_analyze.ps1)

# 3. configure (applies patches/ps2recomp by itself), translate, build
cmake --preset linux-debug
cmake --build --preset linux-debug --target ben10_codegen
cmake --preset linux-debug          # again: now it finds the generated code
cmake --build --preset linux-debug --target ben10_poe

# tests (no game needed)
cmake --preset linux-tests && cmake --build --preset linux-tests
ctest --preset linux-tests
```

</details>

<details>
<summary><b>Repository layout</b></summary>
<br>

```
ben10_poe.toml           recompiler config: every fix and binding, commented (why + how we found it)
CMakeLists.txt           builds the port (generated code + PS2Recomp runtime + src/)
src/                     the port's own native code
tests/                   automated tests (GoogleTest): EE instructions end to end
tools/                   disc collection, executable analysis, Ghidra, progress board, release package
launcher/                the launcher: installs, updates and starts the game; settings, controls, bug reports
assets/                  the project's own art and free fonts (credited in CREDITS.md)
data/                    the game's function list (names and addresses, from Ghidra)
patches/                 our fixes to PS2Recomp and Granite (applied by CMake)
docs/                    guides, project status and the findings about the game
thirdparty/PS2Recomp     the recompiler + runtime (git submodule, pinned)

# made on your machine, never committed:
*.iso, game/             your disc and the files taken from it
generated/               the generated C++ and the Ghidra project (it is the game's code)
out/, logs/, user/       builds, logs, your local test files
(your saves are in game/saves/)
```

</details>

## 📚 Documentation

| | |
|---|---|
| 🧠 [How the port works](docs/02-how-the-port-works.md) | static recompilation, explained |
| 🔧 [Building](docs/01-building.md) | every build step, Windows and Linux |
| 📍 [Project status](docs/PROJECT_STATUS.md) | what is done, tested and untested |
| ➡️ [Next task](docs/NEXT_TASK.md) | the next concrete step |
| 📝 [Changelog](CHANGELOG.md) | what each version brought |
| 🗺️ [Roadmap](docs/DEVELOPMENT_ROADMAP.md) | the project's phases |
| ⚖️ [Decisions](docs/DECISIONS.md) and [Known issues](docs/KNOWN_ISSUES.md) | what was chosen and why; what is missing |
| 🔬 [Findings](docs/findings/README.md) | everything learned about the game and the PS2 |

## 🤝 Contributing

Contributions of any kind are welcome: code, reverse engineering, testing, bug reports, corrections. Before a pull request, read **[CONTRIBUTING.md](CONTRIBUTING.md)**. Working with an AI coding agent? Point it at **[AGENTS.md](AGENTS.md)**: the project's rules for agents (English only, no game data, findings for everything learned, heavy comments, how to test).

> [!NOTE]
> **Developed with extensive AI assistance** (Claude, via Claude Code). The code, reverse-engineering notes and documentation were largely written by the AI; the maintainer sets the direction and reviews the results. Findings are working notes, checked with tools and tests, not by experts: treat them as such and please report errors.

## 💛 Credits

- **[PS2Recomp](https://github.com/ran-j/PS2Recomp)** (ran-j and contributors): the recompiler and runtime this port is built on
- **[SDL](https://github.com/libsdl-org/SDL)**: the window, keyboard, gamepads and sound
- **[Dear ImGui](https://github.com/ocornut/imgui)** (Omar Cornut and contributors): the launcher's window; **[Inter](https://github.com/rsms/inter)** and **[Space Grotesk](https://github.com/floriankarsten/space-grotesk)**: its fonts (SIL Open Font License)
- **[paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs)** and **[Granite](https://github.com/Themaister/Granite)** (Hans-Kristian Arntzen and contributors): a Vulkan GS and the Vulkan layer the port's own renderer and window are built on
- **[PCSX2](https://github.com/PCSX2/pcsx2)**: the PS2 behaviour reference used by the tests
- **[PS2SDK](https://github.com/ps2dev/ps2sdk)**: the open-source SDK used to recognise the Sony library functions in the executable
- **[Mind over Recomp](https://github.com/Maxilure/MindOver-Recomp)** (Maxilure): the model for the organisation, the agent rules and this progress board
- **[Ghidra](https://github.com/NationalSecurityAgency/ghidra)** and **[ghidra-emotionengine-reloaded](https://github.com/chaoticgd/ghidra-emotionengine-reloaded)**: executable analysis
- **Claude** (Anthropic): AI assistant that wrote most of the code and documentation

The full list is in [CREDITS.md](CREDITS.md).

## ⚖️ License and disclaimer

- The code in this repository is licensed under the **[GNU General Public License v3.0](LICENSE)**, the same as PS2Recomp, which it links against.
- The patches in `patches/ps2recomp/` modify PS2Recomp's code and stay under its license (GPL-3.0).

<sub>This is an unofficial fan project for game preservation. It is not affiliated with, endorsed by, or sponsored by D3 Publisher, High Voltage Software, Cartoon Network or Sony. *Ben 10* is a trademark of its respective owners. This repository contains no game code, assets or data. The finished program in the releases is the game's code translated for the PC (decision D24 in [docs/DECISIONS.md](docs/DECISIONS.md)), without any of its files: you need your own legally obtained copy of the game.</sub>

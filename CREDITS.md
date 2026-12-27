# Credits

## Project

- **Project maintainer**: direction, testing on the real game.
- **Claude** (Anthropic), via Claude Code: AI assistant that wrote most of
  the code, tools and documentation.

## The game

*Ben 10: Protector of Earth* (PlayStation 2, 2007) was developed by High
Voltage Software and published by D3 Publisher. *Ben 10* and its characters
are trademarks of Cartoon Network. This project is unofficial and is not
affiliated with or endorsed by any of them. The screenshots in
[docs/images/screenshots/](docs/images/screenshots/README.md) show the
game's own content as run by this port; that content is their work, not
this project's.

## Art

The launcher's and the game's icons (`assets/icons/`) and the starfield in its window
(drawn by `launcher/src/ui.cpp` at run time) are the project's own work.

## Software the port is built on

| Project | Used for | License |
|---|---|---|
| [PS2Recomp](https://github.com/ran-j/PS2Recomp) (ran-j and contributors) | the recompiler and runtime (submodule `thirdparty/PS2Recomp`); `tools/ghidra_scripts/ExportPS2Functions.java` is a copy of its script, with one pass added (docs/findings/18 s.6); the port's VU model `src/vu/core/` was imported from its VU interpreter as patched by `patches/ps2recomp/0001-0074` (`tools/vu_core_import`, docs/findings/21 s.35) | GPL-3.0 |
| [GoogleTest](https://github.com/google/googletest) | automated tests (fetched by CMake) | BSD-3-Clause |
| [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) (Hans-Kristian Arntzen, Runar Heyer; Arntzen Software AS) | the GS on the GPU through Vulkan compute shaders, only with the CMake option `BEN10_PARALLEL_GS` (fetched by CMake at a pinned commit, not in the repository; docs/findings/27) | LGPL-3.0-or-later |
| [Granite](https://github.com/Themaister/Granite) (Hans-Kristian Arntzen), with [volk](https://github.com/zeux/volk) and the [Vulkan headers](https://github.com/KhronosGroup/Vulkan-Headers) | paraLLEl-GS's Vulkan layer (same option, fetched the same way) | MIT; MIT; Apache-2.0 |
| [SMAA](https://github.com/iryoku/smaa) (Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez) | the light anti-aliasing (`src/gs/native/edge_smoother.h`, docs/findings/83): the shader and its tables, from Granite's download | MIT |
| [SDL](https://github.com/libsdl-org/SDL) 3 (Sam Lantinga and contributors) | the window, keyboard, gamepads and sound (PS2Recomp's SDL3 host, `patches/ps2recomp/0106-host-sdl3.patch`; fetched by CMake at a pinned commit, not in the repository; docs/findings/38) | Zlib |
| PS2Recomp's dependencies (ELFIO, toml11, fmt, libdwarf, rabbitizer...) | fetched by PS2Recomp's CMake | each project's own |
| [Dear ImGui](https://github.com/ocornut/imgui) (Omar Cornut and contributors) | the launcher's window (fetched by CMake at a pinned commit) | MIT |
| [Inter](https://github.com/rsms/inter) 4.1 (The Inter Project Authors) | the launcher's text (`assets/fonts/inter`, subset to Latin letters, built into the launcher) | SIL Open Font License 1.1 |
| [Space Grotesk](https://github.com/floriankarsten/space-grotesk) (The Space Grotesk Project Authors), as packaged by [Fontsource](https://fontsource.org) | the launcher's titles (`assets/fonts/space-grotesk`, Bold, Latin subset, built into the launcher) | SIL Open Font License 1.1 |

## References (read, not copied)

| Project | Used for |
|---|---|
| [PCSX2](https://github.com/PCSX2/pcsx2) | PS2 reference behaviour: the tests' expected values cite its interpreter; its SPU2 (`pcsx2/SPU2`: mixer, envelope, register defaults) is the reference for the port's SPU2 model, docs/findings/23 (GPL-3.0) |
| [psx-spx](https://psx-spx.consoledev.net/) (nocash and contributors) | the SPU's documented behaviour (ADPCM, envelope, interpolation table) for the port's SPU2 model and its tests, docs/findings/23 |
| Near (byuu), with credit to nocash and Ryphecha | the closed-form fit of the SPU interpolation table that `src/audio/spu2/spu2_gauss.cpp` evaluates (as documented in PCSX2's `interpolate_table.h`) |
| [PS2SDK](https://github.com/ps2dev/ps2sdk) | the open-source libcdvd/libsif, used to recognise the Sony library functions in the stripped executable (docs/findings/15) |
| [Mind over Recomp](https://github.com/Maxilure/MindOver-Recomp) (Maxilure) | the repository organisation, the AGENTS.md rules and the `native_progress.py` board idea (GPL-3.0) |
| [Gitaroo Man Native](https://github.com/erinxocon/gitaroo-man-native), [BT2 Recomp](https://github.com/oric212/BT2-Recomp), [BT3-Recomp](https://github.com/z3xox/BT3-Recomp) | other PS2 ports built with PS2Recomp (docs/findings/02); BT2 Recomp's paraLLEl-GS integration was read to learn how to feed it (docs/findings/27) |
| [Ghidra](https://github.com/NationalSecurityAgency/ghidra) and [ghidra-emotionengine-reloaded](https://github.com/chaoticgd/ghidra-emotionengine-reloaded) | executable analysis (Apache-2.0) |
| [The Cutting Room Floor](https://tcrf.net/) | the game's debug options (docs/findings/03) |

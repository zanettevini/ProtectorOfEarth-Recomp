# Development roadmap

The phases are the master prompt's ([MASTER_PROMPT.md](MASTER_PROMPT.md)
s.6). This page lists what each depends on and the first concrete step.

| Phase | Topic | Depends on | Next step | Status |
|---|---|---|---|---|
| 0 | Environment and repository | — | — | **done** |
| 1 | Executable analysis | disc, Ghidra | — | **done** ([INITIAL_AUDIT](INITIAL_AUDIT.md)) |
| 2 | Recompiler | 1 | more per-instruction tests as bugs turn up (R13) | **done** for this game: 0 unsupported instructions, the whole game played |
| 3 | EE + VU runtime | 2, D3 | — | **done**: the port's own VU model, every microprogram translated ([findings/21](findings/21-vu1-translation.md)) |
| 4 | System services | 1, D2 | — | **done**: no IRX module runs ([findings/40](findings/40-controllers-players-iop-modules.md)) |
| 5 | Vulkan graphics | 3, 4, D4 | — | **done**: the native renderer ([findings/34](findings/34-native-renderer.md)) |
| 6 | Audio and input | 4 | — | **done**: SPU2 model, sound driver, SDL3 ([findings/23](findings/23-spu2-model-and-native-libsd.md), [26](findings/26-alasd-native.md), [38](findings/38-sdl3-host-vulkan-presenter.md)) |
| 7 | First execution | 3-6 | — | **done** |
| 8 | Compatibility | 7 | comparison with a PS2 or PCSX2; other PCs | **in progress**: played from start to end on Windows |
| 9 | PC enhancements | 8 | Smooth Motion out of its experimental state; a Linux release | **in progress**: resolution, widescreen, 60 fps, SMAA, PC Settings, launcher |

## Immediate priorities

1. Reports from other PCs, now that installing is easy (0.1.3).
2. The known visual problems (B31, B32 in [KNOWN_ISSUES](KNOWN_ISSUES.md)).
3. A finished program for Linux.

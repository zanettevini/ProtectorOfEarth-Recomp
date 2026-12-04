# pgs_compare

Offline comparison of the CPU GS and paraLLEl-GS (the GS on the GPU) on the
same input, without the game (findings/30). Built only with
`-DBEN10_PARALLEL_GS=ON`.

| File | What it does |
|---|---|
| `pgs_compare.cpp` | the `ben10_pgs_compare` target: replays a recording into a fresh CPU GS and into paraLLEl-GS; at the VBlanks where the recording holds the game's own GS memory, checks the replay against it, and compares the two GS (GS memory by 8 KB page, the displayed buffer pixel by pixel with a histogram of the differences); `--every N`, `--from V`, `--to V`, `--dump DIR` (BMPs: CPU, GPU, a map of the differences), `--cpu-only`, `--draws V` (the packets of one frame after which the two start to differ) |
| `pgs_synth.py` | writes a synthetic recording with one kind of primitive (`flat`, `gouraud`, `blend`, `fog`, `texfst`, `texstq`), to compare the two GS one rule at a time; no game data |

A recording from the game comes from `BEN10_GS_GPU=record`
(`src/gs/pgs_mirror.cpp`; format in `src/gs/pgs_view.h`): every GIF packet
the CPU GS receives and every VBlank's display registers, with the CPU GS's
memory every `BEN10_GS_GPU_CHECK_EVERY` VBlanks (default 600). It holds the
game's frames and textures, so it stays out of the repository
(AGENTS.md s.2): keep it in `user/` or a temporary folder.

```bash
cmake --build --preset linux-debug --target ben10_poe ben10_pgs_compare
# record the game from boot (here into the first level, about 3 minutes)
BEN10_GS_GPU=record BEN10_GS_GPU_RECORD=$PWD/user/gs.pgsr \
  out/build/linux-debug/ben10_poe game/SLUS_216.61
# replay; on a machine without a GPU, Mesa's lavapipe works:
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json \
  out/build/linux-debug/ben10_pgs_compare user/gs.pgsr --dump /tmp/pgs

# one rule at a time, no game:
python3 tools/pgs_compare/pgs_synth.py /tmp/g.pgsr gouraud 1 300
out/build/linux-debug/ben10_pgs_compare /tmp/g.pgsr --every 1
```

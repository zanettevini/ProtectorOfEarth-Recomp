# 79. Texture uploads: a call per pixel, on two threads

The native renderer's thread was busy 42% of the time in five levels at 60
fps (7 ms a frame), and 11 to 12 ms a frame in the Oil Derrick boss fight
(findings/74 s.6). Over half of that was texture uploads.

## 1. What was seen

The Windows profile of version 0.1.2, share of the thread's time:

| | five levels | the map (three visits) |
|---|---|---|
| `GSCpuBackend::UploadImage`, with what it calls | 23.3% | 54-55% |
| its own code | 11.3% | 26% |
| `WriteP8` / `WriteP4` / `WriteCT32` | 5.7 / 3.3 / 3.0% | 0 / 3-4 / 25% |
| `GraniteRenderer::execute`, own code | 3.1% | 10-13% |
| `GSMem::ReadTexture` | 1.3% | 6-8% |

- About 100 uploads per VBlank in levels, 127 on the map.
- Of the textures whose pages an upload had touched, nearly all held the
  same bytes as when they were decoded ("unchanged after an upload" in the
  `[gs-native]` line).
- The recorder's `GSMirror` thread replays the same uploads into a copy of
  its own with the same function (native_recorder.cpp), so the machine paid
  twice.

## 2. Why it cost that much

`UploadImage` had no fast path. For **every pixel** it went through the
format's `switch`, a lambda with two divisions for the next X and Y, and a
call through a table of functions; `Write*` then worked out page, block and
column from nothing. That is 70 instructions a pixel: 4.6 million for a
256x256 texture.

`execute`'s own time was mostly the check of s.1: the texture's pages hashed
again after each upload, with a hash that takes one multiplication after the
other. `ReadTexture`, in decodes and CLUT loads, copied an 8 KB page into a
buffer at every page border of every row.

Between the packet and `UploadImage` there is no copy on the renderer's
thread: it reads the frame's own buffer. The recorder makes two (one for the
frame, one for its mirror thread), on the thread that decodes the packets.

## 3. What was changed

1. **Uploads by rows and blocks** (`patches/ps2recomp/0126`,
   `GSMem::WriteRows`). The page address is worked out once per page column.
   Whole blocks (256 bytes) of PSMCT32, PSMZ32, the 16-bit formats, PSMT8 and
   PSMT4 are shuffled with SSE2, which every x86-64 CPU has. The edges, the
   other formats and other CPUs go pixel by pixel along a row. An upload cut
   by a packet goes on in the middle of a row. 4-bit images with an odd width
   keep the old loop.
2. **An upload says whether it changed anything.** While it writes, each
   piece is compared with what was there (`TakeUploadChanged`). When nothing
   changed, the textures made from those pages are not even looked at.
3. **When each page last changed** (`src/gs/native/texture_memory.h`,
   `PageWrites`) replaces a walk over all the textures per upload. The pages
   are the exact ones of the rectangle; the range used before was a rough one.
4. **A faster hash** for the textures whose pages did change: eight lanes
   side by side.
5. **Contents that come back are not decoded again.** The game uses the same
   pages for one texture after another (findings/33 s.4). A texture whose
   memory holds something else now is put aside for 8 frames, 32 MB of GPU
   memory at most; when the same texture with the same contents is asked for
   again, its image is still there.
6. **Decoding** reads whole rows (`GSMem::ReadRows`) and takes the colours of
   indexed formats from a table made once per texture.

`[gs-native]` has two new counts: textures "found again" (5) and "uploads
that changed nothing" (2). "Unchanged after an upload" now counts only the
textures that had to be hashed.

**Another way, not taken**: keep a copy of each upload's source and skip the
upload when the bytes are the same and nothing else wrote there. It needs
memory and a record of every write, and gains nothing when the game puts
several textures at one address in turn. Comparing while writing needs
neither, and the write costs little more than the comparison of the bytes.

## 4. Wrong pictures fixed on the way

A reference renderer (the old code decoding every texture for every draw)
showed that the old cache could keep a texture that was no longer what GS
memory held. Causes found by reading the code (which of them each random
scene met was not separated):

- PSMT8H, PSMT4HL and PSMT4HH textures were given the page size of PSMT8 and
  PSMT4, so changes in their later pages were missed.
- Uploads and textures that pass the end of GS memory, or are wider than
  their buffer.
- GS memory taken from the previous renderer (the switch of findings/49) did
  not mark the textures.
- The hash (FNV-1a over 64-bit words) gave the same value when only the top
  bit of two words changed: in a palette, the alpha of two odd entries.
- A texture drawn between two packets of one upload was taken as checked, and
  the half that came later was missed (found in the review).

Left as it was: whether an upload ends a surface drawn into
(`endUploadedSurfaces`) still uses the page size of PSMT8 and PSMT4 for the
H formats and does not wrap at the end of GS memory.

None of these was seen in the game, which uses none of the H formats
(findings/33 s.3).

## 5. How it was checked

On Linux, with throwaway programs and made-up data (no game data):

| Check | Result |
|---|---|
| `GSCpuBackend` before and after: random uploads in the 13 formats, whole or cut anywhere, repeated, one bit changed, past the end of memory, wider than the buffer, 4-bit with odd widths, local-to-local transfers in between; the 4 MB and the transfer's state compared after each; 24 seeds of 3,000 steps | identical |
| the same with clang and AVX2 (3 seeds), and with ASan and UBSan (3 shorter ones) | identical, no report |
| an upload that changed memory and was not reported | none |
| `tools/gs_replay`: draws, CLUT loads and uploads mixed, 4 seeds of 8,000 records, `GSCpuBackend` before and after | same hashes |
| the renderer on Mesa's lavapipe, pictures of every frame, scenes with changing and shared textures, parts of textures, mipmaps, uploads into the displayed buffer; without the cases of s.4; 14 seeds of 80 frames | before, after and reference identical |
| the same with the cases of s.4; 16 seeds of 80 frames | after = reference in all; before differs in 15 |
| a 1 MB texture with other contents every frame, more than fit in the 32 MB | identical; process memory 288 MB instead of 279 |
| `tests/runtime/test_texture_memory.cpp`, 9 tests, also built without SSE2 | pass |

Time of `UploadImage` for one image, repeated, on the 2-core test machine:

| | before | after |
|---|---|---|
| PSMT8 256x256 | 265 us | 3.7 us |
| PSMT4 256x256 | 342 us | 3.5 us |
| PSMCT32 256x256 | 271 us | 10 us |
| PSMCT24 256x256 (by rows) | 309 us | 92 us |
| PSMT8 64x64 | 17 us | 0.5 us |
| PSMCT32 16x16 | 1.5 us | 0.3 us |

In instructions (callgrind): PSMT8 256x256 from 4.59 to 0.056 million, PSMT4
from 5.05 to 0.050, PSMCT32 from 4.59 to 0.152.

CPU time of `execute` on the renderer's thread, a frame of 55 draws, each
with its texture (64 to 256 pixels a side) and palette sent again, about 100
uploads:

| Frame | before | after |
|---|---|---|
| each texture at its own address (0.9 MB) | 6.8-7.0 ms | 1.1 ms |
| three addresses for all of them (0.9 MB) | 7.6 ms | 1.0-1.1 ms |
| 24 textures, some of 512x256 PSMCT32, three addresses (3.4 MB) | 6.7 ms | 0.9-1.0 ms |

The rest is draws and Vulkan calls. Granite was built without optimisation
there, so in the game it is less.

## 6. Not checked

- The game itself, on Windows or Linux: how much of the 7 ms goes, and the
  two new counts, are for the next session's log and profile.
- How often the game's uploads change nothing. The gain of s.3 point 1 does
  not depend on it.
- MSVC and clang-cl. The changed sources pass MinGW's syntax check for
  Windows; the unit test was not checked for it.
- The whole project was not built with the patch; the changed files and
  those that use them were compiled one by one, and the patch applies on top
  of 0125.
- paraLLEl-GS and the CPU renderer as a whole: they use the same
  `GSCpuBackend`, which was checked alone.
- PSMCT24, PSMZ24 and the H formats have no block writer. The game does not
  upload them as far as the census goes.

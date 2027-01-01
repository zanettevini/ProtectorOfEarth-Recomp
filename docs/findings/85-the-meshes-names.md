# 85. The meshes' names: Smooth Motion knows which triangle is which

Asked for: a better Smooth Motion (findings/82). Its weak side was that it has
to guess: the GS's input is triangles without names, and equal enemies, black
outlines and repeated tiles look alike.

## 1. The game does name them

The game's drawing list shows it in the executable. A model is a set of records,
each with the address of a DMA packet made when the model was loaded
(findings/18 s.12). The function that draws models, `FUN_0010dd30`, writes the
frame's VIF1 list with `CNT` tags (the object's matrix and lights) and `CALL`
tags (17 places in the function) that lead to those packets. Skinned models are written
back **into the same packet** each frame. So the vertices go to VU1 from a
place that stays, and that address is the mesh's name. This is read from the
executable; that it holds in the running game is for s.5 to show.

What the list itself carries (`CNT` data written anew every frame: the HUD,
probably the particles) has no such name.

## 2. The way to the renderer (patch 0129, `ps2_draw_source.h`)

| Step | What it adds |
|---|---|
| DMA chain walk (game's thread) | which address each part of the gathered data came from; only what is inside a called packet (data behind `REF` may be written anew) |
| VIF1 interpreter (its worker) | the last such `UNPACK` names the next `MSCAL`/`MSCNT` |
| `XGKICK` | the packet takes the run's name and its number in the run |
| GIF arbiter, GS front end's queue | carry it with the packet |
| `GS::processGIFPacket` | counts packets and the vertices in each |
| `Recorder` | one `TriangleName` (8 bytes) for each triangle |

A triangle's name is then: mesh, packet of the mesh, last vertex in the packet.
The vertex number is the same in every frame, since the VU1 programs keep a
mesh's vertices in order and only switch the drawing of a triangle off.

Nothing is noted while Smooth Motion is off. No header that the generated files
include changed, so an update compiles a few files, not 21,000.

## 3. The matching (`frame_motion.h`)

1. A mesh that is there once in both frames: its triangles by their numbers.
   When clipping put vertices in, the numbers after them are others, and the
   looks say so; a sliding texture looks the same way. Both pairings are then
   tried, and the one that moves as the picture does is taken.
2. A mesh that is there several times: whole **objects** are paired, not
   triangles. What is drawn one after the other until a mesh comes again is an
   object. Each goes with the old one it is most like: near where the picture's
   motion would have put it, and of the same shape. Each of its parts must fit
   by itself too, and within 0.4 of the farthest a vertex may come: further,
   it is a new one. Where two fit alike, others are decided first. Meshes with
   more than some 64 copies are left to step 4.
3. Triangles of a matched mesh that were not drawn in the other frame have no
   match, whatever looks like them.
4. The steps of findings/82 s.3 for the rest, and for meshes of a few triangles
   (tiles), whose name says little.

Also:

- **A texture that slides** over its mesh (water, energy) is told from its
  numbers and now moves between frames too, over its edge as well. One that
  jumps (the pictures of a flame) changes at once.
- **A cut** to another camera on the same meshes: found because most of them
  are too far off or of another shape.
- Addresses that are other ones in every frame leave the picture as it was
  without names. **Not caught**: two equal models whose packets change places
  from one frame to the next, less than 256 pixels apart; each would start from
  the other's place. s.1 speaks against it.

## 4. Tested (no game here)

The level with a known truth of findings/82 s.7, its meshes named as the game
would: three rock meshes for 18 rocks, outlines from the same meshes, and a
crowd of seven enemies of one model shoulder to shoulder. Share of triangles
over 3 pixels from the truth, strongest shake:

| | without names | with |
|---|---|---|
| outlines | 0.39% | 0.02% |
| ground (one mesh of two triangles per tile) | 0.26% | 0.23% |
| rocks, two enemies | 0.02%, 0% | 0.02%, 0% |
| seven enemies | 0.33% | 0.31% |
| particles (no name) | 11% | 11% |

What is left in the crowd is mostly one enemy for one frame: it went about as
far as the next one stood away.

An independent review of the code found six more things, all fixed but the one
in s.3: clipping at another place with as many triangles, a new object that took
the past of another of its mesh up to 200 pixels away, `REF` data taken as
lasting, hundreds of copies of one mesh using up the time for the rest, and the
sources of a chain that was never read going to the next one in its buffer.

More tests: these, another drawing order, a sliding texture, moved numbers, a
cut, changing names, random input (also with AddressSanitizer and UBSan), and a
chain like the game's from the DMA registers to the GS, with and without the
VIF1 worker (`test_draw_source.cpp`).

**Not faster**: 10 ms for 89,000 vertices here with names and without. Most of
it is spent on every triangle in either case.

## 5. To see on Windows

The `[smooth]` line says every ten seconds how good the names are:

`names: A% have one, B% found by it, C% new, D% refused; compared in E ms`

- A high, B near A: the addresses are names, as s.1 says.
- C high while nothing new comes on the screen: meshes written to two buffers
  in turn. Their address would have to be joined to one name.
- D high: the numbers in a packet do not hold.

`BEN10_SMOOTH_NAMES=0` turns them off, to compare. `BEN10_SMOOTH_SAVE=logs/motion`
saves the names with the worst frames.

## 6. Next

- Particles: who writes them, and whether each has a place of its own in the
  game's memory.
- A shorter and steadier delay: the comparison's fixed cost (s.4), and the
  delay that follows the slowest of the last frames (2 to 14 ms in the session
  of 2026-12-26).

# 53. Two render targets for one buffer: the world vanished after a while

In the maintainer's Windows run of 2026-12-13 (afternoon), after a long
session (the level after Crater Lake), the loading screens and every
later level showed only Ben (or the alien), the HUD and the clear colour:
no level geometry. Starting the game again and loading the save there
showed the level normally: the fault built up during play.

## 1. What the log showed

The native renderer logs the first new surfaces (render targets) made
while 12 or more exist (findings/51 s.1). In the heavy scenes before the
fault it had 13-23 surfaces (normal is 3-5), and the log has runs like:

- a new colour surface at page 0x1B9, 10 pages wide, PSMCT24, with 13
  surfaces; again at page 0x1B9, now 14 surfaces; again, 15...
- the same at page 0x50 (a frame buffer) and 0x173.

A second surface at the same address means the lookup did not find the
first one. `findSurface` rejected a surface when the lines the caller
needs from its start (the scissor's bottom + 1) are more than it keeps
(512 PS2 lines). A draw whose scissor reached past line 512 therefore
made a new surface at the same address every time; `createSurface` only
removed older surfaces that started inside the new one, not at the same
address, so both stayed.

With two surfaces for one buffer, later draws went to whichever
`findSurface` preferred (the most recently used of the exact matches):
the level's draws to one, Ben and the HUD to the other, and the display
showed one of them. Both were drawn into every frame, so neither aged
out, and loading screens and later levels kept the split. The same bug
made the Area 51 boss's 81 surfaces (findings/51 s.1): the memory budget
of findings/51 stopped the freeze, not the cause.

## 2. The fix

- `findSurface`: a surface that starts exactly at the address matches
  whatever lines the caller asks for (what lies past its 512 lines is
  clipped, as before). The lines check stays for a buffer that starts
  partway into a surface (findings/34 s.4).
- `createSurface`: a surface of the same width at the same address is
  replaced, like the ones starting inside the new one.

## 3. Tested

On Linux, from the maintainer's save: Area 51 and Meteor Crater (the
level after Crater Lake) from a fresh start; pictures as before, 4
surfaces. The level after Crater Lake and a long session are to be tested
on Windows; the log should no longer show runs of new surfaces at one
page, nor more than a handful of surfaces.

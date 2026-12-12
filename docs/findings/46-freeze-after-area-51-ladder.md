# 46. A second freeze in Area 51, and a hang watch that records it

## 1. What was seen

With patch 0107 (findings/45) the first "Loading" of Area 51 passes. Near
the end of the level, after going down a ladder into a manhole, the game
froze again (Windows). The log's last line was again the Bink player's
sound module being loaded (a movie was about to play); then nothing, no
crash report. Closing the window printed `Game thread returned.
PC=0x1c1cd8 RA=0x12375c`.

## 2. What is known

- `0x001C1CD8` is `scePadSetActDirect` (the port's vibration function,
  `src/overrides/vibration.cpp`), called from `FUN_00123348` once per pass
  of the game's pad update. The game thread stops at a function call when
  the window closes, so it was passing there: the thread was in a loop
  that still updates the pads, not blocked inside the vibration call.
- Every log line that comes from the game thread's VBlank handler
  (`[fps]`) stopped: the loop does not let the VBlank handler run.
- Not known yet: what the loop waits for. Two candidates: memory again
  (another allocation refused, as in findings/45) or an answer from the
  movie player's IOP module that never comes.

## 3. The hang watch

Studying a freeze needs RAM copies taken during it, and taking them by
hand means playing to that point again. `src/diagnostics/hang_watch.cpp`
(on by default) does it by itself:

- it wraps the game's VBlank handler (`FUN_0012E5F8`) to note the host
  time of each call; a watcher thread reports a hang when there has been
  none for 8 s (`BEN10_HANG_SECONDS`): `[hang]` lines with the game's
  heap (the sbrk break at `0x00229248` against `EndOfHeap`) and the
  refusals so far, and two RAM copies 10 s apart in `BEN10_HANG_DIR`
  (`hang_<n>.bin`, `hang_<n>_later.bin`);
- it wraps the game's sbrk (`FUN_001C54B0`) and logs every refusal at once
  (`[heap] sbrk refused N bytes: break ..., limit ...`).

Verified: it compiles (a syntax check with the build's flags). Not yet run;
its first real use is the next run of this freeze.

## 4. Open

The cause of this freeze: to be read from the hang watch's RAM copies.

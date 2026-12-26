# 78. The memory card as the port's own code, and saves that are always whole

The last three pieces of the README board that were not the port's own
(MCMAN, MCSERV, Saves) are all the memory card. Its IOP modules were gone
already (findings/40 s.4); the game's library, the `sceMc*` functions of
findings/18 s.2, was answered by PS2Recomp's generic handlers
(`MemoryCard.cpp`). They work, but they write a save's files in place, one
after the other. How does the game save, and what is left when it is stopped
in the middle?

## 1. What the game has of the library

The 12 functions of findings/18 s.2, no others: init, open, mkdir, close,
read, write, sync, get info, get dir, chdir, format, delete. All calls come
from one object (states and commands below), on the game thread, for port 0,
slot 0.

## 2. How the game saves

Read from the translated code.

- `FUN_00137FD8` is called every frame. It polls `sceMcSync(1, ...)`; while
  no command is queued it sends one `sceMcGetInfo` after another; otherwise it
  runs the queued command's state machine.

| Command | Function | Calls |
|---|---|---|
| 2 format | `FUN_00136BB0` | Format |
| 3 is the folder there | `FUN_00136E40` | GetDir of `/BASLUS-21661`, 1 entry |
| 4 make the folder | `FUN_00136D68` | Mkdir |
| 5, 6, 7 | `FUN_00136C58`, `FUN_00137088`, `FUN_00136F10` | GetDir; nothing queues these |
| 8 a file's size | `FUN_001372B8` | GetDir of `/BASLUS-21661/*`, 20 entries; takes the name (+0x20) and the size (+0x10) |
| 9 read | `FUN_00137A30` | Chdir, Open (flags 1), Read of the whole file, Close |
| 10 write | `FUN_00137538` | GetDir twice, Chdir, Open (flags 0x202: write, create, no truncation), **one** Write of the whole file, Close |
| 11 delete | `FUN_001378D8` | Chdir, Delete |

Command 6 is the only one that passes GetDir's mode 1 ("go on"), which
PS2Recomp's handler ignores. Nothing queues it.

A save (the state at `0x00220430`, machine `FUN_00134EA8`):

1. The folder is not there: Mkdir (`FUN_00135490`). It is there: **delete
   `icon.sys`**, then find and read the 24,536-byte data file back, because
   it holds all the save slots (`FUN_00135698`; `FUN_001358C0` is the same
   without reading).
2. Write all five files, always (`FUN_001359A0`): the data
   (`BASLUS-21661`, checksum in its last field), the three icons, and
   **`icon.sys` last**.

A load (`FUN_00135C08`) wants an `icon.sys` of exactly 964 bytes and a data
file of exactly 24,536, then the checksum. So `icon.sys` is the game's own
mark for "this save is finished".

Notes for whoever changes this:

- A failed command drops the state machine at once: after a failed Write the
  file is **not closed**.
- `icon.sys` is made once, at the start (`FUN_00134C50`), and the icons'
  buffers are filled outside the save (`FUN_00134C00`), so they should be the
  same bytes every time: only the data file really changes. Nothing depends
  on it (s.7 also tests saves where every file changes).
- The game never looks at GetDir's times.

## 3. What an interrupted save left before

Stopped anywhere between the deletion of `icon.sys` and its last write
(about 35 calls of the library), the folder had no
`icon.sys`: the game then says the save is damaged, although the data file
was whole most of that time. Stopped inside the data file's write, the old
progress was gone too.

## 4. What it does now

`src/saves/memory_card_native.cpp` has the 12 functions, with the answers of
PS2Recomp's handlers; `src/saves/card_files.cpp` has the folder. The card's
folder and files are the same as before: no migration, and each reads what
the other wrote. `BEN10_NATIVE_SAVES=0` gives PS2Recomp's handlers back.

- **A group.** From the deletion of a save's `icon.sys` (also when there is
  none: a save that was interrupted once), or the making of its folder, until
  `icon.sys` is written and closed, every change is only in memory. The game
  sees its changes at once (GetDir, Open and Delete look there first); the
  card keeps the whole old save. A file written outside a group is a group of
  its own.
- **The end of a group**: the save on the card is copied to a new folder in
  `mc0-new/`; each file that differs is written to another one there, flushed
  to the disk and **read back**; only then it is renamed onto the card, which
  replaces the old file in one step; the copy goes to `mc0-previous/`. In this
  game that is **one rename**, of the data file. A new save is one rename of
  its folder.
- **If any of it fails**, the group is over: -5 to the game, one `[saves]`
  line, and the game sees what is on the card. It writes everything again
  when it tries again. The same when a file cannot be opened in the middle of
  a save. A failed save does not cost the version before; one that failed
  after some of its files were on the card keeps what they replaced.
- **A file still open** at the end of a group goes with it, as it is by then;
  what is written to it later is put on the card when it is closed. If the
  group failed, writing to it and closing it give -5.
- **The next start changes nothing on the card.** What a stopped run left in
  `mc0-new/` goes to `mc0-interrupted-<time>/` (`recoverCard`, called by
  `save_location.cpp`, also with `BEN10_NATIVE_SAVES=0`).
- **Kept**, all beside `mc0/`, where the game cannot list them: the version
  before of each save; a save without `icon.sys` that is written anew
  (`mc0-interrupted-<time>/`, so it does not replace a finished one in
  `mc0-previous/`); what a format took away (`mc0-formatted-<time>/`; the game
  offers a format only for a card that is not formatted, which this one never
  is) or the game deleted (`mc0-removed-<time>/`). The last two are never
  deleted. Of the interrupted ones the last ten stay, and the log names the
  one that goes; empty files, and copies of what the card or `mc0-previous/`
  has, are not kept at all.
- **A file held by another program**: half a second of tries to open, read
  back or replace it, then the save has failed. Two seconds for the folder of
  a new save, which Windows does not rename while one of its files is open:
  they are new, so a scanner looks at them just then.
- **Two copies of the game on one card.** The first holds `mc0.lock`, which
  the system releases when the process ends, however it ends. The second says
  so in the log and leaves `mc0-new/` alone. Both can save, as before: each
  works in a folder of its own and replaces whole files, so the card has the
  save of whichever was last.
- **Names from the game** are worked out as a path on the card first, so
  `..` ends at its root; on Windows names with `:`, device names, and names
  ending in a dot or space do not exist. Buffers must lie in guest memory
  whole, or the answer is -5.

On the game thread: GetInfo, the one call of every frame, looks at no file.
The disk is written in the last Close, flush included, timed as "memory card
file" for the `[hitch]` lines (findings/77). `sceMcSync` never has to say "not
yet", as before, and a normal exit has nothing to wait for.

On Windows the move is `MoveFileExW` itself: `std::filesystem::rename` may add
`MOVEFILE_COPY_ALLOWED`, which between two drives is a plain copy that can
stop half way. The flush is `FlushFileBuffers`, because `_commit` says
`EBADF` for every reason. Paths in `mc0-new/` are never longer than on the
card (the 260-letter limit); those in `mc0-previous/` are 9 letters longer,
and when that is too much only the copy is missing, with a log line.

`save_location.cpp` now also copies an old card under another name first, so
a copy that was interrupted is not taken for the card, and prints paths
without `path::string()`, which throws on Windows for names outside the
system's code page.

## 5. The wrong turn: a list of moves to finish later

The first version wrote the game's files to `mc0-pending/` as they came, put a
list of the moves in `commit.txt`, and finished an interrupted list at the
next start. Its own tests passed, saves stopped at every step included. An
independent review broke it with events that the tests did not combine:

- `commit.txt` could not be deleted (held for 2 ms by another program): the
  next save, stopped half way, was put on the card by the old list, torn;
- a list that waited for one start too long was carried out over a newer save;
- a write in place, the fallback for a held file, stopped half way, and the
  torn file was then kept as "the version before";
- a second copy of the game cleaned up what the first was writing, and every
  later save of the first failed.

All of them need something that is finished later, by code that no longer
knows whether it is whole or still the newest. So nothing is finished later
now: no list, no write in place, no repair, and a new folder for each save.
Most of these cases are gone by construction; the tests have them all.

What this gives up: a file that another program holds for long cannot be
saved over (PS2Recomp's handlers could, in place), and when several files of
a save change, stopping between two renames leaves whole files of both. The
data is moved last, so until then the save loads as the old one; the icons do
not matter for loading. In this game they do not change.

## 6. Differences from PS2Recomp's handlers

None for the calls of s.2. Others:

- A save folder without `icon.sys` never reaches the card (the game always
  writes one).
- A file open for reading is read whole at Open: later changes to it are not
  seen through that file number.
- Deleting a file that is open for writing gives -5 on Linux too, as on
  Windows.
- A full disk is an error of the last Close, not of a Write. The game looks
  at both.
- A file larger than 8 MB, more than a card holds, gives -5.

## 7. How it was tested

`tests/runtime/test_memory_card.cpp`, 24 tests, with made-up saves; run on
Linux, and 23 of them as a Windows program (MinGW) under Wine. All pass.

- The game's sequences of s.2 (init, info, load, new save, save over, load)
  and 60 random series of 250 calls, to both sets of handlers: the same
  return values, commands, results, guest memory and card. Then each side
  reads the other's card. With 1,500 series, address and undefined-behaviour
  sanitizers, on Linux: the same.
- A save stopped at every change on the disk, and the next start stopped at
  every change too: the old save or the new one before the start, and the
  start changes nothing on the card.
- Each step failing once ("disk full", "access denied", "not there"), and
  kinds of steps failing three times in a row; the version before stays.
- The cases of s.5: leftovers of any kind with a newer card, `mc0-new/`
  deleted in the middle, two copies of the game, a held file. Also a file
  that is changed before it is read back, a save
  without `icon.sys`, twelve formats, read-only files, the length of paths, a
  refused Open and a file still open at the end of a save, a failure between
  two renames, the saves folder copied while the lock is held.
- Processes killed at random moments with real flushes: 150 times in the
  tests and 600 in the review's program on Linux, 240 under Wine, half of
  them with a thread that opens every new file for 3 ms like a scanner. No
  damaged save, and none lost that the game was told of.
- The review's other programs: two processes saving at once, a disk with
  0 to 70 blocks left (0 damaged, 36 of 210 saves refused, all well after
  space was made); 40,000 saves with random failures, stops and `mc0-new/`
  deleted (half of them failed or were stopped: no damaged or older save on
  the card, and the next try always worked); under Wine 75 new saves and 75
  over old ones with a thread that holds each new file for 3 to 300 ms, all
  saved.

Time for the 38 calls of one whole save, on a Linux machine with an SSD:
0.5 ms before, 3 ms now, 12 ms at worst; the difference is the flush.

## 8. Not checked

- Real Windows: a virus scanner, a synchronised folder, a slow disk, the MSVC
  library, the 260-letter limit. The syntax was checked with GCC and Clang for
  Windows (MinGW).
- A power cut. The new file is flushed before the move, and the move itself
  too (Linux: the folder; Windows: `MOVEFILE_WRITE_THROUGH`); the copy in
  `mc0-previous/` is not. Whether a particular disk keeps its promise is
  another matter.
- Links on Windows. On Linux `mc0` as a link to another drive works (the
  other folders are then beside the real one); a link inside `mc0`, for one
  save, to another drive cannot be saved to, and the game is told so.

## 9. Still open

- The card always has 8 MB free, whatever the disk has (as before).
- Going back to `mc0-previous/` is by hand: close the game and copy the
  save's folder into `mc0/`.

## 10. In the game, on Windows (2026-12-26)

- **Saving** (5b2b258): the game loaded the save it had and saved over it:
  the data, the icon file and three icons at their sizes, the version before
  in `mc0-previous/`, icons and icon file the same bytes in both.
- **Loading that save** (67e0c6b, the program started again): from the title
  the game went to the map with a challenge of a later region open, played
  it and saved. The new data differs from the version it loaded in 37 of
  24,536 bytes (counters and what looks like a checksum at the end): it went
  on from it, it did not start anew.

Not tried in the game: a new save on an empty card, closing the game while
it saves, the same card with `BEN10_NATIVE_SAVES=0`.

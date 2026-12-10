# 42. The strat scripts and the pause menu

## 1. Question

Can the port add its own item ("PC Settings", [41](41-pc-settings-menu.md))
to the game's pause menu, as a real item that the cursor reaches and that
the game's menu draws?

## 2. Where menus come from

- The executable has no menu text. Searching the ELF and `GAME.WAD` for an
  item's text found nothing: the `.pss` files ("strat" packs, header
  `BIGB`, then `<Strat Wad>`, findings/16 s.5) are packed, and the text is
  only in RAM once a pack is loaded.
- In a RAM copy of the paused game (BEN10_RAM_DUMP, findings/41 s.2) the
  text is found as **GameText** objects: 10 languages x 8 bytes
  (`{pointer to the text, 0}`). Language 0 holds a key such as
  `Panel-Options-N` (screen "Options", entry N), language 1 the English
  text; the others are empty on this disc. `ass_PcCompareGameText` reads
  entry (game object +0 = language) of such an object, which is how the
  layout was confirmed.
- The menus are not data tables: each screen is a script ("strat") that
  builds an array of GameText pointers, spawns a generic menu strat to show
  them, and acts on the chosen index. The text is drawn every frame by
  `ass_DisplayText*` calls (the draw list at `0x00281A50`: position, scale,
  colour, the text; the selected item larger and yellow).
- The game has script functions for a PC version (`ass_PcReadOption`,
  `ass_PcWriteOption`, `ass_PcSaveOptions`, `ass_PcSetCursor`): on the PS2
  they are empty (`jr $ra`).

## 3. The bytecode (FUN_00193b00)

Known from findings/35 s.14: one 32-bit word per instruction, the opcode
in the top byte, a table of 256 handlers at `0x0023E7D0` (222 distinct),
operands are slots (4-byte variables) of the object's banks
(+0x1F8). The script position is object +0x1F0, the call stack pointer
+0x1F4.

Operand bytes, from the handler's prologue: `a` (bits 0-7), `b` (8-15),
`c` (16-23). Opcodes read so far (from their handlers):

| Opcode | Meaning |
|---|---|
| 0x32 | slot c = a (signed byte) |
| 0x5A | slot c = the next word |
| 0x78 | jump by the signed low half-word, in words, from the next instruction |
| 0x79 | jump (same offset) if slot c != 0 |
| 0x7A | jump (same offset) if slot c == 0 |
| 0x7E | call: push the address after the next word, go to (that address + the next word, in bytes) |
| 0x88 | return |
| 0x84 | switch on slot c: next words low, high, default offset, then one offset per value (offsets in bytes, read as words) |
| 0x80 | call the native function whose address is the next word (the ass_* table), no result |
| 0x81 | the same, result in slot c |
| 0x47 | wait (frame count in operand a, or in the next half-word) |

`tools/analyzer/strat_dump.py` prints a range of a RAM copy with these
names, the ass_* names from the ELF's table and the GameText keys; with
`--calls` only the native calls.

## 4. The pause script (one run: these addresses move with the heap)

The pack's code was at about `0x0087C000`-`0x00880000`; the pause strat's
object at `0x01F23810` (script position `0x0087F278`, bank `0x008B9CC0`).

- On pause: `ass_SoundPause`, `ass_PauseTextures(1)` (the flag of
  findings/41 s.2), spawn of the menu strat; on resume
  `ass_PauseTextures(0)`, `ass_SoundUnpause`.
- The item list: slot 2 is an array (header, then pointers). For each item
  the script does `slot15 = index; slot16 = GameText; call add-item`, where
  add-item is two instructions: store slot16 at array[slot15], return.
  Index 0 is the resume item, 1 the combo list, 2 one of two items
  (return to the map or quit, depending on a condition), 3 options, 4 the
  co-op "drop player" items (one or the other), 5 and 6 debug items
  (shown only with a condition). Unused indices stay null and are not
  shown.
- The choice comes back in slot 4 (the script prints it with
  `ass_PrintString`/`ass_PrintInt`, debug output) and goes through a
  switch (opcode 0x84) on slot 4 with low 0, high 6, a default and seven
  targets.

## 5. The choice, the options screen and the strat types (second run)

A second run (pause menu, cursor on the options item, the options screen
open, cursor moved) gave more of the picture. Addresses again from one
run.

- **The switch** (opcode 0x84 on slot 4): each table word is a byte
  offset from the address after that word (the default too). Index 3,
  the options item: send two messages (one 32-bit id) to the menu strat
  (slot 8) and the pause strat's helper (slot 3), which hide them; spawn
  the options screen (`ass_SpawnAfterS` with its strat type); then wait,
  one frame at a time, while `ass_GetStratAddr` still finds it; then send
  the two "show" messages and jump to the end of the switch. The
  default (an index outside 0-6) leads to the code that handles a cancel.
- **Opcode 0x0A**: slot c = slot a (copy). **0x5B**: slot c += the next
  word (float). **0x47**: wait (one frame with operands 0xFFFF).
- **Strat types**: a table of 0x44-byte records, each with the type's
  name (`PauseMenu`, `Ben10InGameOptionsScreen`, `Menu`,
  `Ben10OptionsScreenAudio`, `WiiMenuCursor`, `DebugMenu`,
  `PanelEditor`, ...) at +4 and its code's entry at +8.
- **The options screen** (`Ben10InGameOptionsScreen`): every frame it
  sets font 1, text scale 1.4 and draws its title at (-100, -190)
  (relative to the screen's centre, `ass_DisplayText` centres the text);
  then font 0 and, for each item, a draw-item subroutine with the index,
  the cursor, the y (from -85, +35 per item) and a GameText; each
  "Label: Value" pair is its own GameText (one per value), chosen with a
  flag. The selected item is drawn larger and in yellow, with a small
  random/sine flicker of its colour (`ass_RndF`, `ass_SinF`,
  `ass_DisplayTextCol`). Then scale 1.2 and the button prompt at
  (90, 142). The drawn text ends up in the frame's text list
  (`0x00281A50`: position, scale, colour 0x80808080 or yellow 0x80800080,
  the text).
- The PS2 RAM between `0x000C0000` and `0x000FFFFF` stayed zero in every
  copy: neither the game nor the runtime's kernel area
  (`0x00020000`-`0x0007FFFF`, `ps2_kernel_ram.h`) uses it. A place for the
  port's own script blocks and GameText objects.

## 6. Plan for the real item (in progress)

Revised with s.5: the screen is the port's own, drawn every frame with
the game's own text functions and the options screen's parameters, so it
looks like the game's.

1. Detect the pause script once its pack is loaded (the add-item and
   switch sequences, found by pattern, not by address).
2. GameText for the new item: allocated by the port in guest memory, with
   language 1 = "PC Settings".
3. Add the item: replace one add-item sequence (5 words) by a call (0x7E,
   32-bit offset) to a block of the port's that does the original add and
   then `slot15 = 7; slot16 = the new GameText; call add-item`, and a jump
   over the rest of the replaced words.
4. The choice: index 7 is outside the switch (high 6), so it takes the
   default. The default's offset points at a block of the port's: a
   switch on slot 4 (7: the port's case; anything else: the original
   default, through the switch's 32-bit offset). The port's case is the
   options case with the spawn and wait replaced by a loop that calls a
   native function of the port every frame (bound to one of the empty
   `ass_Pc*` addresses, so the call goes through the game's own
   native-call opcode) until it returns 0, then the same "show" messages
   and the far jump to the end of the switch.
5. That native function draws the PC Settings screen like the options
   screen (s.5: title, "Label: Value" items, the selected one yellow and
   larger, the prompt), reads the controller, changes the options
   (`settings::change`) and saves them when the screen closes.
6. Still to learn: the options screen's top and bottom bars (drawn by
   another strat or panels), its sounds, its left/right handling, the
   menu strat's array handling (gaps, cursor wrap), and when to patch
   (the pack is loaded at level start).

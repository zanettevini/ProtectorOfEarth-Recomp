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

## 5. Plan for the real item (not done yet)

1. Detect the pause script once its pack is loaded (the add-item and
   switch sequences, found by pattern, not by address).
2. GameText for the new item: allocated by the port in guest memory, with
   language 1 = "PC Settings".
3. Add the item: replace one add-item sequence (5 words) by a call (0x7E,
   32-bit offset) to a block of the port's that does the original add and
   then `slot15 = 7; slot16 = the new GameText; call add-item`, and a jump
   over the rest of the replaced words.
4. The choice: index 7 is outside the switch (high 6), so it takes the
   default. Point the default's offset at a block of the port's that calls
   a native function of the port (bound to one of the empty `ass_Pc*`
   addresses, so the call goes through the game's own native-call
   opcode), which opens the PC Settings screen; the block waits while it
   is open, then goes where the options item goes when its screen
   closes (to be read), so the pause menu comes back.
5. Still to learn: what the default case does today, the code after the
   options item, the menu strat's handling of the array (count, gaps,
   cursor wrap), where free guest memory for the blocks can come from
   (the game's heap or a range the runtime does not use), and when to
   patch (the pack is loaded at level start).

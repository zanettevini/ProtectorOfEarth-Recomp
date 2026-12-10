# 44. "PC Settings" in the game's pause menu

## 1. Question

The port's options were first a menu drawn over the game with Dear ImGui
([41](41-pc-settings-menu.md)). The maintainer asked for every option to
be inside the game instead, "as if it had been made for the original
game": a real item in the pause menu and a screen in the game's own
style, with nothing drawn by the port on top. This finding is how that was
done, following the plan of [42](42-strat-scripts-pause-menu.md) s.6. The
ImGui menu, its shaders and the Dear ImGui dependency were removed.

## 2. The item

Done as planned in 42 s.6 (`src/menus/pause_pc_settings.cpp`): at every
pause (`ass_PauseTextures(1)`, called before the pause strat is spawned)
the loaded pause script is searched by its words (the options item's
add-item sequence with the GameText key `Panel-Options-21`, the switch on
slot 4 with low 0 and high 6, the options case's shape), and:

- the options item's words call a block of the port's that adds the
  options item as before, then a seventh item (index 7) whose GameText is
  the port's (`Panel-PcSettings-1` / "PC Settings", in the port's corner
  of guest RAM, 42 s.5);
- the switch's default offset points at a block of the port's that sends
  7 to the port's case and anything else to the original default.

Wrong turn: with only that, the item was not shown. The generic menu strat
("Menu") gets the item count from the pause strat's **slot 5** (7, set
before the list is built) and wraps the cursor with it. The port's block
now also sets slot 5 to 8; the item then appears after "Options" and the
cursor reaches it.

## 3. Choosing the item

The menu strat, every frame (read from its bytecode in a RAM copy with
`tools/analyzer/strat_dump.py`):

- moves the cursor with up/down, skipping empty entries of the item
  array, plays the menu's move sound and sends message `0x8D7C7393` with
  the new index to the pause strat;
- on Cross, plays the accept sound and sends message `0x405E0814` with the
  cursor index (`ass_SendByStratPtr`).

The pause strat's trigger for `0x405E0814` (a trigger record: message,
handler, the slot that receives the argument) is a two-word handler that
copies the index into slot 4; the main loop then prints "Got pause menu
selection" (an empty debug print on the PS2) and reaches the switch on
slot 4. Index 7 worked the same way as the others: the menu needed no
change.

Wrong turn: Cross on the item seemed to do nothing. A RAM copy showed the
patches in place and slot 4 back at -1: the port's case had run and left
at once. The port's native function checked the script position at object
+0x1F0 to know it was called from the port's block, but the interpreter
(`FUN_00193b00`) keeps the position in `$s0` while a script runs and
writes +0x1F0 back only when the script waits (its prologue loads
`$s0` from +0x1F0; the native-call handler advances `$s0` past the
function word and calls the function with `jalr`). In a native function
`$s0` is the position just after the call. The check now reads `$s0`.

## 4. The screen: how the game draws its options screen

`Ben10InGameOptionsScreen` draws, every frame, with script functions
(42 s.5): the title, the items through a draw-item subroutine, the
prompt. Comparing the game's text list (`0x00281A50`) for the options
screen with the port's first screen showed the port's text too high and
too far apart (title y 34 against 46.7, items every 35 lines against
32.67). Reading the bytecode again:

- the positions and scales are multiplied by **script globals** before
  the calls. Opcode 0x42 with operand b = 0x7x reads global `a` into
  slot `c` (one of 15 operand tables, chosen by b's high nibble, at
  `0x0023EBD0`); the globals are an array of words at
  `*(0x00222594) + 0x1004`. Global 5 multiplies x (1.0), global 6
  multiplies y (0.9333 = 448/480), global 7 multiplies the text scale
  (1.0); globals 1-4 hold 640 and 448. Same values in the RAM copies of
  the game's options screen and of the port's screen (first level).
- the draw-item subroutine raises each item by 16 x its scale before
  multiplying (1.2 for an item; the selected one's larger scale);
  unselected items are white (r, g, b = 1), the selected one yellow
  (1, 1, 0) and larger: 1.4132-1.4133 in the game's text list in two RAM
  copies. (The subroutine computes that scale from `ass_SinF` of a value
  the screen accumulates; how it varies was not measured.) A random
  offset of the selected item is scaled by a slot that the screen sets
  to 0.
- the title: font 1, scale 1.4, at (-100, -190); the items: font 0 from
  y = -85 every 35; the prompt "\x02 Exit" (the game's Triangle icon) at
  (90, 142), scale 1.2.
- the menus' sounds are globals too: 0x0E accept, 0x0F cursor move, 0x10
  back (`ass_SoundPlay1` with the global's value, as the menu strat and
  the cheat screen do).

`ass_DisplayText` itself adds (320, 224) and centres the text across; it
does not scale. With the globals and the raise, the port's screen gives
the same text list as the game's options screen: title y 46.67, items at
123.56, 159.41, 192.08, 224.75 (the selected first one included), prompt
356.53, the selected item's colour word `0x80008080`, in both.

## 5. The bars

The green bars above and below the options screen are a strat of their
own, type `HoverBoardUI`, spawned by the options screen with
`ass_SpawnAfterS` (5 arguments, including 700.0 and 300.0), its handle
kept in slot 0x17; the pause script then sets a flag 0x40000 in the new
strat (opcode 0x27 selects the strat in a slot for the next instruction,
0x42/0x43 with b = 0x5x read and write one of its properties: the same
words the pause script uses for the options screen). To close, the
screen writes 3 to property 0x12B of the bars' strat (opcode 0x44), and
waits until `ass_GetStratAddr` of the handle is 0: the bars slide out
and remove themselves.

The port's case copies those 17 + 7 words from the loaded options script
(found by their shape; the type address must name `HoverBoardUI`) into
its block, around the screen's loop. They use slots 0x17-0x1F of the
pause strat, some of which the pause script keeps values in (0x1E and
0x1F are read in its main loop), so two more empty PC functions of the
game, `ass_PcEnterGuiMode` (`0x001957D0`) and `ass_PcExitGuiMode`
(`0x001957D8`), are replaced by the port to copy those nine slots aside
before and back after (the slot bank: object +0x1F8). If the words are
not found, the screen works without bars (logged).

## 6. Leaving the screen

The pause menu reads **new** presses. When the screen closed on the frame
Cross was pressed ("Accept Settings"), the pause menu, shown again on the
next frame, saw the same press and chose "PC Settings" again; Triangle
would have resumed the game. The screen now closes, draws nothing, and
returns "closed" only once Cross and Triangle are both released.

## 7. The block (index 7)

In order: the options case's 15 words that hide the pause menu; enter
(keep the slots); the bars' 17 words; the loop "slot1A =
ass_PcReadOption(); if 0 leave; wait one frame; repeat" (one frame of the
screen per call, `src/menus/pc_settings_screen.cpp`); the bars' 7 closing
words; exit (slots back); the options case's 15 words that show the pause
menu; a switch with only a default, as a far jump to the switch's end.

## 8. Verified

Linux, debug build, native renderer, first level (keyboard: Return
pauses, arrows, X = Cross, V = Triangle):

- "PC Settings" listed after "Options"; the cursor reaches it.
- Cross opens the screen: title "PC Settings", Display, Graphics,
  Controls, Accept Settings, the Triangle prompt, the bars; the text list
  as in s.4.
- Display opens; Down then Right changed "Vertical Sync", applied at once
  (`[pc-settings] vsync = ...`).
- Triangle back to the first page; "Accept Settings" saved the change to
  `ben10_poe.ini` and returned to the pause menu, without opening the
  screen again; Triangle on the first page returned to the pause menu
  with the game still paused.

Not tested: Windows; a gamepad; the screen in other levels (the pack is
loaded per level; the patch runs at every pause); the sounds were not
heard (the test machine has no sound output); values that apply at the
next start.

## 9. Open

- The selected item's scale is a constant (the value measured); the game
  computes it from a sine, which may make it pulse.
- The game's options screen waits for the bars to be in place before
  drawing its text; the port's draws at once.
- The options with many choices are changed one step at a time with
  left/right, as the game's own options are; the game's screen has no
  lists to pick from.

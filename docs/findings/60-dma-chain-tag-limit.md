# 60. The HUD and the pause menu in the Hoover Dam boss fight: a DMA chain cut at 4096 tags

## 1. What was seen

On Windows, in the boss fight at the Hoover Dam (the level after the map's
Hoover Dam card), the HUD (the Omnitrix, the health and energy bars), the
boss's health bar and some textures flickered and vanished, and the pause
menu was invisible. The same fight in PCSX2 shows all of them.

## 2. How it was found

The wrong turns first, because they ruled out most of the port:

- Draws that sample their own render target were skipped in that fight
  (findings/59); they now use a copy, but the defect stayed.
- The defect stayed with fast VU math off (findings/57), with 60 fps off,
  with the CPU GS instead of the native renderer (`renderer = cpu`), with
  `BEN10_ASYNC_VU1=0` and `BEN10_VU1_NATIVE=0` together (VIF1 and VU1 on
  the game thread in PS2Recomp's interpreter), with `BEN10_GS_THREAD=0`,
  and (much less often, but still) with the wait-loop steps at 32 cycles
  and widescreen off. So neither renderer, the VIF1 worker, the
  translated VU code nor the GS thread was the cause.

Reproduction on Linux, with a memory card that has the level unlocked:
the game under Xvfb with the CPU GS (`BEN10_GS_GPU=cpu`,
`BEN10_PRESENTER=sdl`), keys sent with `xdotool`. Pausing in the fight
showed no menu at all, every time; the boss bar was also missing in
some runs while playing. Pausing earlier in the level's opening
cutscene showed the menu.

Then:

1. **GS command recording** (`BEN10_GS_RECORD`, `BEN10_GS_RECORD_KEY=1`,
   F9 while paused; `tools/gs_replay --list`, which now also prints each
   draw's Z range, TEST and ALPHA registers, XYOFFSET and first vertex
   colour). The HUD's draws were there (with alpha 0: the game hides the
   HUD while paused, which is normal), but there was no draw of the pause
   menu and none of the boss bar. Each frame's 2D section ended right
   after the boss bar's texture upload and CLUT load; the next records
   were the VBlank's display copy and the next frame.
2. **The game's side.** A call trace of the panel draw method
   (`FUN_0018e990`, called from the panel list walk `FUN_0018bae0`, which
   the frame's render function `FUN_00143950` calls) showed it called for
   the pause menu's panels in the bad state too. In an EE RAM copy
   (`BEN10_RAM_DUMP`) made while paused, the frame's VIF1 packet buffer
   (two of them, around `0x00390000` and `0x00547000`) held the boss
   bar's and the pause menu's GIF packets (VIF `DIRECT` blocks behind
   `cnt` DMA tags, textures by `ref` tags), after the HUD's. So the game
   built the whole list, and the part after a point never reached the GS.
3. **The runtime's chain walker.** `PS2Memory::writeIORegister`, for a
   channel started in chain mode, follows the DMA tags and gathers the
   data into one buffer; it stopped after `kMaxChainTags = 4096` tags and
   dropped the rest without a word. A log of the chain lengths showed VIF1
   chains of 4,569 to 4,792 tags in that fight. The 2D layer is the end of
   the list, so it is what was cut; how much of it was cut changed with
   the length of the 3D part, hence the flicker.

The pause menu's "PC Settings" item (findings/44) made it a little
worse, as one more item lengthens the list: with
`BEN10_PAUSE_PC_SETTINGS=0` the menu showed in the paused fight, but the
HUD still vanished while playing.

## 3. What it is

- The real DMAC follows a chain until an `end` tag (or a `ret` with an
  empty stack, or a tag with the IRQ bit and TIE); there is no count
  limit. The 4096 in the runtime was a guard against a chain that loops
  forever.
- The game's frame list on VIF1: one chain per frame, `cnt` tags with
  two VIFcodes each (`NOP`/`FLUSHA` + `DIRECT n`) carrying GIF A+D
  packets for texture uploads, CLUT loads and the 2D panels' REGLIST
  packets, `ref` tags for texture data that starts with its own VIF
  `DIRECT` and GIF `IMAGE` header. A panel costs about six tags.

## 4. What we changed and how it was verified

Patch 0114: `kMaxChainTags` is 1 << 20, and a chain cut by the guard is
reported once (`[dma] channel 0x...: chain cut after N tags (loop
guard)`).

Verified on Linux with the CPU GS: in the fight the boss bar stays on
screen, and the pause menu shows with the PC Settings item. ctest passes.

## 5. Open

- Not yet checked on Windows (the native renderer).
- Other busy scenes may have been cut the same way, and not only their
  2D layer: whatever a cut chain carried after tag 4096 was lost, VU1
  microprograms (`MPG`) and texture uploads included. A 70-minute
  Windows session ending in a late level (`33_05`, `33_06`) with "several
  parts of the level invisible" logged `[VU1 reserved lower] ...
  instruction=0xfffffffb` ten times in its last minutes (pc 0x19c8,
  0x1978, 0x3bb8): VU1 ran code memory that held no program, which is
  what a lost `MPG` upload looks like. The scenery that vanished in Crater
  Lake and at the start of the third level (KNOWN_ISSUES B29) fits the
  same explanation (a scenery microprogram lost, Ben and the HUD still
  drawn by others), and the single `[VU1 reserved lower] pc=0x370` line
  seen in earlier long runs too. Neither has been reproduced with the
  fix yet.

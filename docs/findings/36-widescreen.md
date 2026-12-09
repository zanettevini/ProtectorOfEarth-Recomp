# 36. Widescreen: the game's own 16:9 mode

## 1. What was asked, and what the game has

A 16:9 mode in which nothing is stretched: the 3D shows more at the
sides, and the 2D (HUD, menus, text, title art, movies) keeps its shape.

The executable's strings already name a widescreen mode: the scripts
have `ass_GetConsoleWidescreen`, `ass_SetPanelScaleWideScreen`,
`ass_SetPanelScaleNormWideScreen` and `ass_GetDialogWidescreenPivot`, and
the movie player prints "16:9 anamorphic movie @ 16:9 aspect", "16:9
anamorphic movie @ 4:3 aspect" or "full screen movie". The game was
written for a PS2 on a 16:9 TV that stretches the 640x448 picture to
16:9 (anamorphic): its 16:9 mode draws narrower 2D and a wider 3D view
so that, once stretched, everything has its shape.

## 2. How the mode is chosen

Two switches, found by following the strings and their callers in the
generated code:

- **The console's TV type.** `FUN_001cc2f8` is libscf's `sceScfGetAspect`
  (its structure is the PS2SDK's: `GetOsdConfigParam`, then bits 1-2 of
  the first word: 0 4:3, 1 full, 2 16:9). Its only caller,
  `FUN_00142e88` (name TBD), returns 1 for 16:9, and only
  `ass_GetConsoleWidescreen` (0x00184b50) calls that: the scripts can
  ask, the C++ code does not. The runtime's console settings say 4:3
  (PS2Recomp's `ensureOsdConfigInitialized`).
- **A flag in the game's settings block.** The game object (0x00266C70)
  keeps at +0xA4 (also read as the word at 0x00266D14) a pointer to a
  settings block (vibration, autosave, difficulty, subtitles, volumes);
  its +4 is the widescreen flag. The C++ code reads it in every place
  that draws differently for 16:9:
  - `FUN_00118cf0`, the 3D projection: with the flag its second float
    argument is multiplied by 4/3 (0x3FAAAAAB) and its first by 0.85
    (0x3F59999A) (by their use, the aspect and the field of view; not
    checked further).
  - `FUN_00118e40`, the 2D (orthographic) projection: x scaled by 3/4.
  - `FUN_001060d0`, `FUN_00106170` and others (`FUN_00128680`,
    `FUN_00128dc8`, `FUN_00128ec0`, `FUN_00129860`, `FUN_0018f0b8`,
    `FUN_0018f150`, `FUN_001a3ff8`, `FUN_0012ccd0`, `FUN_0012db58`,
    `FUN_00150868`, `FUN_00192488`, `FUN_001a3cb0`): 2D placement with
    the same 3/4.
  - the HUD panels (`ass_SetPanelScaleWideScreen`,
    `ass_SetPanelScaleNormWideScreen`) and the scripts (`ass_GetSystemVar`
    case 5).
  - the movie player's start, `FUN_0017cdb0` (s.3).

  No code in the executable writes the flag (searched: every store
  through the 0x00266D14 pointer or the game object's +0xA4). The block
  is loaded from the memory card with the save (a gdb watchpoint on it
  during menus and New Game saw no write; the log of a run that set it
  showed it back at 0 after the memory card load), so the flag can only
  come with the data: the game's 16:9 mode is complete but never turned
  on in this build.

## 3. Movies

`FUN_0017cdb0` starts a movie; bit 0 of its third argument marks a 16:9
anamorphic movie. For such a movie the flag chooses between filling the
picture (16:9 TV) and letterboxing it (`FUN_00118320(1)`, 4:3 TV). Any
other movie is "full screen": drawn over the whole picture whatever the
TV, which a 16:9 TV stretches. The logos and the opening are all "full
screen" movies (the opening has its own black bars inside a 4:3 frame).
While one plays the player's "playing" word at 0x0021E058 is 1 (set in
`FUN_00118320`, cleared at 0x001184E4), and `FUN_00117b80` draws each
frame.

## 4. What the port does

`src/overrides/widescreen.cpp`, with `BEN10_WIDESCREEN=1`:

- each function in s.2 that reads the settings flag is wrapped and sets
  it to 1 first (and to 0 without the option, so a save written in one
  mode does not carry it into the other);
- `sceScfGetAspect` returns 2 (a console on a 16:9 TV), for the scripts;
- the window shows the picture at 16:9 (`PS2Runtime::setDisplayAspect`,
  patch 0102), and at 4:3 (pillarboxed) while a "full screen" movie
  plays, so those keep their shape too.

Without the option the picture is now shown at 4:3, the shape a 4:3 TV
gave it; the runtime used the ratio of the 640x448 pixels (10:7) before
(findings/32 s.6). `BEN10_ASPECT=source` keeps the 10:7.

## 5. How it was checked

Linux, native renderer, the same route to the first level in both modes
(title, main menu, difficulty, save slot, the level, the tutorial
pop-up, the pause menu, the combo list):

- **Before the flag** (console TV type 16:9 only, picture at 16:9):
  everything stretched; the 3D showed the same view as at 4:3, wider.
- **With the flag**: the 3D shows more at the sides (the "Closed" sign
  at the right of the first level's gate is in view); the HUD's Omnitrix
  dial has the same width/height ratio as at 4:3 (about 1.05 in both,
  measured on zoomed screenshots); the title art, the main menu's
  Omnitrix and the logos keep their shape; menus and pause frames are
  laid out for 16:9 by the game.
- **Movies**: shown at 4:3 inside the 16:9 window while they play.
- **4:3 mode** after the widescreen runs: unchanged, picture at 4:3.
- With `BEN10_60FPS=1` as well: the level runs, the jump fix of
  findings/35 s.14 still holds.

Screenshot: `docs/images/screenshots/11-first-level-widescreen.png`.

## 6. Open

- Windows untested. The window keeps its size: in a window that is not
  16:9 the picture has black bars (fullscreen on a 16:9 monitor fills
  it).
- Not yet seen in 16:9: the in-game cutscenes, the level map, every
  alien's HUD and the later levels' menus.
- The renderer still draws 640x448 (times the native scale) for a
  16:9 picture: at scale 3, 1920 pixels across, as many as a 1080p
  screen has; at lower scales the picture is softer across than down.
- The flag is the game's own and so are its choices (the 0.85 above);
  nothing of the game's 16:9 layout is changed by the port.

# 63. Skipping the intro movies; the launcher's Game and Experimental settings

Two requests of the maintainer (2026-12-19): an option to skip the logo
movies at boot, and more options in the launcher's Settings page, with an
"Experimental" tab for fast VU math and the port's BEN10_ flags.

## 1. The intro movies

What was seen: every start plays five Bink movies before the title screen
(ESRB.BIK, Legal.BIK, CN.BIK, D3.BIK, HVSIntro.BIK; findings/25 s.4); each
must be skipped with a button.

How it was found:

- findings/25 s.3: the player's Play (`FUN_00118508`, from the script
  function `FUN_0017cdb0`) returns 0 at once when the player is not ready,
  and the game then goes straight on (that is how every movie was skipped
  before the player worked).
- First guess, wrong: the name in `$a1`. A trace of each call
  (`BEN10_SKIP_INTRO_TRACE=1`) read an empty string there. Play's first
  instructions keep `$a1` in `$s2` and store it at `0x0021E070` (a word,
  name TBD), and pass `$a0` to the formatting call (`FUN_001f9de8`, with
  the format string at `0x002395F0`) that builds the file name. The name
  is in `$a0`, without ".BIK": `esrb`, `legal`, `cn`, `d3`, `hvsintro`.

What was changed: `src/overrides/skip_intro_movies.cpp` replaces Play when
`BEN10_SKIP_INTRO=1` (`skip_intro`, off by default): for one of the five
names (with or without ".bik", any case) it returns 0 to the caller without
calling Play; any other movie goes to the generated function. Shown as
"Skip Intro Videos" in the game's PC Settings (Display, next start) and in
the launcher's Game tab.

Checked on Linux under Xvfb: the five calls logged as skipped, then
`[TITLE SCREEN] starts`, no hang.

## 2. One option table for the game and the launcher

`src/settings/option_table.h` (header only) now holds every option: short
name, variable, section, label, help, default, choices, and where it shows
(`kMenu`: the game's PC Settings; `kGame`, `kExperimental`: the launcher's
tabs; neither: file only). `live_settings.cpp` builds its list from it
(the menu shows only `kMenu` entries, as before plus Skip Intro Videos);
the launcher includes the same header.

New short names (file and launcher): `vu1_lean`, `gs_thread`, `readback`,
`surface_mb`, `profile`, `vulkan_log`, `trace_mc`, `raw_stdout`,
`skip_intro`. `fps_log` and `profile` now treat `0` as off (they acted
when merely set).

## 3. The launcher's Settings tabs

- General: the install folder, channel, updates and folders, as before,
  in cards of about 190 units instead of the whole page.
- Game: the options of the game's PC Settings menu plus Skip Intro Videos,
  by section.
- Experimental: a warning, then Performance (Fast VU Math, renderer, lean
  VU1 bodies, GS thread, 60 FPS fallback, presenter, presentation,
  readback, render target memory, the anti-flicker blend) and Diagnostics
  (frame rate log, profiler into `logs/`, Vulkan messages, memory card
  trace, raw log).
- A change is written to `ben10_poe.ini` at once (`settings_page.cpp`): an
  option at its default has no line (picking the default again removes
  it), every other line of the file is kept, a variable's own name in the
  file (`BEN10_PROFILE = 1`) counts as the option's. Disabled while the
  game runs (its own menu saves over the file). The page reads the file
  again when it changes on disk.

Checked under Xvfb with xdotool: the tabs drawn from a test file (the
`BEN10_PROFILE = 1` line shown as Profiler on), Skip Intro on and
Widescreen off written in place.

## 4. Open

- Not run on Windows yet.
- The game's PC Settings Display section now has six rows; not looked at
  in the game.

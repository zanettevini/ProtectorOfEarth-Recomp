# Icons

The launcher's icon: a green planet with a ring on a dark rounded square,
in the launcher's colours; the game's: a flat version of it. Both are the
project's own drawings (no art from the game, no third-party art).

| File | What |
|---|---|
| `launcher-planet.svg` | the drawing (edit this one) |
| `launcher.ico` | the .exe's icon, 16 to 256 pixels (launcher/launcher.rc) |
| `launcher-128.rgba` | the window's icon, 128 x 128 raw RGBA, built into the launcher |
| `game-planet.svg` | the game's icon, flat (edit this one) |
| `game.ico` | the game's .exe icon, 16 to 256 pixels (src/ben10_poe.rc; SDL3 uses it for the window too) |

The `.ico` and `.rgba` files are made from the SVGs by
`tools/launcher_icon/make_icon.py` (rsvg-convert and Pillow); run it after
changing a drawing and commit the results with it.

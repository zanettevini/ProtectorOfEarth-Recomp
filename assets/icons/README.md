# Icons

The launcher's icon: a green planet with a ring on a dark rounded square,
in the launcher's colours. It is the project's own drawing (no art from the
game, no third-party art).

| File | What |
|---|---|
| `launcher-planet.svg` | the drawing (edit this one) |
| `launcher.ico` | the .exe's icon, 16 to 256 pixels (launcher/launcher.rc) |
| `launcher-128.rgba` | the window's icon, 128 x 128 raw RGBA, built into the launcher |

The last two are made from the SVG by `tools/launcher_icon/make_icon.py`
(rsvg-convert and Pillow); run it after changing the drawing and commit all
three.

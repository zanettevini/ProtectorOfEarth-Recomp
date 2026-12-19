#!/usr/bin/env python3
"""make_icon.py: the launcher's and the game's icon files from their drawings.

Both icons are the project's own drawings: the launcher's, a green planet
with a ring on a dark rounded square (assets/icons/launcher-planet.svg),
and the game's, a flat version of it (assets/icons/game-planet.svg). This
script turns them into the files the programs are built with, all kept in
the repository so that a build needs no SVG renderer:

  assets/icons/launcher.ico   the .exe's icon (launcher/launcher.rc): one
                              PNG image per size Windows asks for
                              (16 to 256 pixels), each drawn from the SVG at
                              that size, not scaled down from a big one
  assets/icons/game.ico       the game's .exe icon (src/ben10_poe.rc), the same
                              sizes, from game-planet.svg
  assets/icons/launcher-128.rgba
                              the window's icon (SDL_SetWindowIcon), 128 x
                              128 pixels, raw RGBA, built into the launcher
                              by launcher/cmake/embed_files.cmake

Needs rsvg-convert (librsvg) and Pillow. Run it after changing the SVG:
    python3 tools/launcher_icon/make_icon.py
"""

import io
import pathlib
import struct
import subprocess
import sys

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]
SVG = ROOT / "assets" / "icons" / "launcher-planet.svg"
ICO = ROOT / "assets" / "icons" / "launcher.ico"
GAME_SVG = ROOT / "assets" / "icons" / "game-planet.svg"
GAME_ICO = ROOT / "assets" / "icons" / "game.ico"
RGBA = ROOT / "assets" / "icons" / "launcher-128.rgba"
# The sizes Windows uses for an .exe: lists and the taskbar (16-48 at 100 to
# 200% scale), and the large views (64, 256).
SIZES = [16, 20, 24, 32, 40, 48, 64, 256]


def render(size: int, svg: pathlib.Path = SVG) -> bytes:
    """An SVG as a PNG of size x size pixels."""
    return subprocess.run(
        ["rsvg-convert", "-w", str(size), "-h", str(size), str(svg)],
        check=True,
        capture_output=True,
    ).stdout


def write_ico(pngs: dict, ico: pathlib.Path = ICO) -> None:
    """An .ico of PNG images (Windows Vista and later read PNG entries)."""
    header = struct.pack("<HHH", 0, 1, len(pngs))  # reserved, type 1 = icon, count
    directory = b""
    data = b""
    offset = 6 + 16 * len(pngs)
    for size, png in pngs.items():
        side = 0 if size >= 256 else size  # 0 means 256
        directory += struct.pack("<BBBBHHII", side, side, 0, 0, 1, 32, len(png), offset + len(data))
        data += png
    ico.write_bytes(header + directory + data)


def main() -> int:
    pngs = {size: render(size) for size in SIZES}
    write_ico(pngs)
    write_ico({size: render(size, GAME_SVG) for size in SIZES}, GAME_ICO)
    window = Image.open(io.BytesIO(render(128))).convert("RGBA")
    RGBA.write_bytes(window.tobytes())
    print(f"{ICO.relative_to(ROOT)}: {len(SIZES)} sizes, {ICO.stat().st_size} bytes")
    print(f"{GAME_ICO.relative_to(ROOT)}: {len(SIZES)} sizes, {GAME_ICO.stat().st_size} bytes")
    print(f"{RGBA.relative_to(ROOT)}: 128 x 128 RGBA, {RGBA.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())

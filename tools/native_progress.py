#!/usr/bin/env python3
"""native_progress.py: the README's "Going native" board and milestones.

WHAT IT MEASURES
    The game's code (the EE, the main CPU) is translated to C++ before it
    runs: that part is native by construction. What still pretends to be a
    PS2 is the rest of the console around it: the IOP and its modules, the
    vector units (VU), the graphics chip (GS), sound, controllers, memory
    card. Going native = the port answering each piece with its own PC code,
    without emulating the hardware.

    Each PIECE has items. An item counts as DONE only when the port's own
    code answers it (status "native"). The other statuses:
        "emulated"      PS2Recomp imitates the hardware (generic, in C++)
        "interpreted"   runs on an interpreter (temporary debt: see
                        docs/KNOWN_ISSUES.md T1/T2)
        "translated"    translated to C++ at build time, but still run on
                        the interpreter's state and helpers (decision D14:
                        counts once it no longer needs them)
        "stub"          only pretends to answer
        "to measure"    not known yet how the boot handles it
        "not used"      measured: the game never uses it; left out of the
                        count and named in the "Not counted" line

    NOT COUNTED: the EE kernel (42 syscalls such as CreateThread,
    WaitSema...). The runtime already translates them 1:1 to the PC
    (findings/12 s.3), like Mind over Recomp's "kernel basics".

    Change a status here ONLY with evidence (a finding, a test, a log), then
    run --readme to update the README.

USAGE
    python3 tools/native_progress.py            print the board
    python3 tools/native_progress.py --readme   rewrite the block between
        <!-- native-progress:begin --> and <!-- native-progress:end --> in README.md

Inspired by Mind over Recomp's tools/native_progress.py (GPL-3.0).
"""
import argparse
import sys
from pathlib import Path

# -----------------------------------------------------------------------------
# Milestones on the way to playing (in the style of BT2 Recomp)
# status: "done" | "in progress" | "pending"
# -----------------------------------------------------------------------------
MILESTONES = [
    ("Executable analysis", "done",
     "4,420 functions; the script API table (findings/09-12)"),
    ("Translation to C++", "done",
     "0 unsupported instructions (findings/13)"),
    ("Full build", "done",
     "the generated C++ + runtime compile and link on Linux (findings/14) and Windows, MSVC Release (findings/19 s.1)"),
    ("Per-instruction tests", "in progress",
     "111 instruction cases (106 pass, 5 disabled for documented differences) plus PS2Recomp's 457; translator bugs found and fixed: 4 (findings/14), then VF0 writes, 5 MMI permutes, the VU0 macro memory ops (findings/18 s.11-12), 128-bit HI/LO, FPU compares, VU0 DIV/SQRT/RSQRT (findings/14 s.8), PINTH/PINTEH (findings/25 s.9)"),
    ("Boot", "done",
     "loads the 8 IOP modules and its data, runs past 3,000 frames once the runtime's own data left the game's heap (findings/15 s.15)"),
    ("First frame", "done",
     "the memory card warning, drawn by the game under Xvfb, Linux (findings/15 s.16); not compared with PCSX2"),
    ("Main menu", "done",
     "memory card found (libmc bound), save created, title screen and main menu (findings/18)"),
    ("Playable levels", "done",
     "first the opening levels (findings/20 s.43), then busy ones and bosses, Mount Rushmore and the Oil Derrick among them (findings/61, 64); movies, sound and saves work (findings/23-26, 78)"),
    ("60 fps", "done",
     "levels at 60 without falling back to 30, boss fights included, measured on Windows (findings/74, 83); more frames than that are drawn between the game's own (Smooth Motion, findings/82)"),
    ("The whole game", "done",
     "played from start to end on Windows by the maintainer; not compared scene by scene with a PS2"),
    ("An install without compiling", "done",
     "Windows releases bring the finished program (0.1.3, findings/84)"),
]

# -----------------------------------------------------------------------------
# The PS2 pieces: (title, what it becomes, [(item, status)])
# -----------------------------------------------------------------------------
PIECES = [
    ("IOP modules",
     "port services answering each request (RPC) of the game, without running the IRX",
     [("SIO2MAN (controller and memory card bus): no longer loaded, its users (PADMAN, MCMAN, MTAPMAN) are gone (findings/40 s.7)", "native"),
      ("MTAPMAN (multitap): no longer loaded, the port answers every slot (findings/40 s.7)", "native"),
      ("PADMAN (controllers): libpad is the port's own (src/iop/pad_native.cpp); PADMAN.IRX no longer loaded (findings/40)", "native"),
      ("MCMAN (memory card): the card library is the port's own (src/saves, findings/78); MCMAN.IRX no longer loaded (findings/40)", "native"),
      ("MCSERV (memory card, server): the same library answers for it (src/saves, findings/78); MCSERV.IRX no longer loaded (findings/40)", "native"),
      ("LIBSD (sound chip): native functions on the port's SPU2 (src/iop/libsd_native.cpp, findings/23); LIBSD.IRX no longer loaded (findings/40)", "native"),
      ("CDARB: the EE's disc reads and its init (src/iop/cdarb_native.cpp); CDARB.IRX no longer loaded (findings/40)", "native"),
      ("CDARB: ALASD's audio streams, now read by the native ALASD itself (findings/26)", "native"),
      ("ALASD (audio driver, engine's own): src/iop/alasd_native.cpp, same libsd calls as the interpreted module; ALASD.IRX no longer loaded (findings/26)", "native"),
      ("the Bink movie player's sound module (RAD_IOP_SIDE, embedded in the ELF, loaded for each movie): src/iop/bink_snd_native.cpp, its IRX no longer run (findings/48)", "native")]),
    ("VU microprograms",
     "C++ translated at build time from the .DVP.ovlytab table (findings/11), run on the port's own VU model, src/vu/core (findings/21 s.35)",
     [("program A", "native"), ("program B", "native"),
      ("program C", "native"), ("program D (VU1)", "native"),
      ("program E", "native"), ("program F (VU1, the first level's 3D, findings/20)", "native"),
      ("program G", "native"), ("program H (VU1)", "native"),
      ("program I (VU1)", "native")]),
    ("Graphics (GS)",
     "Vulkan renderers: the port's own native renderer (any resolution, decision D19, findings/34) or paraLLEl-GS (LGPL, Arntzen Software, decision D4); the window on SDL3 with a Vulkan swapchain (findings/38)",
     [("video output (mode, framebuffer on screen): the CRT circuits drawn on the GPU and shown through the window's Vulkan swapchain (findings/34, 37, 38)", "native"),
      ("GIF packets to drawing: Vulkan triangles in the native renderer (findings/34) or paraLLEl-GS (findings/31); the CPU GS only without Vulkan", "native"),
      ("textures and palettes: the native renderer or paraLLEl-GS (findings/31, 34)", "native"),
      ("blending, depth, scissor: the native renderer or paraLLEl-GS (findings/31, 34)", "native")]),
    ("Sound",
     "each audio frame straight to the PC's output",
     [("SPU2 sound RAM (src/audio/spu2_memory.cpp)", "native"),
      ("mixing, reverb, PCM input and output: the port's SPU2 model, src/audio/spu2 (findings/23-25)", "native")]),
    ("Controllers",
     "SDL3: keyboard and any gamepad, up to four players, vibration",
     [("controller reads: the port's players (src/input/players.cpp) on SDL3 (findings/38, 40)", "native"),
      ("vibration: the game's motors on the gamepad's rumble (src/overrides/vibration.cpp, findings/39)", "native")]),
    ("Saves",
     "save files on the PC, no memory card",
     [("memory card: the port's own library, each save written whole or not at all (src/saves/memory_card_native.cpp, findings/78)", "native")]),
    ("Videos",
     "the PC's video decoder (if the game has MPEG videos)",
     [("IPU / MPEG: the movies are Bink, decoded by the game's own code; no IPU register is touched while they play (findings/25 s.10)", "not used")]),
]

NOT_COUNTED = "42 EE kernel syscalls (threads, semaphores, interrupts), already translated 1:1 by the runtime"

BEGIN = "<!-- native-progress:begin -->"
END = "<!-- native-progress:end -->"
ICON = {"done": "✅", "in progress": "🔧", "pending": "⏳"}


def bar(done, total, width=10):
    filled = round(width * done / total) if total else 0
    return "▰" * filled + "▱" * (width - filled)


def render():
    lines = [BEGIN,
             "<!-- Written by tools/native_progress.py --readme: edit the tool, not this block. -->",
             "",
             "| Milestone | | Status |",
             "|---|---|---|"]
    for name, status, note in MILESTONES:
        lines.append(f"| {name} | {ICON[status]} | {note} |")

    total = sum(1 for _, _, items in PIECES for _, st in items if st != "not used")
    done = sum(1 for _, _, items in PIECES for _, st in items if st == "native")
    pct = round(100 * done / total) if total else 0
    lines += ["",
              f"**PS2 pieces replaced by the port's own code: {done} of {total} ({pct}%)** `{bar(done, total)}`",
              "",
              "| PS2 piece | Replaced | Becomes |",
              "|---|---|---|"]
    unused = []
    for title, becomes, items in PIECES:
        counted = [st for _, st in items if st != "not used"]
        unused += [name.split(":")[0] for name, st in items if st == "not used"]
        if not counted:
            continue
        d = sum(1 for st in counted if st == "native")
        lines.append(f"| {title} | `{bar(d, len(counted))}` {d} / {len(counted)} | {becomes} |")
    not_counted = NOT_COUNTED
    if unused:
        not_counted += "; not used by the game (measured): " + ", ".join(unused)
    lines += ["",
              f"Not counted: {not_counted}.",
              END]
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description="README progress board")
    ap.add_argument("--readme", action="store_true", help="rewrite the block in README.md")
    a = ap.parse_args()
    block = render()
    if not a.readme:
        print(block)
        print()
        for title, _, items in PIECES:
            print(title)
            for name, st in items:
                print(f"    [{st}] {name}")
        return 0
    readme = Path(__file__).resolve().parent.parent / "README.md"
    text = readme.read_text(encoding="utf-8")
    if BEGIN not in text or END not in text:
        print("README.md has no native-progress markers", file=sys.stderr)
        return 1
    head, rest = text.split(BEGIN, 1)
    _, tail = rest.split(END, 1)
    readme.write_text(head + block + tail, encoding="utf-8")
    print("README.md updated")
    return 0


if __name__ == "__main__":
    sys.exit(main())

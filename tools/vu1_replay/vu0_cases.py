#!/usr/bin/env python3
"""vu0_cases.py: makes VU0 workloads for vu1_replay --vu0 from the game's own
VU0 programs and random registers.

Captures of VU0 calls need the game running (capture_vu0.gdb). These cases
only need its ELF: each short program in the overlay table (the long ones are
VU1's, and do not run the same translated on VU0's 4 KB: findings/70) is started at several addresses with random registers and data. Many of
the starts are not ones the game uses, which is the point: long runs, runs
that hit the cycle limit, and programs one after another on the same unit.

Usage:
  python3 tools/vu1_replay/vu0_cases.py game/SLUS_216.61 user/vu0_cases [count]
  out/build/linux-rel/ben10_vu1_replay user/vu0_cases --vu0 --sum
  out/build/linux-rel/ben10_vu1_replay user/vu0_cases --vu0 --sum --native
  out/build/linux-rel/ben10_vu1_replay user/vu0_cases --vu0 --native --direct
  Compare with BEN10_VU_FAST_MATH=0.

The output holds the game's programs: it stays in user/, never in git.
"""
import os
import random
import struct
import sys

STATE_SIZE = 664  # sizeof(VU1State): vf, vi, acc, q p i r, pc mac clip status, cycles, bits, top, itop, branch
CODE = 4096


def sections(elf):
    shoff, = struct.unpack_from("<I", elf, 32)
    size, count, names = struct.unpack_from("<HHH", elf, 46)
    rows = [struct.unpack_from("<10I", elf, shoff + i * size) for i in range(count)]
    base = rows[names][4]
    return {elf[base + r[0]:elf.index(b"\0", base + r[0])].decode(): r for r in rows}


def images(elf):
    secs = sections(elf)
    tab, text = secs[".DVP.ovlytab"], secs[".vutext"]
    entries = [struct.unpack_from("<II", elf, tab[4] + o + 4) for o in range(0, tab[5] - 11, 12)]
    starts = sorted({lma for lma, _ in entries} | {text[3] + text[5]})
    image, last = bytearray(CODE), None
    for lma, vma in sorted(entries):
        size = min(2048, starts[starts.index(lma) + 1] - lma)
        if last is not None and vma != last:  # another program
            yield bytes(image)
            image = bytearray(CODE)
        if vma + size <= CODE:
            at = text[4] + lma - text[3]
            image[vma:vma + size] = elf[at:at + size]
        last = vma + size
    yield bytes(image)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "rb") as f:
        elf = f.read()
    out, count = sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 900
    os.makedirs(out, exist_ok=True)
    programs = sorted({i for i in images(elf) if any(i) and not any(i[2048:])})
    rnd = random.Random(70)

    def number():
        kind = rnd.random()
        if kind < 0.05:
            return 0.0
        if kind < 0.1:
            return rnd.choice((1.0, -1.0))
        return rnd.uniform(-1, 1) * 10 ** rnd.uniform(-3, 4)

    for n in range(count):
        code = programs[rnd.randrange(len(programs))]
        used = max(i for i in range(0, CODE, 8) if any(code[i:i + 8])) // 8 + 1
        start = rnd.choice((0, 0x38, 0x140, 8 * rnd.randrange(used))) % (8 * used)
        state = struct.pack("<128f", *([0, 0, 0, 1.0] + [number() for _ in range(124)]))
        state += struct.pack("<16i", 0, *[rnd.choice((0, 1, 4, rnd.randrange(256), rnd.randrange(-32768, 32768)))
                                          for _ in range(15)])
        state += struct.pack("<4f", *[number() for _ in range(4)])
        state += struct.pack("<3f", number(), 0.0, number()) + struct.pack("<I", 0x3F800000 | rnd.getrandbits(23))
        # (the lean bodies need the sticky Z and S bits, which the game's
        # status always has: set in three of four)
        status = rnd.getrandbits(12) | (0xC0 if rnd.random() < 0.75 else 0)
        state += struct.pack("<4I", 0, rnd.getrandbits(16), rnd.getrandbits(24), status)
        state = state.ljust(STATE_SIZE, b"\0")
        data = struct.pack("<1024f", *[number() for _ in range(1024)])
        for name, body in (("code", code), ("data", data), ("state", state), ("args", struct.pack("<II", start, rnd.randrange(256)))):
            with open(os.path.join(out, "%03d_%s.bin" % (n, name)), "wb") as f:
                f.write(body)
    print("%d workloads from %d programs in %s" % (count, len(programs), out))


main()

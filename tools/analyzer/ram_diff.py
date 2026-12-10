#!/usr/bin/env python3
"""ram_diff.py: find EE RAM words that tell two game states apart.

Takes EE RAM copies made with BEN10_RAM_DUMP (src/diagnostics/ram_dump.cpp)
in two groups, state A and state B, and lists the 32-bit words that hold
one value in every copy of A and a different value, the same in every
copy of B. With several copies per group, words that merely keep changing
(timers, animation) drop out; what remains is state such as a "paused"
flag or the index of the open menu.

    python tools/analyzer/ram_diff.py --a ram_1.bin ram_2.bin ram_6.bin \
        --b ram_3.bin ram_4.bin [--size 1] [--limit 200]

--size picks the width of the compared values (1, 2 or 4 bytes; default
4). Addresses are printed as EE addresses (0x00xxxxxx). The dumps are the
game's memory: never commit them.
"""

import argparse
import sys

import numpy as np


def load(path, dtype):
    data = np.fromfile(path, dtype=np.uint8)
    usable = len(data) - len(data) % np.dtype(dtype).itemsize
    return data[:usable].view(dtype)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--a", nargs="+", required=True, help="copies made in state A")
    parser.add_argument("--b", nargs="+", required=True, help="copies made in state B")
    parser.add_argument("--size", type=int, choices=(1, 2, 4), default=4)
    parser.add_argument("--limit", type=int, default=200, help="most lines to print")
    parser.add_argument("--start", type=lambda v: int(v, 0), default=0x00100000,
                        help="lowest EE address to look at (default 0x100000, above the kernel)")
    args = parser.parse_args()

    dtype = {1: np.uint8, 2: np.uint16, 4: np.uint32}[args.size]
    groups = [[load(p, dtype) for p in names] for names in (args.a, args.b)]
    a0, b0 = groups[0][0], groups[1][0]
    mask = np.ones(len(a0), dtype=bool)
    for copy in groups[0][1:]:
        mask &= copy == a0
    for copy in groups[1][1:]:
        mask &= copy == b0
    mask &= a0 != b0
    mask[: args.start // args.size] = False

    hits = np.nonzero(mask)[0]
    print(f"{len(hits)} values tell the states apart")
    width = args.size * 2
    for index in hits[: args.limit]:
        address = int(index) * args.size
        print(f"0x{address:08X}  A=0x{int(a0[index]):0{width}X}  B=0x{int(b0[index]):0{width}X}")
    if len(hits) > args.limit:
        print(f"... {len(hits) - args.limit} more (raise --limit)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

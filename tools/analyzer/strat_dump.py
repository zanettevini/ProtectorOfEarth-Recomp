#!/usr/bin/env python3
"""strat_dump.py: list the game's script ("strat") bytecode from an EE RAM copy.

The game's objects run bytecode (findings/42): one 32-bit word per
instruction, opcode in the top byte, three operand bytes below (c, b, a
from high to low), some instructions followed by an extra word. This tool
prints a range of a RAM copy (BEN10_RAM_DUMP, src/diagnostics/ram_dump.cpp)
word by word with:

  - the opcode and operand bytes, and the name findings/42 gives the
    opcodes understood so far;
  - for words that are addresses of the script API (the ass_* functions):
    the function's name, read from the game's own table in the ELF
    (0x002225B0, findings/12 s.4);
  - for words that point to a GameText (10 languages x {text, pad}): the
    text of language 0 (the key, e.g. "Panel-Options-2") and 1;
  - floats that look like floats.

    python tools/analyzer/strat_dump.py --elf game/SLUS_216.61 \\
        --ram ram_3.bin --from 0x87EF00 --to 0x87F2C0

    python tools/analyzer/strat_dump.py --elf game/SLUS_216.61 \\
        --ram ram_3.bin --calls --from 0x87C000 --to 0x880000

--calls prints only the native calls (opcodes 0x80/0x81/0x93 followed by a
function address). The output shows the game's script data: it stays on
your machine (AGENTS.md s.2).
"""

import argparse
import struct
import sys

API_TABLE = 0x002225B0
API_COUNT = 1586

# Opcodes understood so far (findings/42 s.3). Operand names: c, b, a are
# the bytes from bit 16, 8 and 0; "slot n" is the object's variable n.
OPCODES = {
    0x32: "set slot c = int a (byte)",
    0x5A: "set slot c = next word",
    0x78: "jump (relative, words)",
    0x7E: "call subroutine (next word: byte offset)",
    0x80: "native call, no result (next word: ass_*)",
    0x81: "native call, result in slot c (next word: ass_*)",
    0x93: "native call ass_Remove",
}


class Elf:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        phoff = struct.unpack_from("<I", self.data, 0x1C)[0]
        phnum = struct.unpack_from("<H", self.data, 0x2C)[0]
        self.segments = []
        for i in range(phnum):
            kind, offset, vaddr, _, filesz, memsz = struct.unpack_from("<IIIIII", self.data, phoff + i * 32)
            if kind == 1:
                self.segments.append((vaddr, offset, filesz, memsz))

    def read(self, address, size):
        for vaddr, offset, filesz, memsz in self.segments:
            if vaddr <= address < vaddr + memsz:
                start = address - vaddr
                if start + size <= filesz:
                    return self.data[offset + start: offset + start + size]
        return b"\0" * size

    def api_names(self):
        names = {}
        for i in range(API_COUNT):
            name_ptr, function = struct.unpack("<II", self.read(API_TABLE + 8 * i, 8))
            names[function] = self.read(name_ptr, 64).split(b"\0")[0].decode("latin1")
        return names


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--elf", required=True, help="the game's executable (SLUS_216.61)")
    parser.add_argument("--ram", required=True, help="an EE RAM copy (32 MB)")
    parser.add_argument("--from", dest="start", type=lambda v: int(v, 0), required=True)
    parser.add_argument("--to", dest="end", type=lambda v: int(v, 0), required=True)
    parser.add_argument("--calls", action="store_true", help="only the native calls")
    args = parser.parse_args()

    names = Elf(args.elf).api_names()
    ram = open(args.ram, "rb").read()

    def word(address):
        return struct.unpack_from("<I", ram, address)[0] if 0 <= address <= len(ram) - 4 else 0

    def text(address, limit=60):
        if not 0x00100000 <= address < len(ram):
            return None
        end = ram.find(b"\0", address, address + limit)
        raw = ram[address:end]
        if end <= address + 1 or not all(32 <= c < 127 for c in raw):
            return None
        return raw.decode("latin1")

    def game_text(address):
        # A GameText: language 0 (the key) at +0, language 1 at +8.
        if not 0x00100000 <= address < len(ram) - 0x50:
            return None
        key = text(word(address))
        if key is None:
            return None
        english = text(word(address + 8)) or ""
        return f'{key} = "{english}"'

    for address in range(args.start & ~3, args.end, 4):
        value = word(address)
        if args.calls:
            if value in names and (word(address - 4) >> 24) in (0x80, 0x81, 0x93):
                previous = word(address - 4)
                print(f"{address - 4:08X}  op {previous >> 24:02X} c={(previous >> 16) & 255:02X}  {names[value]}")
            continue
        note = ""
        if value in names:
            note = names[value]
        elif (label := game_text(value)) is not None:
            note = "GameText " + label
        elif (string := text(value)) is not None:
            note = f'string "{string}"'
        else:
            as_float = struct.unpack("<f", struct.pack("<I", value))[0]
            if 1e-3 < abs(as_float) < 1e5:
                note = f"float {as_float:g}"
        op = value >> 24
        meaning = OPCODES.get(op, "")
        print(f"{address:08X}  {value:08X}  op {op:02X} c={(value >> 16) & 255:02X} b={(value >> 8) & 255:02X} "
              f"a={value & 255:02X}  {note or meaning}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""vu_core_import.py: one-time import of PS2Recomp's VU model into the port.

D17 step 8 (findings/21 s.35): the translated VU programs run on the port's
own VU model (src/vu/core/), not on PS2Recomp's VU1Interpreter. This script
made that model from PS2Recomp's VU sources as patched by
patches/ps2recomp/0001-0074 (GPL-3.0, like this project; see CREDITS.md):
the same algorithms, renamed into namespace ben10::vu (class Core, struct
Native, macros BEN10_VU_*), with VU1State (the registers the rest of the
runtime reads and writes) still PS2Recomp's struct.

It is kept for the record: after the import, src/vu/core/ is the port's
code and is changed there. Running it again overwrites src/vu/core/.

Usage: python3 tools/vu_core_import/vu_core_import.py
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RT = os.path.join(ROOT, 'thirdparty', 'PS2Recomp', 'ps2xRuntime')
OUT = os.path.join(ROOT, 'src', 'vu', 'core')

HEADER = """// Imported from PS2Recomp ({src}, as patched by
// patches/ps2recomp/0001-0074) by tools/vu_core_import (findings/21 s.35):
// the port's own VU model, GPL-3.0. Changed here from now on.
"""


def rename(s):
    s = s.replace('#include "runtime/ps2_vu1_fmac_inl.h"', '#include "vu/core/vu_core_fmac_inl.h"')
    s = s.replace('#include "runtime/ps2_vu1_upper_inl.h"', '#include "vu/core/vu_core_upper_inl.h"')
    s = s.replace('#include "runtime/ps2_vu1_lower_inl.h"', '#include "vu/core/vu_core_lower_inl.h"')
    s = s.replace('#include "ps2_vu1_detail.h"', '#include "vu/core/vu_core_detail.h"')
    s = re.sub(r'\bPS2_VU_', 'BEN10_VU_', s)
    s = re.sub(r'\bVU1NativeLowerAccess\b', 'NativeLower', s)
    s = re.sub(r'\bVU1NativeAccess\b', 'Native', s)
    s = re.sub(r'\bVU1Interpreter\b', 'Core', s)
    s = s.replace('runtime/ps2_vu1_lower_inl.h', 'vu/core/vu_core_lower_inl.h')
    s = s.replace('runtime/ps2_vu1_upper_inl.h', 'vu/core/vu_core_upper_inl.h')
    s = s.replace('runtime/ps2_vu1_fmac_inl.h', 'vu/core/vu_core_fmac_inl.h')
    s = s.replace('runtime/ps2_vu1.h', 'vu/core/vu_core.h')
    return s


def split_includes(s):
    """(leading part up to and including the last top-of-file #include/#define
    guard lines, rest)."""
    lines = s.split('\n')
    last = 0
    for i, l in enumerate(lines):
        t = l.strip()
        if t.startswith('#include') or t.startswith('#ifndef BEN10') or t.startswith('#define BEN10_VU_CORE') \
                or t.startswith('#pragma once'):
            last = i
        elif t and not t.startswith('//') and not t.startswith('#'):
            break
    return '\n'.join(lines[:last + 1]), '\n'.join(lines[last + 1:])


def wrap(body_before_endif, endif):
    return '\nnamespace ben10::vu\n{\n' + body_before_endif + '\n} // namespace ben10::vu\n' + endif


def write(name, text):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, name), 'w', newline='\n') as f:
        f.write(text)


def header_file(src_rel, dst, guard_old, guard_new, extra_includes=''):
    s = open(os.path.join(RT, src_rel)).read()
    s = rename(s)
    s = s.replace('#ifndef ' + guard_old, '#ifndef ' + guard_new).replace('#define ' + guard_old, '#define ' + guard_new)
    assert s.rstrip().endswith('#endif'), dst
    body = s.rstrip()[:-len('#endif')]
    head, rest = split_includes(body)
    text = HEADER.format(src=src_rel) + head + extra_includes + wrap(rest, '#endif\n')
    write(dst, text)


def main():
    # vu_core.h: VU1State stays PS2Recomp's (the runtime's registers); the
    # inline headers it includes in the middle are included outside the
    # namespace (each wraps itself).
    s = open(os.path.join(RT, 'include/runtime/ps2_vu1.h')).read()
    s = rename(s)
    s = s.replace('#ifndef PS2_VU1_H', '#ifndef BEN10_VU_CORE_H').replace('#define PS2_VU1_H', '#define BEN10_VU_CORE_H')
    # drop the VU1State definition (taken from runtime/ps2_vu1.h)
    s = re.sub(r'struct VU1State\n\{.*?\n\};\n', '', s, count=1, flags=re.S)
    # GS and PS2Memory are the runtime's (global) classes: declared by
    # runtime/ps2_vu1.h, not again inside the namespace.
    s = s.replace('class GS;\nclass PS2Memory;\nstruct Native;\n',
                  '#include "runtime/ps2_vu1.h" // VU1State, GS, PS2Memory\n')
    assert s.rstrip().endswith('#endif')
    body = s.rstrip()[:-len('#endif')]
    inc = '#include "vu/core/vu_core_fmac_inl.h"\n#include "vu/core/vu_core_upper_inl.h"\n'
    assert inc in body
    before, after = body.split(inc)
    head, rest = split_includes(before)
    text = (HEADER.format(src='include/runtime/ps2_vu1.h') + head + '\nnamespace ben10::vu\n{\nstruct Native;\n' + rest +
            '\n} // namespace ben10::vu\n\n' + inc + '\nnamespace ben10::vu\n{\n' + after + '\n} // namespace ben10::vu\n#endif\n')
    # macros defined in the moved part must stay outside the namespace: they are
    # preprocessor-only, so the namespace does not matter for them.
    write('vu_core.h', text)

    header_file('include/runtime/ps2_vu1_fmac_inl.h', 'vu_core_fmac_inl.h', 'PS2_RUNTIME_VU1_FMAC_INL_H', 'BEN10_VU_CORE_FMAC_INL_H')
    header_file('include/runtime/ps2_vu1_upper_inl.h', 'vu_core_upper_inl.h', 'PS2_RUNTIME_VU1_UPPER_INL_H', 'BEN10_VU_CORE_UPPER_INL_H')
    header_file('include/runtime/ps2_vu1_lower_inl.h', 'vu_core_lower_inl.h', 'PS2_RUNTIME_VU1_LOWER_INL_H', 'BEN10_VU_CORE_LOWER_INL_H')

    d = open(os.path.join(RT, 'src/lib/vu/ps2_vu1_detail.h')).read()
    d = d.replace('PS2_VU1_DETAIL_H', 'BEN10_VU_CORE_DETAIL_H')
    write('vu_core_detail.h', HEADER.format(src='src/lib/vu/ps2_vu1_detail.h') + rename(d))

    # vu_core.cpp: the core, plus the two out-of-line executors
    parts = []
    for rel in ('src/lib/vu/ps2_vu1_core.cpp', 'src/lib/vu/ps2_vu1_upper.cpp', 'src/lib/vu/ps2_vu1_lower.cpp'):
        c = rename(open(os.path.join(RT, rel)).read())
        head, rest = split_includes(c)
        parts.append((rel, head, rest))
    heads = []
    for _, h, _ in parts:
        for l in h.split('\n'):
            if l.strip().startswith('#include') and l not in heads:
                heads.append(l)
    text = HEADER.format(src='src/lib/vu/ps2_vu1_core.cpp, ps2_vu1_upper.cpp, ps2_vu1_lower.cpp') + '\n'.join(heads) + '\n'
    for rel, _, rest in parts:
        text += '\n// ---- from ' + rel + '\nnamespace ben10::vu\n{\n' + rest + '\n} // namespace ben10::vu\n'
    write('vu_core.cpp', text)
    print('written', OUT)


if __name__ == '__main__':
    sys.exit(main())

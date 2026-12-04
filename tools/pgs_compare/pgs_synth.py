#!/usr/bin/env python3
# pgs_synth.py: writes a synthetic GS input recording for tools/pgs_compare (findings/30).
#
# A recording (format in src/gs/pgs_view.h) normally comes from the game
# (BEN10_GS_GPU=record). This script writes one with a single kind of
# primitive, so the CPU GS and paraLLEl-GS can be compared on one rule at a
# time: random triangles over a black 640x448 PSMCT32 frame (FBP 0), then
# one VBlank that displays it. No game data.
#
#   python3 tools/pgs_compare/pgs_synth.py OUT SCENE [SEED] [COUNT]
#   ben10_pgs_compare OUT --every 1 [--dump DIR]
#
# Scenes: flat, gouraud, blend ((Cs - Cd) As + Cd), fog (XYZF2, random
# FOGCOL), texfst (UV), texstq (S, T, Q), texbilfst and texbil (the same
# with bilinear filtering): the textured scenes upload a 256x256 PSMCT32
# texture at block 5120 (after the frame buffer) and modulate it with the
# Gouraud colour, repeat.
import random, struct, sys

if len(sys.argv) < 3:
    sys.exit("usage: pgs_synth.py OUT SCENE [SEED] [COUNT]")

out = sys.argv[1]
scene = sys.argv[2] if len(sys.argv) > 2 else "gouraud"
seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
count = int(sys.argv[4]) if len(sys.argv) > 4 else 200
rng = random.Random(seed)

f = open(out, "wb")
f.write(b"B10GSRC1")

def gif(payload_qwords, flg=0, nreg=1, regs=0xE, nloop=None):
    if nloop is None:
        nloop = len(payload_qwords)
    tag_lo = nloop | (1 << 15) | (flg << 58) | (nreg << 60)
    tag_hi = regs
    data = struct.pack("<QQ", tag_lo, tag_hi)
    for lo, hi in payload_qwords:
        data += struct.pack("<QQ", lo & 0xFFFFFFFFFFFFFFFF, hi & 0xFFFFFFFFFFFFFFFF)
    f.write(struct.pack("<BI", 1, len(data)))
    f.write(data)

def ad(pairs):
    gif([(v, r) for r, v in pairs])

def image(qwords):
    # IMAGE mode: NLOOP = number of quadwords
    tag_lo = len(qwords) | (1 << 15) | (2 << 58)
    data = struct.pack("<QQ", tag_lo, 0)
    for lo, hi in qwords:
        data += struct.pack("<QQ", lo, hi)
    f.write(struct.pack("<BI", 1, len(data)))
    f.write(data)

vb = [0]
def vblank():
    vb[0] += 1
    regs = [0] * 15
    regs[0] = 0x8001          # PMODE: EN1
    regs[1] = 0x740804504     # SMODE1 NTSC
    regs[2] = 0               # SMODE2 progressive
    regs[7] = 0 | (10 << 9) | (0 << 15)           # DISPFB1: FBP 0, FBW 10, PSMCT32
    regs[8] = (636) | (50 << 12) | (3 << 23) | (2559 << 32) | (447 << 44)
    f.write(struct.pack("<BQI", 2, vb[0], 0))
    f.write(struct.pack("<15Q", *regs))
    f.write(b"\x00")  # no game memory in a synthetic recording

XY = lambda x16, y16, z=0: (x16 & 0xFFFF) | ((y16 & 0xFFFF) << 16) | (z << 32)
ONE = 0x3F800000

def setup(psm=0):
    ad([(0x4C, 0 | (10 << 16) | (psm << 24)),        # FRAME_1
        (0x4E, (300) | (0 << 24) | (1 << 32)),          # ZBUF_1, ZMSK
        (0x40, 0 | (639 << 16) | (0 << 32) | (447 << 48)),  # SCISSOR_1
        (0x18, 0),                                        # XYOFFSET_1
        (0x47, 0x30000),                                  # TEST_1: Z always
        (0x1A, 1),                                        # PRMODECONT
        (0x46, 1),                                        # COLCLAMP
        (0x45, 0),                                        # DTHE
        (0x42, 0)])                                       # ALPHA_1
    # clear: black sprite
    ad([(0x00, 6), (0x01, 0 | (ONE << 32)), (0x05, XY(0, 0)), (0x05, XY(640 << 4, 448 << 4))])

def texture(tbp=5120, tbw=4, w=256, h=256):
    # upload a random-ish CT32 texture w x h
    ad([(0x50, (tbp << 32) | (tbw << 48) | (0 << 56)),   # BITBLTBUF: DBP, DBW, DPSM CT32
        (0x51, 0), (0x52, w | (h << 32)), (0x53, 0)])
    qw = []
    px = []
    for y in range(h):
        for x in range(w):
            r = (x * 7 + y * 3 + rng.randrange(40)) & 0xFF
            g = (x ^ y) & 0xFF
            b = (y * 5 + rng.randrange(30)) & 0xFF
            px.append(r | (g << 8) | (b << 16) | (0x80 << 24))
    for i in range(0, len(px), 4):
        qw.append((px[i] | (px[i + 1] << 32), px[i + 2] | (px[i + 3] << 32)))
    for i in range(0, len(qw), 8000):
        image(qw[i:i + 8000])
    ad([(0x3F, 0)])

def rnd_xy():
    return rng.randrange(0, 640 * 16), rng.randrange(0, 448 * 16)

setup()
if scene in ("texstq", "texfst", "texbil", "texbilfst"):
    texture()
    ad([(0x06, 5120 | (4 << 14) | (0 << 20) | (8 << 26) | (8 << 30) | (1 << 34) | (0 << 35)),  # TEX0_1: TBP 5120, TBW 4, CT32, 256x256, TCC 1, TFX modulate
        (0x14, (1 << 5) | (1 << 6) if scene.startswith("texbil") else 0),  # TEX1_1: MMAG/MMIN linear for texbil*, else nearest
        (0x08, 0)])           # CLAMP_1: repeat

for n in range(count):
    x0, y0 = rnd_xy(); x1, y1 = rnd_xy(); x2, y2 = rnd_xy()
    # keep triangles moderate in size
    x1 = max(0, min(640 * 16 - 1, x0 + rng.randrange(-2400, 2400)))
    y1 = max(0, min(448 * 16 - 1, y0 + rng.randrange(-2400, 2400)))
    x2 = max(0, min(640 * 16 - 1, x0 + rng.randrange(-2400, 2400)))
    y2 = max(0, min(448 * 16 - 1, y0 + rng.randrange(-2400, 2400)))
    col = lambda: rng.randrange(256) | (rng.randrange(256) << 8) | (rng.randrange(256) << 16) | (0x80 << 24)
    if scene == "gouraud":
        prim = 3 | (1 << 3)
        ad([(0x00, prim),
            (0x01, col() | (ONE << 32)), (0x05, XY(x0, y0)),
            (0x01, col() | (ONE << 32)), (0x05, XY(x1, y1)),
            (0x01, col() | (ONE << 32)), (0x05, XY(x2, y2))])
    elif scene == "flat":
        prim = 3
        ad([(0x00, prim), (0x01, col() | (ONE << 32)), (0x05, XY(x0, y0)), (0x05, XY(x1, y1)), (0x05, XY(x2, y2))])
    elif scene in ("texfst", "texbilfst"):
        prim = 3 | (1 << 3) | (1 << 4) | (1 << 8)
        uv = lambda: rng.randrange(0, 256 * 16) | (rng.randrange(0, 256 * 16) << 16)
        ad([(0x00, prim),
            (0x01, col() | (ONE << 32)), (0x03, uv()), (0x05, XY(x0, y0)),
            (0x01, col() | (ONE << 32)), (0x03, uv()), (0x05, XY(x1, y1)),
            (0x01, col() | (ONE << 32)), (0x03, uv()), (0x05, XY(x2, y2))])
    elif scene in ("texstq", "texbil"):
        prim = 3 | (1 << 3) | (1 << 4)
        def stq():
            q = rng.uniform(0.5, 2.0)
            s = rng.uniform(0, 1) * q
            t = rng.uniform(0, 1) * q
            fs = struct.unpack("<I", struct.pack("<f", s))[0]
            ft = struct.unpack("<I", struct.pack("<f", t))[0]
            fq = struct.unpack("<I", struct.pack("<f", q))[0]
            return fs | (ft << 32), fq
        st0, q0 = stq(); st1, q1 = stq(); st2, q2 = stq()
        ad([(0x00, prim),
            (0x02, st0), (0x01, col() | (q0 << 32)), (0x05, XY(x0, y0)),
            (0x02, st1), (0x01, col() | (q1 << 32)), (0x05, XY(x1, y1)),
            (0x02, st2), (0x01, col() | (q2 << 32)), (0x05, XY(x2, y2))])
    elif scene == "fog":
        prim = 3 | (1 << 3) | (1 << 5)
        ad([(0x3D, rng.randrange(1 << 24))])
        fz = lambda: rng.randrange(256) << 56
        ad([(0x00, prim),
            (0x01, col() | (ONE << 32)), (0x04, XY(x0, y0) | fz()),
            (0x01, col() | (ONE << 32)), (0x04, XY(x1, y1) | fz()),
            (0x01, col() | (ONE << 32)), (0x04, XY(x2, y2) | fz())])
    elif scene == "blend":
        prim = 3 | (1 << 3) | (1 << 6)
        a = rng.randrange(0, 256)
        ad([(0x42, (0) | (1 << 2) | (0 << 4) | (1 << 6))])  # (Cs - Cd) * As + Cd
        c = lambda: rng.randrange(1 << 24) | (rng.randrange(256) << 24)
        ad([(0x00, prim),
            (0x01, c() | (ONE << 32)), (0x05, XY(x0, y0)),
            (0x01, c() | (ONE << 32)), (0x05, XY(x1, y1)),
            (0x01, c() | (ONE << 32)), (0x05, XY(x2, y2))])
vblank()
f.close()

# 28: The picture jumping one line: interlaced field mode on the host

## 1. What was seen

The maintainer, on Windows, since the first builds that showed the game:
the whole picture moves one pixel up and down many times a second, on
every screen.

## 2. How it was found

- A new diagnostic, `src/diagnostics/display_trace.cpp`:
  `BEN10_TRACE_DISPLAY=<first>:<last>` prints the display registers
  (PMODE, SMODE2, DISPFB1/2, DISPLAY1/2) and CSR.FIELD after the game's
  VBlank handler, for each VBlank in that range.
- On the boot screens (VBlanks 596-612) the game holds, at every VBlank:
  - SMODE2 = 0x1: interlaced (INT 1), FIELD mode (FFMD 0), so each field
    reads every other line of the frame buffer. The game's `GsSetCrt`
    call asks for frame mode (third argument 1); the value the game leaves
    in SMODE2 afterwards is 0x1.
  - PMODE = 0x8027: both read circuits on, merged with a fixed alpha of
    0x80 (MMOD 1, ALP 0x80): a 50/50 blend.
  - Both circuits read the same buffer (FBP 0, FBW 10, PSMCT16S, 640
    wide): circuit 2 from line 0 (DBY 0, DH 447), circuit 1 from line 1
    (DBY 1, DH 446). That is the usual PS2 anti-flicker filter: each
    output line is the average of two neighbouring frame-buffer lines.
  - CSR.FIELD alternates 0/1; the registers do not change with it.
- The runtime's presentation (`GSCpuBackend::PresentFromLocalMemory`)
  merged the two circuits correctly, then, for INT 1 and FFMD 0, kept only
  the current field's lines and doubled each (rows 0,0,2,2,... in one
  field, 1,1,3,3,... in the next). The game's frame buffers are full
  frames, so the picture moved one line between fields, 60 times a
  second. On a PS2 the CRT draws the two fields on alternate scanlines and
  the picture holds still.

## 3. What was changed

PS2Recomp patch 0089: in interlaced field mode the host shows the whole
frame buffer at every VBlank (a weave), as paraLLEl-GS does with
`force_progressive` (the mirror, findings/27, already used it).
Interlaced frame mode (FFMD 1) was already read whole. The anti-flicker
merge stays, as on the PS2 (D4: the original's look by default; removing
it is paraLLEl-GS's `anti_blur` option, for later behind a setting).

## 4. Result

- PS2Recomp's test of the old line doubling is replaced by one that checks
  each host row shows its own frame-buffer line in both fields;
  `ps2x_tests` 457/457.
- Linux: 12 captures of the window in a row on the legal screen are
  identical (no vertical shift between any two).
- Windows (maintainer, 2026-12-04): the picture no longer moves.

## 5. Open

- Games that draw only one field's lines per VBlank in field mode would
  show combing with a weave; this game draws full frames. A deinterlacing
  choice (weave, bob, blend) could become a setting.

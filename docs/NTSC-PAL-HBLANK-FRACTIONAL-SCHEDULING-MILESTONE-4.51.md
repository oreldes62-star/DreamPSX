# NTSC/PAL HBlank fractional scheduling validation milestone 4.51

## Scope

This milestone adds host regression coverage for the fractional conversion between
PS1 master-clock cycles and GPU clocks at the Timer 1 HBlank edge.

- PAL: 2169 master-clock cycles per line and 3406 GPU clocks; a 700-clock HBlank
  edge is observed on master cycle 446.
- NTSC: 2153 master-clock cycles per line and 3413 GPU clocks; the same edge is
  observed on master cycle 442.
- Both tests verify that the next scanline reproduces the edge at the same
  fractional position, without accumulating drift.

The PAL regression setup also corrects the GP1(06h) field order: horizontal
start occupies the low 12 bits and horizontal end occupies bits 12-23.

## Validation

The GitHub Actions host build completed successfully and all 48 CTest tests
passed, including the new NTSC test and the corrected PAL test.

## Limitations

These tests validate the host-side raster scheduler model. They do not yet
validate half-line/interlace timing, real Dreamcast video output, Flycast boot,
or game compatibility.

# Machine scheduler chunking-invariance milestone 4.52

## Scope

Added a host regression test that advances two identically initialized PS1
machines through the same 10,000 master-clock cycles using different call
boundaries:

- one machine receives a single 10,000-cycle advance;
- the other receives an irregular sequence of small and large slices.

Both machines run NTSC GPU timing with Timer 0 on the GPU dot clock, Timer 1
on HBlank, and Timer 2 on the system clock divided by eight.

The test compares all three timer counters and relevant retained scheduler
phases, including GPU scanline position, fractional GPU clock phase, dot-clock
divider phase, Timer 2 divider remainder, and SPU audio cadence remainder.

## Validation

GitHub Actions completed the host build and all 49 CTest tests passed,
including the new scheduler chunking regression.

## Limitations

This confirms deterministic host scheduler behavior across different
instruction-sized time slices. It does not establish cycle accuracy against
physical PS1 hardware, interlace half-line accuracy, or Dreamcast runtime
performance.

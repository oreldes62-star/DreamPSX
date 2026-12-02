# PS1 SPU four-point Gaussian interpolation — milestone 4.66

## Scope

Replace the voice renderer's sample-and-hold output with the PlayStation SPU's four-point Gaussian interpolation stage.

## Implementation

- Added the 512-entry signed Gaussian coefficient ROM table.
- Added a four-sample history per voice (oldest, older, old, newest).
- The history advances only when the pitch accumulator consumes a source ADPCM sample and is preserved across ADPCM block boundaries.
- The 12-bit pitch accumulator selects an 8-bit interpolation phase from bits 4–11.
- The interpolator combines the four signed samples with the four phase-dependent coefficients, applies the SPU's Q15 scaling, and saturates to signed 16-bit output.
- Added a standalone interpolation function to allow deterministic coefficient/phase regression tests.

## Tests

- Null input handling.
- Impulse response at phase 0 and phase 0x80.
- Constant-signal gain at phase 0.
- Positive full-scale saturation.
- Updated pitch-rendering regression to check interpolated output and phase progression.

## Remaining accuracy work

This is a functional four-point Gaussian stage, not a claim of cycle-perfect SPU emulation. Exact rounding behavior, interpolation startup delay, sample-fetch timing, IRQ interactions, and hardware-capture comparisons remain future validation work. Host tests do not establish playback quality on a Dreamcast or Flycast.


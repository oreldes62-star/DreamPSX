# PS1 SPU four-point Gaussian interpolation — milestone 4.66

## Scope

Complete the integration of the PlayStation SPU's four-point Gaussian interpolation into the voice renderer, using the existing 512-entry coefficient ROM table.

## Implementation

- Exposed a deterministic four-tap interpolation routine for regression testing.
- Added a four-sample history per voice (oldest, older, old, newest).
- The history advances only when the pitch accumulator consumes a source ADPCM sample and is preserved across ADPCM block boundaries.
- The 12-bit pitch accumulator selects an 8-bit interpolation phase from bits 4–11.
- Each signed sample/coefficient product is scaled with the SPU's Q15 arithmetic shift, accumulated, and saturated to signed 16-bit output.
- Replaced sample-and-hold output in the voice renderer with Gaussian interpolation.

## Tests

- Null input handling.
- Impulse response at phase 0 and phase 0x80.
- Constant-signal gain at phase 0.
- Positive full-scale saturation.
- Updated pitch-rendering regression to check interpolated output and phase progression.

## Remaining accuracy work

This is a functional four-point Gaussian stage, not a claim of cycle-perfect SPU emulation. Exact interpolation startup delay, sample-fetch timing, IRQ interactions, and hardware-capture comparisons remain future validation work. Host tests do not establish playback quality on a Dreamcast or Flycast.

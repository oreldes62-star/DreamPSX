# SPU CD input mixer fidelity — milestone 4.69

## Implemented

- Added named SPUCNT bits for CD input enable (bit 0) and CD input reverb send (bit 2).
- CD-DA and XA samples are consumed once per SPU output frame even when CD input is disabled, so muted input cannot replay later.
- Direct CD input mixing now obeys SPUCNT bit 0.
- AVOLL/AVOLR are interpreted as signed 16-bit Q15 gains, preserving attenuation and phase inversion.
- When CD input and its reverb-send bit are both enabled, the scaled stereo input is also routed into the SPU reverb input FIR.

## Regression coverage added

- Disabled CD input is silent and still consumes its pending sample.
- Independent left/right signed Q15 attenuation.
- CD input reverb-send reaches the reverb input filter.
- Negative AVOL reverses the corresponding channel's phase.
- A CD sample cannot be queued twice before the next SPU mix tick.

## Validation status

The changes are committed to `main`. The most recent completed host CI run predates this milestone; a new host build and CTest run is still required before marking this milestone validated. Runtime CD-DA/XA playback and reverb quality still require listening tests in Flycast or on Dreamcast hardware.

## Hardware reference

- PSX-SPX, Sound Processing Unit: SPUCNT bits 0 and 2, and signed 16-bit AVOLL/AVOLR registers.
  https://psx-spx.consoledev.net/soundprocessingunitspu/

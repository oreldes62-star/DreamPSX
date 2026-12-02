# SPU comb/all-pass reverb DSP — milestone 4.63

## Delivered

- Four parallel comb taps per channel using the vCOMB1..4 coefficients and
  independent left/right memory-address registers.
- Two serial all-pass stages per channel using dAPF1/2, vAPF1/2 and mL/RAPF1/2.
- Same-side and cross-channel IIR reflection writes, reusing the existing
  vLIN/vRIN/vWALL/vIIR reflection primitive.
- Independent EVOLL/EVOLR output gain.
- EON low/high voice masks route only selected voice output into the reverb
  input while preserving the dry voice path.
- Reverb work-area writes are gated by SPUCNT's reverb master-enable bit;
  buffer playback remains active when writes are disabled.
- Integrated wet output into the SPU stereo mixer before main output volume.
- Reverb DSP advances at 22.05 kHz, processing every other 44.1 kHz voice
  mixer frame.

## Regression coverage

- Comb accumulation with four signed Q15 coefficients.
- Independent left/right all-pass work addresses and output volumes.
- Verification that APF memory receives the expected intermediate samples.
- Wet-tail output through the stereo mixer.
- EON routing regression: enabled voices write reflection energy while disabled voices retain the dry path without adding wet-send energy.
- Half-rate cadence: cursor advances on alternate mixer frames only.
- Host CMake/CTest: 51/51 tests pass on the current EON-routing test commit.
- KallistiOS cross-build, SH-4 ELF verification and diagnostic CDI packaging passed on the reverb DSP integration commit.

## Known limitations

- The current half-rate cadence is a simple alternating-frame approximation.
  The PSX-SPX 39-tap FIR resampler between the 44.1 kHz voice mixer and 22.05
  kHz reverb engine is not implemented.
- Exact reverb RAM access arbitration and per-stage bus timing are not modeled.
- EON input is currently summed after voice envelope and voice volume. The
  hardware's precise resampling/rounding order still needs trace validation.
- Noise, pitch modulation, CD audio/external reverb inputs, and full game
  playback remain incomplete.
- Successful host tests and KallistiOS cross-compilation do not establish
  runtime correctness in Flycast or on physical Dreamcast hardware.

## References

- PSX-SPX reverb formula and register map:
  https://psx-spx.consoledev.net/soundprocessingunitspu/
- PSX-SPX reverb formula and resampling notes:
  https://psx-spx.consoledev.net/psx-spx.pdf#page=107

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
- A 39-tap half-band FIR low-pass filter downsamples the EON send before the
  reverb DSP; a zero-stuffed 2x FIR interpolator reconstructs wet audio at
  44.1 kHz.
- Independent circular history buffers preserve both FIR filter states and
  their 19-frame group delay; stereo channels share aligned ring indices.

## Regression coverage

- Comb accumulation with four signed Q15 coefficients.
- Independent left/right all-pass work addresses and output volumes.
- Verification that APF memory receives the expected intermediate samples.
- Wet-tail output through the stereo mixer.
- EON routing regression: enabled voices write reflection energy while disabled voices retain the dry path without adding wet-send energy.
- Half-rate cadence: cursor advances on alternate mixer frames only.
- FIR interpolation regression: checks the 19-frame group delay, steady-state
  pass-band gain, stereo separation, and 2x output cadence.
- FIR input regression: checks sustained EON input reaches the reflection
  network after the input filter fills; disabled EON leaves its history empty.
- Host CMake/CTest: 51/51 tests pass on FIR/EON regression commit `7fe97bc` (Actions run `46968761026`).
- KallistiOS cross-build, SH-4 ELF verification and diagnostic CDI packaging pass on the FIR implementation commit `694a510` (Actions run `46968038777`).

## Known limitations

- The FIR pipeline uses the documented coefficients and causal 39-sample
  history. Exact silicon phase alignment and per-stage rounding still need
  comparison against hardware traces.
- Exact reverb RAM access arbitration and per-stage bus timing are not modeled.
- EON input is currently summed after voice envelope and voice volume. The
  exact hardware mixer tap point and per-stage rounding still need trace validation.
- Noise, pitch modulation, CD audio/external reverb inputs, and full game
  playback remain incomplete.
- Successful host tests and KallistiOS cross-compilation do not establish
  runtime correctness in Flycast or on physical Dreamcast hardware.

## References

- PSX-SPX reverb formula and register map:
  https://psx-spx.consoledev.net/soundprocessingunitspu/
- PSX-SPX reverb formula and resampling notes:
  https://psx-spx.consoledev.net/psx-spx.pdf#page=107

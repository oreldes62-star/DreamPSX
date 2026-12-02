# SPU fixed master-volume mixer — milestone 4.62

## Delivered

- Added named MMIO offsets for the independent main-volume left/right registers
  at 1F801D80h and 1F801D82h.
- The SPU stereo mixer now applies the main-volume stage after summing all
  active voices, independently for left and right.
- Corrected direct/fixed volume interpretation for both voice and main-volume
  registers: bits 0–14 are a signed 15-bit half-volume value, expanded to the
  signed 16-bit mixer domain before Q15 multiplication.
- Added a clocked sweep generator for linear and exponential volume ramps,
  including positive and negative phase, increase/decrease direction, rate
  divider and saturation at the signed output limits or silence.
- Updated the Dreamcast audio smoke program to initialize both main-volume
  registers and both voice-volume registers before key-on.

## Regression coverage

- Existing stereo voice mixer tests now program full-scale direct-volume values
  using the documented 0x3FFF encoding.
- Added a test proving independent main-volume attenuation: left is set to
  approximately half gain while right remains at full gain.
- Added sweep tests for signed direct initialization, fast linear increase,
  negative-phase decrease to silence, and sweep progression while a voice is
  not keyed on.
- Machine-level SPU-to-PCM regression explicitly initializes main volume and
  keeps distinct left/right voice gains.
- The Dreamcast diagnostic now uses the same fixed-volume setup.

## Remaining work

- Sweep-mode live-volume MMIO readback and finer timing calibration against
  hardware traces.
- Exact 39-tap FIR resampling between the 44.1 kHz voice mixer and 22.05 kHz
  reverb engine; current cadence uses a simple alternating-frame approximation.
- Hardware-trace calibration of reverb RAM read/write arbitration and signed
  displacement edge cases.
- Runtime verification of the generated CDI in Flycast and on Dreamcast.
- Game playback remains unvalidated; this is a diagnostic SPU path, not proof
  of compatibility with commercial PS1 titles.

## Sweep timing model

The sweep generator advances once per SPU output frame (44.1 kHz). Its shift,
step, exponential slowdown and signed phase handling use the PSX-SPX ADSR
rate-divider rules. Hardware-specific edge cases and exact divider phase still
need comparison against captured console traces.


## Reverb DSP integration

The current implementation now has the complete parameter-driven DSP chain:
four parallel comb taps per channel, two serial all-pass stages per channel,
independent left/right output gain, and voice-send routing through EON. It runs
at 22.05 kHz by processing every other 44.1 kHz mixer frame. The reverb master
enable gates writes to the reverb work area while preserving playback from the
existing buffer, matching the documented hardware behavior.

Regression tests cover signed comb accumulation, separate left/right all-pass
work addresses, EVOL gains, wet-tail mixing and half-rate processing cadence.
The 39-tap FIR resampler described by PSX-SPX is not implemented yet, so the
current every-other-frame input/output sampling is a functional approximation,
not cycle-accurate reverb.

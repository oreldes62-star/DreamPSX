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
- Reverb-send routing and complete comb/all-pass network integration into the
  stereo mixer.
- Runtime verification of the generated CDI in Flycast and on Dreamcast.
- Game playback remains unvalidated; this is a diagnostic SPU path, not proof
  of compatibility with commercial PS1 titles.

## Sweep timing model

The sweep generator advances once per SPU output frame (44.1 kHz). Its shift,
step, exponential slowdown and signed phase handling use the PSX-SPX ADSR
rate-divider rules. Hardware-specific edge cases and exact divider phase still
need comparison against captured console traces.

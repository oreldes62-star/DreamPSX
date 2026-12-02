# SPU fixed master-volume mixer — milestone 4.62

## Delivered

- Added named MMIO offsets for the independent main-volume left/right registers
  at 1F801D80h and 1F801D82h.
- The SPU stereo mixer now applies the main-volume stage after summing all
  active voices, independently for left and right.
- Corrected direct/fixed volume interpretation for both voice and main-volume
  registers: bits 0–14 are a signed 15-bit half-volume value, expanded to the
  signed 16-bit mixer domain before Q15 multiplication.
- Sweep mode (bit 15) is explicitly not implemented yet; it is not misread as
  a negative direct-volume value and currently contributes zero.
- Updated the Dreamcast audio smoke program to initialize both main-volume
  registers and both voice-volume registers before key-on.

## Regression coverage

- Existing stereo voice mixer tests now program full-scale direct-volume values
  using the documented 0x3FFF encoding.
- Added a test proving independent main-volume attenuation: left is set to
  approximately half gain while right remains at full gain.
- Machine-level SPU-to-PCM regression explicitly initializes main volume and
  keeps distinct left/right voice gains.
- The Dreamcast diagnostic now uses the same fixed-volume setup.

## Remaining work

- Clocked linear/exponential sweep envelopes for voice and main volumes.
- Reverb-send routing and complete comb/all-pass network integration into the
  stereo mixer.
- Runtime verification of the generated CDI in Flycast and on Dreamcast.
- Game playback remains unvalidated; this is a diagnostic SPU path, not proof
  of compatibility with commercial PS1 titles.

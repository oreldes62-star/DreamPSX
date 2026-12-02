# SPU noise generator milestone 4.64

## Implemented

- One shared 16-bit LFSR noise source for all 24 voices.
- Polynomial feedback from bits 15, 12, 11 and 10, with the documented inverted feedback bit.
- SPUCNT noise shift (bits 10-13) and step (bits 8-9) control.
- Timer update once per 44.1 kHz output frame, including the two possible threshold reloads.
- NON low/high register masks select noise instead of ADPCM per voice.
- Noise state is initialized and reset deterministically.

## Regression coverage

- LFSR advances and produces a signed sample.
- Default timer reload follows the documented shift/step values.
- Fastest shift configuration exercises the timer reload path.
- Invalid arguments are rejected.
- SPU reset restores the deterministic initial noise state.
- An end-to-end mixer regression enables NON for voice 0 and verifies the shared noise sample reaches both stereo outputs through the voice envelope and volume stages.

## Remaining fidelity work

The shared generator is integrated into the current mixer, but detailed console trace comparison, exact SPU startup timing, and noise interaction with every voice-envelope edge case remain future validation tasks. Pitch modulation (PMON) is not implemented by this milestone.

## Reference

The implementation follows the PSX-SPX description of the shared noise generator: a 16-bit level updated once per 44.1 kHz frame, with SPUCNT shift/step control and NON selecting noise per voice.

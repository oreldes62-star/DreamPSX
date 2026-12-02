# SPU pitch modulation milestone 4.65

## Implemented

- PMON low/high masks select voices 1..23 for modulation by the immediately preceding voice.
- The previous voice's signed post-envelope sample supplies the modulation factor.
- Effective pitch follows the hardware signed multiply, 15-bit arithmetic shift, 16-bit wrap, and 0x4000 maximum step.
- Voice 0 remains unmodulated; pitch values above 0x3fff are retained so PMON can scale them before the final clamp.
- The mixer publishes each voice's post-envelope output in order, allowing the next voice to consume the current frame's modulation source.
- Noise remains independent of pitch, as required by the shared SPUCNT noise clock.

## Regression coverage

- PMON disabled leaves ordinary pitch unchanged.
- Positive previous-voice output increases pitch.
- Negative previous-voice output decreases pitch.
- PMON high-register bit 0 correctly addresses voice 16 from voice 15.
- Voice 0 cannot be modulated.
- The final effective pitch clamps at 0x4000.
- Invalid voice indices are rejected.

## Remaining fidelity work

The current modulation source is the modeled post-envelope voice sample. Exact internal capture timing and console traces should still be compared against hardware. Gaussian interpolation is also not yet implemented; the existing voice renderer uses its current sample-hold behavior.

## Reference

The implementation follows the PSX-SPX PMON pitch-counter description and voice-flag register mapping.

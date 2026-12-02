# PS1 SPU to Dreamcast AICA audio bridge — milestone 4.61

## Scope

The Dreamcast audio smoke application now exercises the emulated PS1 SPU rather
than generating its test tone in the Dreamcast frontend. It programs voice 0,
places a looping ADPCM block in PS1 SPU RAM, keys the voice on, and lets the
machine master-clock scheduler produce 44.1 kHz stereo frames through
`psx_spu_mix_block` into the bounded machine PCM queue. The existing
KallistiOS stream callback drains that queue into the AICA stream.

## Timing and buffering

- One stereo frame is generated per 768 PS1 master-clock cycles.
- The 4096-frame PCM queue is prefilled by advancing the emulated machine
  clock before the AICA stream starts.
- The demo configures independent fixed main-volume and voice-volume registers before key-on. Fixed volume uses the documented signed 15-bit half-volume encoding; sweep mode is still not implemented.
- The smoke loop advances 338,688 PS1 master-clock cycles per 10 ms interval,
  which produces 441 frames at 44.1 kHz, then polls the KallistiOS stream.
- The bounded callback continues to zero-fill underruns and report telemetry.

## Regression coverage

The host machine test now configures a real SPU ADPCM voice, advances the
shared machine clock for 64 output frames, drains the PCM queue, and verifies
that both channels contain non-silent data and that unequal left/right voice
volumes produce distinct channel samples. SPU unit tests additionally check
independent main-volume attenuation and signed direct-volume scaling. This
covers the SPU voice decoder/mixer, fixed master output stage, master-clock
audio cadence, and machine output queue.

The Dreamcast KallistiOS workflow cross-compiles the updated smoke application
and packages a diagnostic CDI. A successful cross-build verifies compilation
and packaging only; runtime audio still needs to be listened to in Flycast or
on physical Dreamcast hardware.

## Remaining audio work

The current SPU voice path is still an early emulator model. ADSR rate details,
noise, pitch modulation, CD audio mixing, and exact SPU/AICA scheduling need
further refinement. Per-voice/master volume sweeps and the comb/all-pass reverb
DSP are now implemented, including 39-tap input downsampling and output
interpolation; exact hardware timing and rounding still need validation. The diagnostic voice is
only a deterministic end-to-end signal used to validate the output pipeline;
it is not a game soundtrack or a claim of full SPU compatibility.

## Remaining audio fidelity work

- Noise generation, pitch modulation, CD audio mixing and hardware-accurate
  SPU/AICA scheduling remain unfinished.
- Reverb DSP now includes comb/APF processing, EON voice sends, 39-tap FIR
  downsampling/interpolation and wet mixer integration. Silicon phase alignment,
  memory arbitration and exact per-stage rounding still need trace validation.
- The AICA bridge is validated as a buildable diagnostic path, not yet as
  in-game audio from a booted PS1 title.

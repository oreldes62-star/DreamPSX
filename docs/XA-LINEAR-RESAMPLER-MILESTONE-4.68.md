# XA linear resampler milestone

## Delivered

- Added a streaming, fixed-point stereo linear interpolator for XA PCM at 18.9 kHz and 37.8 kHz.
- Converts source PCM to the PS1 SPU output cadence of 44.1 kHz using an integer phase accumulator.
- Uses a two-sample interpolation window and requests more CD-ROM PCM only when needed.
- Integrated the resampler into the machine audio renderer before the SPU CD-audio input.
- Resets the interpolation window when the XA source sample rate changes.
- Added deterministic tests for both supported source rates, signed stereo interpolation, startup buffering, and unsupported-rate rejection.
- Added machine-level coverage through the CD-ROM queue, resampler, SPU mixer, and audio output buffer at both 18.9 kHz and 37.8 kHz source rates.
- Preserved the active XA clock rate when the final queued sample drains the CD-ROM PCM queue.
- Added regression coverage for sample-rate transitions, underrun recovery, and one-second output cadence at both supported XA rates.

## Validation

- Host CMake build and CTest passed: 53/53 tests on the resampler integration baseline.
- Host workflows for the 37.8 kHz timed-queue regression (`9c77d01`), end-to-end 37.8 kHz XA-to-SPU path (`62fdd78`), and end-to-end 18.9 kHz XA-to-SPU path (`fe129ce`) completed successfully, including configure, build, and test steps.
- Dreamcast KallistiOS audio-smoke workflow completed successfully on the preceding integration commit; the smoke Makefile includes `src/audio/xa_resampler.c`.
- The KallistiOS smoke artifact is a diagnostic audio build, not a playable PS1 emulator CDI.

## Scope and limitations

This is a linear interpolation stage, not a complete reconstruction filter. It does not yet model XA emphasis filtering or the exact digital filtering characteristics of original PlayStation hardware. The interpolation window requires two source samples, so it introduces one source-sample of startup lookahead. Host tests establish deterministic logic and cadence, but do not replace timing and audio-quality measurements on real Dreamcast hardware.

## Next steps

- Validate XA sector decoding and continuity with real MODE2/XA disc data, including coding parameters, mono/stereo, and 4-bit/8-bit ADPCM variants.
- Measure CPU cost and audio stability on Dreamcast hardware or a representative KallistiOS runtime.
- Integrate the validated audio path into the complete DreamPSX bootable application and generate a separate game-launchable CDI.

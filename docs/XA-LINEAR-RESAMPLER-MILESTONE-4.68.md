# XA linear resampler milestone

## Delivered

- Added a streaming, fixed-point stereo linear interpolator for XA PCM at 18.9 kHz and 37.8 kHz.
- Converts source PCM to the PS1 SPU output cadence of 44.1 kHz using an integer phase accumulator.
- Uses a two-sample interpolation window and requests more CD-ROM PCM only when needed.
- Integrated the resampler into the machine audio renderer before the SPU CD-audio input.
- Resets the interpolation window when the XA source sample rate changes.
- Added deterministic tests for both supported source rates, signed stereo interpolation, startup buffering, and unsupported-rate rejection.
- Added machine-level coverage through the CD-ROM queue, resampler, SPU mixer, and audio output buffer.
- Preserved the active XA clock rate when the final queued sample drains the CD-ROM PCM queue.

## Validation

- Host CMake build and CTest passed: 53/53 tests.
- Dreamcast KallistiOS audio smoke build is being checked separately; its source list was updated to link the new resampler.

## Scope and limitations

This is a linear interpolation stage, not a complete reconstruction filter. It improves on sample-and-hold conversion but does not yet model XA emphasis filtering or the exact analog/digital filtering characteristics of original PlayStation hardware. The interpolation window requires two source samples, so it introduces one source-sample of startup lookahead.

## Next steps

- Add machine-level tests that feed known XA PCM through the CD-ROM, resampler, SPU mixer, and audio output buffer.
- Validate stream transitions and underrun recovery under sustained playback.
- Profile the integer interpolation path on the Dreamcast target.

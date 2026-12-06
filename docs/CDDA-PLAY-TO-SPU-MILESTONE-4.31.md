# CDDA Play-to-SPU audio path — milestone 4.31

## Delivered

- Implemented CD-ROM command Play (03h) for a selected CUE track number, including BCD track decoding and INDEX 01 positioning.
- Play validates that the selected track is an AUDIO/2352 track; it does not silently treat data tracks as CDDA.
- The active audio sector is read as raw 2352-byte CDDA data and unpacked as 588 little-endian stereo 16-bit PCM frames.
- Added a one-sector bounded PCM staging buffer and a frame-drain API. No complete disc image is copied or preloaded.
- The existing CD-ROM sector cadence advances playback one sector at a time. At normal 1x speed, one 588-frame sector spans 1/75 second, matching 44.1 kHz.
- The machine audio renderer routes active CDDA frames through the PS1 SPU CD-input mixer and prioritizes CDDA over stale XA interpolation state.
- Stop, pause, reset and media replacement stop the active CDDA stream. Reaching the end of an audio track or the next data track is treated as normal playback completion, not a read error.

## Regression coverage

- CD-ROM Play selects track 02 from a mixed MODE1/AUDIO CUE.
- PCM channel samples are checked byte-for-byte, including signed little-endian conversion.
- The test drains all 588 frames and verifies clean stop at end-of-disc and at the boundary before a following data track.
- A machine-level integration test injects a CDDA frame, renders one SPU output frame, and verifies left/right samples arrive in the machine audio queue.
- Host CI on commit `b08c006088a94b21df6b29cae2ea1906249c5b12`: **54/54 tests passed**.
- Dreamcast KallistiOS cross-build, ELF verification, diagnostic CDI packaging and CDI validation all succeeded on commit `2dbccc8142d40014a511fba9f1c40aae3e7e49e0` (workflow run 47706504647). This verifies compilation and image structure, not audible playback on Flycast or hardware.

## Current limitations

- CDDA playback currently supports one AUDIO/2352 track per Play stream and normal 1x sector cadence.
- Track pregaps, index transitions, Subchannel-Q, Play range/end-track parameters, and double-speed CDDA timing need further implementation.
- CDDA and XA share the SPU CD input path; simultaneous source arbitration is currently CDDA priority, not a fully modeled hardware arbitration policy.
- Audible playback still needs listening tests in Flycast and on physical Dreamcast hardware.

## Next steps

- Add Play range/end-track and pause/resume behavior with correct track boundaries.
- Model CDDA sector cadence and audio sample timing across speed-mode changes.
- Add integration coverage that verifies CDDA reaches the SPU output queue.
- Validate a diagnostic CDI in Flycast and then refine real-game CD audio behavior.

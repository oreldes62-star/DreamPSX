# CDDA Play-to-SPU audio path — milestone 4.31

## Delivered

- Implemented CD-ROM command Play (03h) for a selected CUE track number, including BCD track decoding and INDEX 01 positioning.
- Play validates that the selected track is an AUDIO/2352 track; it does not silently treat data tracks as CDDA.
- The active audio sector is read as raw 2352-byte CDDA data and unpacked as 588 little-endian stereo 16-bit PCM frames.
- Added a one-sector bounded PCM staging buffer and a frame-drain API. No complete disc image is copied or preloaded.
- The existing CD-ROM sector cadence advances playback one sector at a time. At normal 1x speed, one 588-frame sector spans 1/75 second, matching 44.1 kHz.
- The machine audio renderer routes active CDDA frames through the PS1 SPU CD-input mixer and prioritizes CDDA over stale XA interpolation state.
- Pause preserves the current sector and exact PCM frame cursor; Play without a track parameter resumes from that cursor instead of reloading the sector.
- The machine sector scheduler advances a resumed CDDA sector as soon as its remaining PCM frames are consumed, rather than waiting a fresh full 588-frame interval after Pause.
- Stop, Init/reset and media replacement clear the paused state and discard the partial PCM cursor. Setloc cancels stale CDDA playback before changing position; ReadN leaves CDDA mode cleanly.
- Consecutive AUDIO/2352 tracks are streamed continuously across their boundary. Reaching a following data track or the end of the disc is treated as normal playback completion, not a read error.

## Regression coverage

- CD-ROM Play selects track 02 from a mixed MODE1/AUDIO CUE.
- PCM channel samples are checked byte-for-byte, including signed little-endian conversion.
- The test drains all 588 frames, pauses after a known sample, resumes and verifies the exact next PCM sample.
- A four-track mixed-disc fixture verifies continuous playback from one AUDIO track into the next, then clean stop at the following data-track boundary.
- Stop after Pause is checked to ensure the paused state and PCM cursor are discarded.
- Machine-level coverage routes a full 588-frame sector through the SPU output queue and checks stereo output levels for every frame.
- A machine-clock regression pauses after 100 frames, resumes, and verifies that the next sector is loaded after exactly the remaining 488 frames.
- A machine-level integration test injects a CDDA frame, renders one SPU output frame, and verifies left/right samples arrive in the machine audio queue.
- A two-sector machine-clock test drains a paused/resumed first sector, loads the next sector from the mounted CUE image, then verifies all 588 second-sector frames traverse CDDA decoding, SPU CD-input scaling and the stereo output queue with the expected channel polarity.
- Host CI on commit `e08eb0c7893dc94c341417030fdfcd47904cc513`: **54/54 tests passed** (workflow run 47707852170).
- Dreamcast KallistiOS cross-build, ELF verification, diagnostic CDI packaging and CDI validation all succeeded on commit `943b3b7fe73429d6f8bd598ccd3793bb34315898` (workflow run 47707059610). The subsequent change only extends host regression coverage for adjacent audio tracks. This verifies compilation and image structure, not audible playback on Flycast or hardware.

## Current limitations

- Play currently selects a starting AUDIO/2352 track; explicit start/end range parameters are not implemented.
- Track pregaps/index transitions and Subchannel-Q are not yet modeled fully.
- CDDA currently runs at normal 1x cadence regardless of the CD-ROM double-speed bit; double-speed audio timing needs further implementation.
- CDDA and XA share the SPU CD input path; simultaneous source arbitration is currently CDDA priority, not a fully modeled hardware arbitration policy.
- Audible playback still needs listening tests in Flycast and on physical Dreamcast hardware.

## Next steps

- Implement Play range/end-track parameters and improve pregap/index semantics.
- Model CDDA sector cadence and audio sample timing across speed-mode changes.
- Verify audible CDDA output in Flycast and on physical Dreamcast hardware; host-side mixer tests are not listening tests.
- Add integration coverage that verifies CDDA reaches the SPU output queue.
- Validate a diagnostic CDI in Flycast and then refine real-game CD audio behavior.

# Multi-track CUE/BIN foundation — milestone 4.30

## Delivered

- Replaced the single-track CUE descriptor with a bounded table of up to 99 sequential tracks.
- Kept the current parser intentionally scoped to one BINARY file and a shared sector size across tracks.
- Tracks may use MODE1/2048, MODE1/2352, MODE2/2352, or AUDIO (2352-byte raw sectors). Mixed 2048/2352 layouts are rejected because their file-byte mapping needs a more complete extent model.
- Each track records its track number, INDEX 00 start, INDEX 01 program start, end LBA, sector mode and user-data offset.
- Sector reads now select the active track's mode, so a MODE1 track can be followed by a MODE2 track without using the first track's metadata.
- Added a raw 2352-byte audio-sector reader that only accepts LBAs mapped to AUDIO tracks.
- GetlocP now reports the actual CUE track and INDEX 00/01 state, plus relative and absolute MSF positions. Pregap-relative time counts toward INDEX 01.
- Added bounds validation for the track table and the source image before sector access.

## Validation

- Host CTest: 54/54 tests passed on commit e702e4156d1ebb1212480a54ad0cd9a6b217ae69.
- Coverage includes two data tracks with an INDEX 00 pregap, MODE1-to-MODE2 sector extraction, mixed MODE1/AUDIO tracks, byte-exact raw audio reads, invalid reads and track-position lookup.
- The KallistiOS/Dreamcast workflow is being checked separately; no hardware playback claim is made.

## Remaining limitations

- Multi-file CUE sheets and mixed 2048/2352 sector-size files are not supported.
- AUDIO sectors can be read as raw 2352-byte blocks, but the CD-ROM controller does not yet stream CDDA audio to the SPU.
- Audio-track playback, track transitions and Subchannel-Q emulation remain future work.
- The parser consumes CUE text and caller-provided BIN bytes or a read callback; it does not yet resolve filesystem paths on Dreamcast.

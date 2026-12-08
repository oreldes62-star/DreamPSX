# Multi-file CUE/BIN implementation contract — milestone 4.22

## Repository baseline verified

The current disc-image implementation already supports:
- Up to 99 sequential tracks in one BINARY file.
- Mixed MODE1/MODE2 data and AUDIO tracks when all tracks use 2352-byte sectors.
- INDEX 00 / INDEX 01 positioning for the supported one-file layout.
- Memory-backed and callback-backed random-access reads.
- Sector reads without expanding the whole disc into a second ISO buffer.

The current parser deliberately rejects a second FILE directive. Multi-track support in one BIN must not be described as missing.

## Goal

Add multi-file BINARY CUE support while preserving the existing single-file API and behavior.

## Proposed API

Introduce a file-source descriptor array, one entry per CUE FILE declaration:
- File name as declared in the CUE (case-insensitive matching).
- Byte size.
- Either a caller-owned memory pointer or a read-at callback plus context.

Add a new mount entry point that accepts the CUE text and this descriptor array. Keep psx_disc_mount_cue and psx_disc_mount_cue_reader as compatibility wrappers for one-file images.

## Parsing and mapping rules

1. Parse FILE declarations in order and assign each a bounded file index.
2. Parse TRACK declarations only after a valid FILE declaration; bind each track to the current file.
3. Require sequential track numbers and supported BINARY source types.
4. Calculate each file's sector count from its own sector size; reject partial trailing sectors.
5. Calculate track start/end offsets within the owning file. The end of a track is the next track's INDEX 00 (when present) or INDEX 01 only when that next track belongs to the same file. At a FILE boundary, the preceding track ends at its file's end.
6. Treat each FILE as an independent byte-offset space. Never carry a sector offset from one BIN into another.
7. Preserve the disc LBA timeline across files by accumulating track lengths in CUE order, with INDEX 01 defining the program origin and INDEX 00 defining pregap placement.
8. Reject ambiguous layouts rather than guessing: unsupported sector-size transitions, duplicate or missing indexes, missing FILE references, backwards indexes, overflow, and file sizes inconsistent with their sector layout.

## Read path

Store a compact file index and per-file sector offset in each track descriptor. Resolve an LBA to its track, then compute:
file byte offset = track file-sector base + track-relative sector * that track's sector size.

Route the read through the selected file's memory source or read-at callback. Keep sector staging buffers bounded (2352 bytes); do not duplicate BIN contents or allocate a full expanded ISO.

## Required tests

- Two BIN files, one data track per file; verify first, last, and boundary sectors.
- Multiple tracks in the first file followed by a track in the second file.
- INDEX 00 / INDEX 01 at a file boundary.
- Mixed audio/data tracks across files where supported sector layout permits.
- Independent read-at callbacks for two files; verify the correct callback and byte offset are used.
- Missing FILE, duplicate FILE name policy, unknown filename, zero-length file, partial sector, invalid index ordering, out-of-range index, and arithmetic overflow.
- Regression: existing single-file CUE, ISO, CD-ROM ReadN, machine boot and disc-reader failure tests remain unchanged.

## Acceptance

Do not mark this milestone complete until host build and the complete CTest suite pass. Then validate the Dreamcast SH-4 build separately. Host CI is not evidence of CDI packaging, Flycast, GDEMU, or physical hardware success.

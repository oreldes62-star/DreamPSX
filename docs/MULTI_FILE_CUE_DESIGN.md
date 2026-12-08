# Multi-file CUE/BIN reader design

## Goal

Add multi-file CUE support without changing the existing single-file mount API or weakening sector-boundary checks. The CUE sheet describes one logical disc; each FILE declaration identifies a separate backing source.

## Data model

- A bounded source table stores one entry per FILE declaration.
- Each source entry owns no bytes: it stores either a caller-owned memory pointer or a read-at callback/context, the source byte length, and the sector size required by tracks bound to it.
- Every parsed track stores its source index, source-relative INDEX 00/01 frame positions, and its logical-disc LBA start, INDEX 01 LBA, and exclusive end LBA.
- The mounted disc stores the ordered source table and the total logical-disc sector count.
- Existing single-source APIs remain wrappers around the same mount/read implementation.

## Parsing and validation

1. A FILE declaration creates a source entry and becomes the active source for subsequent TRACK declarations.
2. Each TRACK is bound to that active source. Track numbers remain sequential and INDEX 01 is mandatory.
3. FILE names must be non-empty, quoted, unique, and use the supported BINARY type. The caller-provided source list must match declarations unambiguously.
4. Every source length must be non-zero and an exact multiple of the sector size used by its tracks. Unsupported mixed sector sizes within one source are rejected.
5. INDEX 00, when present, must precede INDEX 01. Track/index positions must be inside their source and strictly ordered within that source.
6. All size arithmetic (sector-to-byte offsets and logical LBA accumulation) must be checked for overflow before the disc is marked mounted.

## Logical timeline

The logical disc timeline follows CUE declaration order, not the physical byte offsets of any one BIN. For each FILE group, tracks are laid out in source-frame order. A track's logical start is INDEX 00 when present, otherwise INDEX 01; its program start is INDEX 01. Its end is the next track's start in the same FILE, or the end of that FILE when the next track belongs to another FILE. The next FILE group begins immediately after the previous group's final logical extent. This preserves pregaps and gives every logical LBA exactly one source mapping.

## Read path

All sector reads must use one resolver:

1. Validate that the disc is mounted and the requested logical LBA is within the disc.
2. Find the track whose half-open logical interval contains the LBA.
3. Convert the LBA to a source-relative frame using the track's logical start and source-frame start.
4. Select the track's source descriptor and sector size.
5. Check frame multiplication and byte-range bounds, then read through that source's memory pointer or callback.

The resolver is shared by raw audio, sector info, 2048-byte user data, and MODE2 Form 2 reads. A read routine then applies only its mode-specific validation and payload extraction.

## Compatibility and tests

- Preserve psx_disc_mount_cue() and psx_disc_mount_cue_reader() behavior for existing one-file callers.
- Add explicit multi-source memory and callback mount entry points.
- Keep unmount idempotent and clear all source descriptors.
- Regression tests cover two FILE declarations, multiple tracks per FILE, INDEX 00/01 at a file boundary, per-source callbacks and offsets, unknown/missing/duplicate source names, truncated sectors, invalid indices, overflow guards, and all four sector-read paths.
- Do not mark the feature complete until host build + full CTest pass, followed by a separate Dreamcast/KallistiOS build. CDI/Flycast/GDEMU validation remains a later milestone.
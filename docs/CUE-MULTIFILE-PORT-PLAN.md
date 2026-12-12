# Multi-file CUE/BIN port to current mainline

Status: integration branch prepared; implementation is not yet ported or validated.

## Why this is a port, not a merge

The historical `feature/cue-multifile` branch contains a working-looking multi-source implementation, but it diverges substantially from current `main` (39 commits ahead and 149 behind at inspection). Its changes touch the disc image API, CD-ROM mount path, CD-ROM implementation and tests. Merging that branch wholesale would risk reverting current DMA/CD-ROM/XA work.

The current mainline still has the single-source CUE mount API. The historical branch adds:
- `PSX_DISC_MAX_FILES` and per-file source descriptors;
- a per-track file index and source-sector origin;
- `psx_disc_mount_cue_files()` and `psx_cdrom_mount_cue_files()`;
- routing sector reads to the selected file's memory buffer or read-at callback;
- tests for multiple FILE declarations and file-boundary INDEX handling.

## Porting constraints

1. Preserve current `main` as the base, including its newer CD-ROM, DMA and XA changes.
2. Keep the existing single-file APIs source-compatible.
3. Parse each CUE FILE declaration and bind following TRACK entries to that file.
4. Keep physical offsets local to each BIN while maintaining one continuous logical disc LBA timeline.
5. End a track at the next INDEX 00/01 only when it belongs to the same FILE; otherwise end it at the current file boundary.
6. Validate every source independently: non-null memory or callback, non-zero size, complete sectors, supported sector size, and overflow-safe offsets.
7. Do not copy or expand complete BIN files into a second image buffer.
8. Keep file-name matching deterministic and case-insensitive; reject unknown or ambiguous FILE references.

## Required verification before calling this complete

- Host build and complete CTest suite.
- Two-file data disc: first sector, last sector, and exact FILE boundary.
- Multiple tracks in the first BIN followed by a second BIN.
- INDEX 00/INDEX 01 pregap at a FILE boundary.
- Mixed sector layouts across different FILE sources where supported.
- Independent read-at callbacks and source offsets.
- Negative cases: unknown FILE, missing source, zero-length source, partial sector, invalid INDEX order, out-of-range INDEX, and arithmetic overflow.
- Regression: ISO, single-file CUE, ReadN, DMA data reads, reader failures, XA/CDDA paths.
- Separate Dreamcast SH-4/KallistiOS build after host tests.

A green host test run does not prove CDI packaging or Flycast/GDEMU boot. Those remain separate runtime acceptance checks.

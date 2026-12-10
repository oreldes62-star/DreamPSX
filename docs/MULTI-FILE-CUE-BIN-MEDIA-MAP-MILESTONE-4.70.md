# Multi-file CUE/BIN media map — milestone 4.70

## Goal

Add support for a CUE sheet that references more than one BINARY file without regressing the existing single-BIN APIs or the CD-ROM ReadN, DMA3, XA, and CDDA paths.

## Existing constraints confirmed in the current implementation

- `PsxDiscImage` stores exactly one byte source and one source size.
- The CUE parser rejects a second `FILE` directive.
- Each track currently stores disc-relative LBAs but no source-file identity or file-local sector origin.
- All sector readers derive byte offsets from the single `first_sector` and `source_sector_size` fields.
- The CD-ROM controller copies the `PsxDiscImage` descriptor by value; source buffers remain caller-owned.

## Required media-map model

Each mounted source file must have a stable numeric index, byte size, and either caller-owned bytes or a file-index-aware random-access reader. Each track must record:

- its source-file index;
- its file-local sector corresponding to the track's INDEX 00 (or INDEX 01 when INDEX 00 is absent);
- its disc-relative start, INDEX 01, and end LBAs;
- its existing sector mode and user-data offset.

The disc-relative timeline is formed by concatenating CUE FILE sections in declaration order. INDEX timestamps are interpreted relative to their own FILE. The first track's INDEX 01 remains disc LBA zero, preserving the current API contract and MSF conversion.

## Compatibility

- Keep `psx_disc_mount_cue` and `psx_disc_mount_cue_reader` source-compatible and preserve their single-file behavior.
- Add explicit multi-file mount entry points rather than silently changing the meaning of the existing reader callback.
- Keep the mounted descriptor self-contained and copyable by `psx_cdrom_mount_disc`; never retain pointers to parser stack storage.
- The caller continues to own all BIN buffers and must keep them alive while mounted.

## Reader invariants

All data, raw sector-info, Form 2, and CDDA reads must resolve the active track first, then compute the file-local sector from that track's file-local origin and the disc-relative LBA. Bounds checks must be performed against the selected file before multiplication and read. No read may cross into the next BIN implicitly.

## Validation matrix

1. Existing single-BIN CUE tests remain unchanged and pass.
2. Two-file data CUE: final sector of BIN A and first sector of BIN B return their distinct expected patterns.
3. Two-file mixed data/audio CUE: raw CDDA bytes are read from the correct second BIN.
4. Multiple tracks inside one FILE preserve INDEX 00/01 pregap semantics.
5. A new FILE resets its local INDEX time origin while the disc timeline remains continuous.
6. Reject missing, duplicate, or unresolved FILE references; zero-length files; truncated track ranges; invalid ordering; and arithmetic overflow.
7. Random-access multi-file reader returns identical bytes to memory-backed mounting.
8. CD-ROM ReadN and DMA3 consume sectors seamlessly across a BIN boundary without changing FIFO or interrupt semantics.

## Delivery gate

Do not mark this milestone complete until host build, all CTest tests, the CD-ROM/DMA integration tests, and the Dreamcast smoke build pass. A CDI/Flycast test remains a separate frontend packaging and runtime validation step.

## CD-ROM integration audit

The current CD-ROM path already consumes media through the `psx_disc_*` API: `load_current_sector` resolves the current LBA and dispatches to the data, Form 2, or audio sector reader. `psx_cdrom_mount_disc` copies the descriptor by value. Therefore, the multi-file change can keep the CD-ROM FIFO, sector scheduler, XA decoder, CDDA PCM conversion, and DMA3 transfer logic unchanged if the media descriptor's readers correctly resolve each track's backing source. The integration tests must still prove this assumption at a BIN boundary.

## Implementation sequence

1. Introduce a bounded source table and per-track source index/file-local origin while retaining the legacy single-source fields for ABI/source compatibility during migration.
2. Add explicit multi-file memory and reader mount APIs; the reader callback receives a source index so one context can serve all files.
3. Parse each `FILE` section and associate subsequent tracks with that section. Reject unresolved source names and malformed section ordering before publishing a mounted descriptor.
4. Centralize LBA-to-source-offset resolution and route every sector reader through it; keep all existing sector-specific validation in place.
5. Add media-map unit tests first, then CD-ROM ReadN/DMA3 boundary tests, and finally run the Dreamcast build.

The audit deliberately does not claim multi-file support is implemented yet: the current branch contains the design milestone only, and the source parser still rejects a second `FILE` line.

# Multi-file CUE support

DreamPSX can mount a CUE sheet whose FILE entries are backed by independent memory buffers or random-access readers.

## Frontend contract

The frontend resolves each CUE filename and supplies one PsxDiscFileSource entry for it:

- name: filename exactly as written in the CUE sheet (case-insensitive match).
- source and source_size: caller-owned bytes and their length, or
- read_at and read_context: a callback that reads a requested byte range.

All source buffers and callback contexts must remain valid until the disc is unmounted. Each declared CUE file must have exactly one matching source entry. The CUE file type must be BINARY.

Use psx_disc_mount_cue_files() for the image layer, or psx_cdrom_mount_cue_files() to mount directly in the CD-ROM controller. The existing single-file mount functions remain available.

## Layout rules

- Track numbers must be sequential, beginning at 01.
- INDEX 01 is required for every track; INDEX 00 is optional.
- Tracks belonging to one FILE must be consecutive in the CUE sheet.
- A FILE cannot be reused after another FILE group has begun.
- All tracks stored in the same FILE must use the same physical sector size.
- Different FILE entries may use different sector sizes, for example a raw 2352-byte track followed by a 2048-byte ISO track.
- The initial pregap before the first track's INDEX 01 is excluded from the mounted logical LBA range. Later INDEX 00 pregaps remain part of the disc.

The mounted track table keeps logical disc LBAs separate from each file's physical sector offsets. Reads are dispatched through the source associated with the selected track, including MODE1, MODE2/XA Form 2 and CDDA paths. The API is non-owning: DreamPSX does not copy or free caller-provided image data.
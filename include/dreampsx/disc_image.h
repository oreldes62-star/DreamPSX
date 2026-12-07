#ifndef DREAMPSX_DISC_IMAGE_H
#define DREAMPSX_DISC_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PSX_DISC_SECTOR_DATA_SIZE 2048u
#define PSX_DISC_SECTOR_FORM2_DATA_SIZE 2324u
#define PSX_DISC_CUE_LINE_MAX 256u
#define PSX_DISC_MAX_TRACKS 99u
#define PSX_DISC_MAX_FILES 99u

typedef enum {
    PSX_DISC_MODE1_2048 = 0,
    PSX_DISC_MODE1_2352,
    PSX_DISC_MODE2_2352,
    PSX_DISC_AUDIO_2352
} PsxDiscTrackMode;

typedef struct {
    uint16_t sample_rate_hz;
    uint8_t channels;
    uint8_t bits_per_sample;
    bool emphasis;
} PsxDiscXaAudioFormat;

typedef struct {
    uint8_t file;
    uint8_t channel;
    uint8_t submode;
    uint8_t coding;
} PsxDiscXaSubheader;

typedef bool (*PsxDiscReadAt)(void *context, size_t offset,
                              void *destination, size_t length);

typedef struct {
    uint8_t number;
    uint8_t file_index;
    size_t source_start_sector;
    size_t start_lba;
    size_t index01_lba;
    size_t end_lba;
    uint16_t user_data_offset;
    PsxDiscTrackMode mode;
} PsxDiscTrack;

typedef struct {
    const uint8_t *source;
    size_t source_size;
    PsxDiscReadAt read_at;
    void *read_context;
    uint16_t sector_size;
} PsxDiscFile;

typedef struct {
    const char *name;
    const uint8_t *source;
    size_t source_size;
    PsxDiscReadAt read_at;
    void *read_context;
} PsxDiscFileSource;

typedef struct {
    const uint8_t *source;
    size_t source_size;
    size_t first_sector;
    size_t sector_count;
    uint16_t source_sector_size;
    uint16_t user_data_offset;
    PsxDiscTrackMode mode;
    PsxDiscTrack tracks[PSX_DISC_MAX_TRACKS];
    PsxDiscFile files[PSX_DISC_MAX_FILES];
    uint8_t file_count;
    uint8_t track_count;
    bool mounted;
    PsxDiscReadAt read_at;
    void *read_context;
} PsxDiscImage;

/* Parses a single-file CUE sheet against caller-owned BIN bytes. Multiple
 * sequential data tracks are accepted when they share one sector layout.
 * Track 01 and INDEX 01 are required. Data and AUDIO/2352 tracks may be
 * mixed when all tracks use 2352-byte sectors; MODE1/2048 remains homogeneous. */
bool psx_disc_mount_cue(PsxDiscImage *disc, const char *cue_text,
                        size_t cue_size, const uint8_t *bin_data,
                        size_t bin_size);
/* Mounts the same single-track CUE layout over random-access storage. The
 * callback must fill the requested byte range and remain valid while mounted. */
bool psx_disc_mount_cue_reader(PsxDiscImage *disc, const char *cue_text,
                               size_t cue_size, size_t source_size,
                               PsxDiscReadAt read_at, void *read_context);
/* Mounts a CUE sheet whose FILE entries are resolved against caller-provided
 * sources. Each source may use memory or a random-access callback. */
bool psx_disc_mount_cue_files(PsxDiscImage *disc, const char *cue_text,
                              size_t cue_size,
                              const PsxDiscFileSource *files,
                              size_t file_count);
void psx_disc_unmount(PsxDiscImage *disc);
/* Returns CUE track/index and relative/absolute frame positions for an LBA
 * measured from the first track's INDEX 01. */
bool psx_disc_get_track_position(const PsxDiscImage *disc, size_t lba,
                                uint8_t *track_number, uint8_t *index_number,
                                size_t *relative_frames,
                                size_t *absolute_frames);
bool psx_disc_get_track_mode(const PsxDiscImage *disc, size_t lba,
                             PsxDiscTrackMode *mode);
bool psx_disc_get_track_start_lba(const PsxDiscImage *disc,
                                  uint8_t track_number, size_t *lba);
/* Reads one raw 2352-byte sector only when LBA belongs to an AUDIO track. */
bool psx_disc_read_audio_sector(const PsxDiscImage *disc, size_t lba,
                                uint8_t destination[2352u]);
/* Reads the raw 4-byte sector header and optional 4-byte XA subheader.
 * MODE1/2048 images receive a synthesized header from their disc LBA. */
bool psx_disc_read_sector_info(const PsxDiscImage *disc, size_t lba,
                               uint8_t header[4], uint8_t subheader[4]);
/* Reads one 2048-byte user-data sector relative to INDEX 01. */
bool psx_disc_read_sector(const PsxDiscImage *disc, size_t lba,
                          uint8_t destination[PSX_DISC_SECTOR_DATA_SIZE]);
/* Reads the 2324-byte payload of a validated MODE2/XA Form 2 sector. */
bool psx_disc_read_sector_form2(
    const PsxDiscImage *disc, size_t lba,
    uint8_t destination[PSX_DISC_SECTOR_FORM2_DATA_SIZE]);
bool psx_disc_read_sector_form2_ex(
    const PsxDiscImage *disc, size_t lba,
    uint8_t destination[PSX_DISC_SECTOR_FORM2_DATA_SIZE],
    PsxDiscXaSubheader *subheader);
/* Decodes XA audio flags and coding byte; rejects non-audio/unsupported modes. */
bool psx_disc_xa_audio_format(const PsxDiscXaSubheader *subheader,
                              PsxDiscXaAudioFormat *format);

#endif

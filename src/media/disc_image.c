#include "dreampsx/disc_image.h"

#include <string.h>
#include <stdio.h>

static bool read_track_source(const PsxDiscImage *disc,
                              const PsxDiscTrack *track, size_t lba,
                              void *destination, size_t length)
{
    const PsxDiscFile *file;
    size_t sector, offset;
    if (!disc || !track || !destination || lba < track->start_lba ||
        track->file_index >= disc->file_count ||
        disc->file_count > PSX_DISC_MAX_FILES)
        return false;
    file = &disc->files[track->file_index];
    if (file->sector_size == 0u ||
        lba - track->start_lba > SIZE_MAX - track->source_start_sector)
        return false;
    sector = track->source_start_sector + (lba - track->start_lba);
    if (sector > SIZE_MAX / file->sector_size) return false;
    offset = sector * file->sector_size;
    if (offset > file->source_size || length > file->source_size - offset)
        return false;
    if (file->read_at)
        return file->read_at(file->read_context, offset, destination, length);
    if (!file->source) return false;
    memcpy(destination, file->source + offset, length);
    return true;
}

static bool equal_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - ('a' - 'A'));
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - ('a' - 'A'));
        if (ca != cb) return false;
    }
    return *a == '\0' && *b == '\0';
}

static char *skip_spaces(char *p)
{
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}

static bool parse_two_digits(const char **cursor, unsigned *value)
{
    const char *p = *cursor;
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9')
        return false;
    *value = (unsigned)(p[0] - '0') * 10u + (unsigned)(p[1] - '0');
    *cursor = p + 2;
    return true;
}

static bool parse_index_time(char *p, size_t *frames)
{
    unsigned minute, second, frame;
    const char *cursor = p;
    if (!parse_two_digits(&cursor, &minute) || *cursor++ != ':' ||
        !parse_two_digits(&cursor, &second) || *cursor++ != ':' ||
        !parse_two_digits(&cursor, &frame) || *cursor != '\0' ||
        second >= 60u || frame >= 75u)
        return false;
    *frames = ((size_t)minute * 60u + second) * 75u + frame;
    return true;
}

static bool parse_track_mode(char *p, PsxDiscTrackMode *mode,
                             uint16_t *sector_size,
                             uint16_t *data_offset)
{
    if (equal_ci(p, "MODE1/2048")) {
        *mode = PSX_DISC_MODE1_2048;
        *sector_size = 2048u;
        *data_offset = 0u;
    } else if (equal_ci(p, "MODE1/2352")) {
        *mode = PSX_DISC_MODE1_2352;
        *sector_size = 2352u;
        *data_offset = 16u;
    } else if (equal_ci(p, "MODE2/2352")) {
        *mode = PSX_DISC_MODE2_2352;
        *sector_size = 2352u;
        *data_offset = 24u;
    } else if (equal_ci(p, "AUDIO") || equal_ci(p, "AUDIO/2352")) {
        *mode = PSX_DISC_AUDIO_2352;
        *sector_size = 2352u;
        *data_offset = 0u;
    } else {
        return false;
    }
    return true;
}

static bool mount_cue_common(PsxDiscImage *disc, const char *cue_text,
                             size_t cue_size, const uint8_t *bin_data,
                             size_t bin_size, PsxDiscReadAt read_at,
                             void *read_context)
{
    typedef struct {
        uint8_t number;
        size_t index00;
        size_t index01;
        bool has_index00;
        bool has_index01;
        PsxDiscTrackMode mode;
        uint16_t sector_size;
        uint16_t data_offset;
    } CueTrack;
    CueTrack parsed[PSX_DISC_MAX_TRACKS];
    size_t position = 0u, track_count = 0u, first_index01, total_sectors;
    bool file_seen = false;
    uint16_t common_sector_size = 0u;
    PsxDiscTrackMode common_mode = PSX_DISC_MODE1_2048;

    if (!disc) return false;
    memset(disc, 0, sizeof(*disc));
    memset(parsed, 0, sizeof(parsed));
    if (!cue_text || cue_size == 0u || (!bin_data && !read_at) ||
        bin_size == 0u)
        return false;

    while (position < cue_size) {
        char line[PSX_DISC_CUE_LINE_MAX];
        size_t length = 0u;
        char *p, *command, *argument;
        while (position < cue_size && cue_text[position] != '\n') {
            if (length + 1u >= sizeof(line)) return false;
            line[length++] = cue_text[position++];
        }
        if (position < cue_size && cue_text[position] == '\n') ++position;
        while (length != 0u &&
               (line[length - 1u] == '\r' ||
                line[length - 1u] == ' ' ||
                line[length - 1u] == '\t'))
            --length;
        line[length] = '\0';
        p = skip_spaces(line);
        if (*p == '\0' || *p == ';') continue;
        command = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        if (*p) *p++ = '\0';
        argument = skip_spaces(p);

        if (equal_ci(command, "FILE")) {
            char *end;
            if (file_seen || *argument != '"') return false;
            end = strchr(argument + 1, '"');
            if (!end || end == argument + 1) return false;
            argument = skip_spaces(end + 1);
            if (!equal_ci(argument, "BINARY")) return false;
            file_seen = true;
        } else if (equal_ci(command, "TRACK")) {
            unsigned number;
            const char *cursor = argument;
            CueTrack *track;
            char *mode_text;
            if (!file_seen || track_count >= PSX_DISC_MAX_TRACKS ||
                !parse_two_digits(&cursor, &number) ||
                number != track_count + 1u ||
                (*cursor != ' ' && *cursor != '\t'))
                return false;
            track = &parsed[track_count];
            mode_text = skip_spaces((char *)cursor);
            if (!parse_track_mode(mode_text, &track->mode,
                                  &track->sector_size,
                                  &track->data_offset))
                return false;
            if (track_count == 0u) {
                common_sector_size = track->sector_size;
                common_mode = track->mode;
            } else if (track->sector_size != common_sector_size) {
                /* Mixed sector sizes need a byte-offset-aware file map. */
                return false;
            }
            track->number = (uint8_t)number;
            ++track_count;
        } else if (equal_ci(command, "INDEX")) {
            unsigned index_number;
            const char *cursor = argument;
            CueTrack *track;
            size_t frames;
            if (track_count == 0u ||
                !parse_two_digits(&cursor, &index_number) ||
                (*cursor != ' ' && *cursor != '\t'))
                return false;
            track = &parsed[track_count - 1u];
            if (!parse_index_time(skip_spaces((char *)cursor), &frames))
                return false;
            if (index_number == 0u) {
                if (track->has_index00 || track->has_index01) return false;
                track->index00 = frames;
                track->has_index00 = true;
            } else if (index_number == 1u) {
                if (track->has_index01 ||
                    (track->has_index00 && track->index00 > frames))
                    return false;
                track->index01 = frames;
                track->has_index01 = true;
            } else {
                return false;
            }
        }
    }

    if (!file_seen || track_count == 0u || !parsed[0].has_index01 ||
        common_sector_size == 0u || bin_size % common_sector_size != 0u)
        return false;
    total_sectors = bin_size / common_sector_size;
    first_index01 = parsed[0].index01;
    if (first_index01 >= total_sectors) return false;

    for (size_t i = 0u; i < track_count; ++i) {
        size_t track_start, track_program, track_end;
        CueTrack *current = &parsed[i];
        if (!current->has_index01 || current->index01 >= total_sectors ||
            (i != 0u && current->index01 <= parsed[i - 1u].index01))
            return false;
        track_start = (i == 0u) ? first_index01 :
            (current->has_index00 ? current->index00 : current->index01);
        if (track_start < first_index01 || track_start >= total_sectors)
            return false;
        track_program = current->index01;
        track_end = (i + 1u < track_count) ?
            (parsed[i + 1u].has_index00 ? parsed[i + 1u].index00 :
                                         parsed[i + 1u].index01) :
            total_sectors;
        if (track_end <= track_start || track_end > total_sectors ||
            track_program < track_start || track_program >= track_end)
            return false;
        disc->tracks[i].number = current->number;
        disc->tracks[i].file_index = 0u;
        disc->tracks[i].source_start_sector = track_start;
        disc->tracks[i].start_lba = track_start - first_index01;
        disc->tracks[i].index01_lba = track_program - first_index01;
        disc->tracks[i].end_lba = track_end - first_index01;
        disc->tracks[i].mode = current->mode;
        disc->tracks[i].user_data_offset = current->data_offset;
        if (i != 0u &&
            disc->tracks[i].start_lba <= disc->tracks[i - 1u].start_lba)
            return false;
    }

    disc->source = bin_data;
    disc->source_size = bin_size;
    disc->file_count = 1u;
    disc->files[0].source = bin_data;
    disc->files[0].source_size = bin_size;
    disc->files[0].read_at = read_at;
    disc->files[0].read_context = read_context;
    disc->files[0].sector_size = common_sector_size;
    disc->first_sector = first_index01;
    disc->sector_count = total_sectors - first_index01;
    disc->source_sector_size = common_sector_size;
    disc->user_data_offset = parsed[0].data_offset;
    disc->mode = common_mode;
    disc->track_count = (uint8_t)track_count;
    disc->mounted = true;
    disc->read_at = read_at;
    disc->read_context = read_context;
    return true;
}

bool psx_disc_mount_cue(PsxDiscImage *disc, const char *cue_text,
                        size_t cue_size, const uint8_t *bin_data,
                        size_t bin_size)
{
    return mount_cue_common(disc, cue_text, cue_size, bin_data, bin_size,
                            NULL, NULL);
}

bool psx_disc_mount_cue_reader(PsxDiscImage *disc, const char *cue_text,
                               size_t cue_size, size_t source_size,
                               PsxDiscReadAt read_at, void *read_context)
{
    return mount_cue_common(disc, cue_text, cue_size, NULL, source_size,
                            read_at, read_context);
}


bool psx_disc_mount_cue_files(PsxDiscImage *disc, const char *cue_text,
                              size_t cue_size,
                              const PsxDiscFileSource *files,
                              size_t file_count)
{
    typedef struct {
        uint8_t number;
        uint8_t file_index;
        size_t index00;
        size_t index01;
        bool has_index00;
        bool has_index01;
        PsxDiscTrackMode mode;
        uint16_t sector_size;
        uint16_t data_offset;
    } CueTrack;
    CueTrack parsed[PSX_DISC_MAX_TRACKS];
    uint8_t declared_files[PSX_DISC_MAX_FILES];
    size_t position = 0u, track_count = 0u, declared_count = 0u;
    size_t first_index01 = 0u, logical_lba = 0u;
    int current_file = -1;

    if (!disc) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
    memset(disc, 0, sizeof(*disc));
    memset(parsed, 0, sizeof(parsed));
    memset(declared_files, 0, sizeof(declared_files));
    if (!cue_text || cue_size == 0u || !files || file_count == 0u ||
        file_count > PSX_DISC_MAX_FILES)
        do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);

    while (position < cue_size) {
        char line[PSX_DISC_CUE_LINE_MAX];
        size_t length = 0u;
        char *p, *command, *argument;
        while (position < cue_size && cue_text[position] != '\n') {
            if (length + 1u >= sizeof(line)) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            line[length++] = cue_text[position++];
        }
        if (position < cue_size) ++position;
        while (length && (line[length - 1u] == '\r' ||
                          line[length - 1u] == ' ' ||
                          line[length - 1u] == '\t'))
            --length;
        line[length] = '\0';
        p = skip_spaces(line);
        if (!*p || *p == ';') continue;
        command = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        if (*p) *p++ = '\0';
        argument = skip_spaces(p);

        if (equal_ci(command, "FILE")) {
            char filename[PSX_DISC_CUE_LINE_MAX];
            char *end;
            size_t name_length, match = file_count;
            if (*argument != '"') do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            end = strchr(argument + 1, '"');
            if (!end || end == argument + 1) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            name_length = (size_t)(end - (argument + 1));
            if (name_length >= sizeof(filename)) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            memcpy(filename, argument + 1, name_length);
            filename[name_length] = '\0';
            if (!equal_ci(skip_spaces(end + 1), "BINARY")) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            for (size_t i = 0u; i < file_count; ++i) {
                if (files[i].name && equal_ci(files[i].name, filename)) {
                    if (match != file_count) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
                    match = i;
                }
            }
            if (match == file_count || declared_files[match]) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            if (declared_count >= PSX_DISC_MAX_FILES) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            declared_files[match] = 1u;
            ++declared_count;
            current_file = (int)match;
        } else if (equal_ci(command, "TRACK")) {
            unsigned number;
            const char *cursor = argument;
            CueTrack *track;
            if (current_file < 0 || track_count >= PSX_DISC_MAX_TRACKS ||
                !parse_two_digits(&cursor, &number) ||
                number != track_count + 1u ||
                (*cursor != ' ' && *cursor != '\t'))
                do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            track = &parsed[track_count];
            if (!parse_track_mode(skip_spaces((char *)cursor), &track->mode,
                                  &track->sector_size, &track->data_offset))
                do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            track->number = (uint8_t)number;
            track->file_index = (uint8_t)current_file;
            ++track_count;
        } else if (equal_ci(command, "INDEX")) {
            unsigned index_number;
            const char *cursor = argument;
            CueTrack *track;
            size_t frames;
            if (!track_count ||
                !parse_two_digits(&cursor, &index_number) ||
                (*cursor != ' ' && *cursor != '\t') ||
                !parse_index_time(skip_spaces((char *)cursor), &frames))
                do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            track = &parsed[track_count - 1u];
            if (index_number == 0u) {
                if (track->has_index00 || track->has_index01) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
                track->index00 = frames;
                track->has_index00 = true;
            } else if (index_number == 1u) {
                if (track->has_index01 ||
                    (track->has_index00 && track->index00 > frames))
                    do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
                track->index01 = frames;
                track->has_index01 = true;
            } else do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
        }
    }

    if (!track_count || !parsed[0].has_index01 ||
        declared_count != file_count)
        do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
    for (size_t i = 0u; i < file_count; ++i) {
        if (!files[i].name || (!files[i].source && !files[i].read_at) ||
            files[i].source_size == 0u)
            do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
    }

    /* A FILE may contain consecutive tracks, but may not reappear later:
       this keeps each file's physical timeline unambiguous. */
    for (size_t i = 0u; i < track_count; ++i) {
        const size_t file_index = parsed[i].file_index;
        const size_t sector_size = parsed[i].sector_size;
        size_t file_sectors;
        size_t group_end = i + 1u;
        size_t local_start;
        if (!parsed[i].has_index01) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
        if (i && parsed[i].file_index == parsed[i - 1u].file_index &&
            parsed[i].index01 <= parsed[i - 1u].index01)
            do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
        if (i && parsed[i].file_index != parsed[i - 1u].file_index) {
            for (size_t j = 0u; j < i; ++j)
                if (parsed[j].file_index == file_index) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
        }
        if (files[file_index].source_size % sector_size != 0u)
            do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
        file_sectors = files[file_index].source_size / sector_size;
        while (group_end < track_count &&
               parsed[group_end].file_index == file_index) {
            if (parsed[group_end].sector_size != sector_size) do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            ++group_end;
        }
        local_start = (i == 0u) ? parsed[i].index01 :
            (parsed[i].has_index00 ? parsed[i].index00 : parsed[i].index01);
        if (local_start >= file_sectors ||
            parsed[i].index01 >= file_sectors ||
            parsed[i].index01 < local_start)
            do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
        if (i == 0u) first_index01 = parsed[i].index01;

        {
            size_t local_end = file_sectors;
            if (i + 1u < group_end)
                local_end = parsed[i + 1u].has_index00 ?
                    parsed[i + 1u].index00 : parsed[i + 1u].index01;
            if (local_end <= local_start || local_end > file_sectors ||
                parsed[i].index01 >= local_end ||
                logical_lba > SIZE_MAX - (local_end - local_start))
                do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
            disc->tracks[i].number = parsed[i].number;
            disc->tracks[i].file_index = (uint8_t)file_index;
            disc->tracks[i].source_start_sector = local_start;
            disc->tracks[i].start_lba = logical_lba;
            disc->tracks[i].index01_lba =
                logical_lba + (parsed[i].index01 - local_start);
            disc->tracks[i].end_lba =
                logical_lba + (local_end - local_start);
            disc->tracks[i].mode = parsed[i].mode;
            disc->tracks[i].user_data_offset = parsed[i].data_offset;
            logical_lba = disc->tracks[i].end_lba;
        }
        if (group_end > i + 1u) {
            /* The next loop iteration handles the next track in this group. */
        }
    }

    for (size_t i = 0u; i < file_count; ++i) {
        disc->files[i].source = files[i].source;
        disc->files[i].source_size = files[i].source_size;
        disc->files[i].read_at = files[i].read_at;
        disc->files[i].read_context = files[i].read_context;
        disc->files[i].sector_size = 0u;
    }
    for (size_t i = 0u; i < track_count; ++i) {
        PsxDiscFile *file = &disc->files[parsed[i].file_index];
        if (file->sector_size && file->sector_size != parsed[i].sector_size)
            do { fprintf(stderr, "CUE mount rejected at line %d\\n", __LINE__); return false; } while (0);
        file->sector_size = parsed[i].sector_size;
    }
    disc->source = files[parsed[0].file_index].source;
    disc->source_size = files[parsed[0].file_index].source_size;
    disc->read_at = files[parsed[0].file_index].read_at;
    disc->read_context = files[parsed[0].file_index].read_context;
    disc->source_sector_size = parsed[0].sector_size;
    disc->first_sector = first_index01;
    disc->sector_count = logical_lba;
    disc->user_data_offset = parsed[0].data_offset;
    disc->mode = parsed[0].mode;
    disc->track_count = (uint8_t)track_count;
    disc->file_count = (uint8_t)file_count;
    disc->mounted = true;
    return true;
}

void psx_disc_unmount(PsxDiscImage *disc)
{
    if (disc) memset(disc, 0, sizeof(*disc));
}

static const PsxDiscTrack *find_track(const PsxDiscImage *disc, size_t lba)
{
    if (!disc || !disc->mounted || disc->track_count == 0u ||
        disc->track_count > PSX_DISC_MAX_TRACKS ||
        disc->file_count == 0u || disc->file_count > PSX_DISC_MAX_FILES ||
        disc->tracks[disc->track_count - 1u].end_lba != disc->sector_count ||
        lba >= disc->sector_count)
        return NULL;
    for (unsigned i = 0u; i < disc->track_count; ++i) {
        const PsxDiscTrack *track = &disc->tracks[i];
        if (lba >= track->start_lba && lba < track->end_lba) {
            if (track->file_index >= disc->file_count ||
                disc->files[track->file_index].sector_size == 0u)
                return NULL;
            return track;
        }
    }
    return NULL;
}

bool psx_disc_get_track_mode(const PsxDiscImage *disc, size_t lba,
                             PsxDiscTrackMode *mode)
{
    const PsxDiscTrack *track = find_track(disc, lba);
    if (!track || !mode) return false;
    *mode = track->mode;
    return true;
}

bool psx_disc_get_track_start_lba(const PsxDiscImage *disc,
                                  uint8_t track_number, size_t *lba)
{
    if (!disc || !disc->mounted || !lba || track_number == 0u)
        return false;
    for (unsigned i = 0u; i < disc->track_count; ++i) {
        if (disc->tracks[i].number == track_number) {
            *lba = disc->tracks[i].index01_lba;
            return true;
        }
    }
    return false;
}

bool psx_disc_read_audio_sector(const PsxDiscImage *disc, size_t lba,
                                uint8_t destination[2352u])
{
    const PsxDiscTrack *track = find_track(disc, lba);
    if (!track || !destination || track->mode != PSX_DISC_AUDIO_2352 ||
        disc->files[track->file_index].sector_size != 2352u)
        return false;
    return read_track_source(disc, track, lba, destination, 2352u);
}

bool psx_disc_get_track_position(const PsxDiscImage *disc, size_t lba,
                                uint8_t *track_number, uint8_t *index_number,
                                size_t *relative_frames,
                                size_t *absolute_frames)
{
    const PsxDiscTrack *track = find_track(disc, lba);
    if (!track || !track_number || !index_number ||
        !relative_frames || !absolute_frames ||
        disc->first_sector > SIZE_MAX - lba ||
        disc->first_sector + lba > SIZE_MAX - 150u)
        return false;
    *track_number = track->number;
    if (lba < track->index01_lba) {
        *index_number = 0u;
        *relative_frames = track->index01_lba - lba;
    } else {
        *index_number = 1u;
        *relative_frames = lba - track->index01_lba;
    }
    *absolute_frames = disc->first_sector + lba + 150u;
    return true;
}

bool psx_disc_read_sector_info(const PsxDiscImage *disc, size_t lba,
                               uint8_t header[4], uint8_t subheader[4])
{
    uint8_t sector[2352];
    const PsxDiscTrack *track = find_track(disc, lba);
    const PsxDiscFile *file;
    if (!track || !header || track->file_index >= disc->file_count)
        return false;
    file = &disc->files[track->file_index];
    if ((track->mode == PSX_DISC_MODE1_2048 &&
         (file->sector_size != 2048u || track->user_data_offset != 0u)) ||
        (track->mode == PSX_DISC_MODE1_2352 &&
         (file->sector_size != 2352u || track->user_data_offset != 16u)) ||
        (track->mode == PSX_DISC_MODE2_2352 &&
         (file->sector_size != 2352u || track->user_data_offset != 24u)) ||
        (track->mode != PSX_DISC_MODE1_2048 &&
         track->mode != PSX_DISC_MODE1_2352 &&
         track->mode != PSX_DISC_MODE2_2352))
        return false;

    if (track->mode == PSX_DISC_MODE1_2048) {
        size_t absolute_frame;
        unsigned minute, second, frame;
        if (disc->first_sector > SIZE_MAX - lba ||
            disc->first_sector + lba > SIZE_MAX - 150u) return false;
        absolute_frame = disc->first_sector + lba + 150u;
        minute = (unsigned)(absolute_frame / (60u * 75u));
        second = (unsigned)((absolute_frame / 75u) % 60u);
        frame = (unsigned)(absolute_frame % 75u);
        if (minute > 99u) return false;
        header[0] = (uint8_t)(((minute / 10u) << 4u) | (minute % 10u));
        header[1] = (uint8_t)(((second / 10u) << 4u) | (second % 10u));
        header[2] = (uint8_t)(((frame / 10u) << 4u) | (frame % 10u));
        header[3] = 1u;
        if (subheader) memset(subheader, 0, 4u);
        return true;
    }

    if (!read_track_source(disc, track, lba, sector, 2352u) ||
        sector[0] != 0x00u || sector[11] != 0x00u ||
        sector[1] != 0xffu || sector[10] != 0xffu)
        return false;
    for (unsigned i = 2u; i < 10u; ++i)
        if (sector[i] != 0xffu) return false;
    if (sector[15] != (track->mode == PSX_DISC_MODE1_2352 ? 1u : 2u))
        return false;
    memcpy(header, sector + 12u, 4u);
    if (subheader) {
        if (track->mode == PSX_DISC_MODE2_2352) {
            if (memcmp(sector + 16u, sector + 20u, 4u) != 0)
                return false;
            memcpy(subheader, sector + 16u, 4u);
        } else {
            memset(subheader, 0, 4u);
        }
    }
    return true;
}

bool psx_disc_read_sector(const PsxDiscImage *disc, size_t lba,
                          uint8_t destination[PSX_DISC_SECTOR_DATA_SIZE])
{
    const PsxDiscTrack *track = find_track(disc, lba);
    const PsxDiscFile *file;
    uint8_t sector[2352];

    if (!track || !destination || track->file_index >= disc->file_count ||
        track->mode == PSX_DISC_AUDIO_2352)
        return false;
    file = &disc->files[track->file_index];
    if ((track->mode == PSX_DISC_MODE1_2048 &&
         (file->sector_size != 2048u || track->user_data_offset != 0u)) ||
        (track->mode == PSX_DISC_MODE1_2352 &&
         (file->sector_size != 2352u || track->user_data_offset != 16u)) ||
        (track->mode == PSX_DISC_MODE2_2352 &&
         (file->sector_size != 2352u || track->user_data_offset != 24u)) ||
        (track->mode != PSX_DISC_MODE1_2048 &&
         track->mode != PSX_DISC_MODE1_2352 &&
         track->mode != PSX_DISC_MODE2_2352) ||
        !read_track_source(disc, track, lba, sector, file->sector_size))
        return false;
    if (track->mode == PSX_DISC_MODE1_2048) {
        memcpy(destination, sector, PSX_DISC_SECTOR_DATA_SIZE);
        return true;
    }

    if (sector[0] != 0x00u || sector[11] != 0x00u ||
        sector[1] != 0xffu || sector[10] != 0xffu)
        return false;
    for (unsigned i = 2u; i < 10u; ++i)
        if (sector[i] != 0xffu) return false;
    if ((track->mode == PSX_DISC_MODE1_2352 && sector[15] != 1u) ||
        (track->mode == PSX_DISC_MODE2_2352 && sector[15] != 2u))
        return false;
    if (track->mode == PSX_DISC_MODE2_2352 &&
        (memcmp(sector + 16u, sector + 20u, 4u) != 0 ||
         (sector[18] & 0x20u) != 0u))
        return false; /* XA Form 2 does not contain 2048 user bytes. */
    memcpy(destination, sector + track->user_data_offset,
           PSX_DISC_SECTOR_DATA_SIZE);
    return true;
}

bool psx_disc_read_sector_form2_ex(
    const PsxDiscImage *disc, size_t lba,
    uint8_t destination[PSX_DISC_SECTOR_FORM2_DATA_SIZE],
    PsxDiscXaSubheader *subheader)
{
    const PsxDiscTrack *track = find_track(disc, lba);
    uint8_t sector[2352];

    if (!track || !destination || track->file_index >= disc->file_count ||
        track->mode != PSX_DISC_MODE2_2352 ||
        disc->files[track->file_index].sector_size != 2352u ||
        track->user_data_offset != 24u ||
        !read_track_source(disc, track, lba, sector, 2352u))
        return false;
    if (sector[0] != 0x00u || sector[11] != 0x00u ||
        sector[1] != 0xffu || sector[10] != 0xffu)
        return false;
    for (unsigned i = 2u; i < 10u; ++i)
        if (sector[i] != 0xffu) return false;
    if (sector[15] != 2u ||
        memcmp(sector + 16u, sector + 20u, 4u) != 0 ||
        (sector[18] & 0x20u) == 0u)
        return false;

    memcpy(destination, sector + 24u, PSX_DISC_SECTOR_FORM2_DATA_SIZE);
    if (subheader) {
        subheader->file = sector[16];
        subheader->channel = sector[17];
        subheader->submode = sector[18];
        subheader->coding = sector[19];
    }
    return true;
}

bool psx_disc_read_sector_form2(
    const PsxDiscImage *disc, size_t lba,
    uint8_t destination[PSX_DISC_SECTOR_FORM2_DATA_SIZE])
{
    return psx_disc_read_sector_form2_ex(disc, lba, destination, NULL);
}


bool psx_disc_xa_audio_format(const PsxDiscXaSubheader *subheader,
                              PsxDiscXaAudioFormat *format)
{
    unsigned rate_code, depth_code;

    if (!subheader || !format ||
        (subheader->submode & 0x04u) == 0u ||
        (subheader->submode & 0x20u) == 0u)
        return false;

    /* XA coding byte: bit 0 stereo, bit 2 rate, bit 4 depth,
     * bit 6 emphasis. Bits 1, 3, 5 and 7 are reserved. */
    if ((subheader->coding & 0xaau) != 0u)
        return false;
    rate_code = (unsigned)((subheader->coding >> 2u) & 0x03u);
    depth_code = (unsigned)((subheader->coding >> 4u) & 0x03u);
    if (rate_code > 1u || depth_code > 1u)
        return false;

    format->sample_rate_hz = rate_code == 0u ? 37800u : 18900u;
    format->channels = (subheader->coding & 0x01u) != 0u ? 2u : 1u;
    format->bits_per_sample = depth_code == 0u ? 4u : 8u;
    format->emphasis = (subheader->coding & 0x40u) != 0u;
    return true;
}

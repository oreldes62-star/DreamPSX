#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dreampsx/disc_image.h"

static bool memory_reader(void *context, size_t offset,
                          void *destination, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)context;
    if (!bytes || offset > 3u * 2048u ||
        length > 3u * 2048u - offset) return false;
    memcpy(destination, bytes + offset, length);
    return true;
}

static void make_raw(uint8_t *sector, uint8_t mode, uint8_t seed)
{
    memset(sector, 0, 2352u);
    for (unsigned i = 1u; i <= 10u; ++i) sector[i] = 0xffu;
    sector[15] = mode;
    if (mode == 2u) {
        sector[16] = 1u; sector[17] = 2u;
        sector[18] = 0u; sector[19] = 4u;
        memcpy(sector + 20u, sector + 16u, 4u);
    }
    for (unsigned i = 0u; i < 2048u; ++i)
        sector[(mode == 1u ? 16u : 24u) + i] = (uint8_t)(seed + i);
}

int main(void)
{
    static uint8_t raw[4u * 2352u];
    static uint8_t plain[3u * 2048u];
    uint8_t output[2048];
    uint8_t form2_output[PSX_DISC_SECTOR_FORM2_DATA_SIZE];
    PsxDiscImage disc;
    PsxDiscXaSubheader xa_info;
    PsxDiscXaAudioFormat xa_format;
    const char cue1[] =
        "FILE \"game.bin\" BINARY\r\n"
        "  TRACK 01 MODE1/2352\r\n"
        "    INDEX 01 00:00:01\r\n";
    const char cue2[] =
        "FILE \"game.bin\" BINARY\n"
        "TRACK 01 MODE2/2352\n"
        "INDEX 01 00:00:00\n";
    const char cue3[] =
        "FILE \"game.iso\" BINARY\n"
        "TRACK 01 MODE1/2048\n"
        "INDEX 01 00:00:00\n";
    const char cue_with_pregap[] =
        "FILE \"game.bin\" BINARY\n"
        "TRACK 01 MODE1/2352\n"
        "INDEX 00 00:00:00\n"
        "INDEX 01 00:00:01\n";
    const char cue_bad_index_order[] =
        "FILE \"game.bin\" BINARY\n"
        "TRACK 01 MODE1/2352\n"
        "INDEX 00 00:00:02\n"
        "INDEX 01 00:00:01\n";
    const char cue_two_tracks[] =
        "FILE \"game.bin\" BINARY\n"
        "TRACK 01 MODE1/2352\n"
        "INDEX 01 00:00:00\n"
        "TRACK 02 MODE2/2352\n"
        "INDEX 00 00:00:02\n"
        "INDEX 01 00:00:03\n";
    const char cue_data_audio[] =
        "FILE \"mixed.bin\" BINARY\n"
        "TRACK 01 MODE1/2352\n"
        "INDEX 01 00:00:00\n"
        "TRACK 02 AUDIO\n"
        "INDEX 01 00:00:02\n";

    make_raw(raw, 1u, 0x10u);
    make_raw(raw + 2352u, 1u, 0x20u);
    make_raw(raw + 4704u, 1u, 0x30u);
    make_raw(raw + 7056u, 2u, 0x40u);
    assert(psx_disc_mount_cue(&disc, cue1, sizeof(cue1) - 1u,
                              raw, sizeof(raw)));
    assert(disc.first_sector == 1u && disc.sector_count == 3u);
    assert(disc.file_count == 1u && disc.files[0].source == raw);
    assert(disc.tracks[0].file_index == 0u &&
           disc.tracks[0].source_start_sector == 1u);
    assert(psx_disc_read_sector(&disc, 0u, output));
    assert(output[0] == 0x20u && output[2047] == (uint8_t)(0x20u + 2047u));
    assert(!psx_disc_read_sector(&disc, 3u, output));
    /* Real CUE sheets commonly declare INDEX 00 before INDEX 01.
     * The mounted data-track origin must remain INDEX 01, excluding pregap. */
    assert(psx_disc_mount_cue(&disc, cue_with_pregap,
                              sizeof(cue_with_pregap) - 1u,
                              raw, sizeof(raw)));
    assert(disc.first_sector == 1u && disc.sector_count == 3u);
    assert(psx_disc_read_sector(&disc, 0u, output));
    assert(output[0] == 0x20u);
    {
        PsxDiscImage damaged = disc;
        damaged.user_data_offset = UINT16_MAX;
        damaged.tracks[0].user_data_offset = UINT16_MAX;
        assert(!psx_disc_read_sector(&damaged, 0u, output));
        damaged = disc;
        damaged.source = NULL;
        damaged.files[0].source = NULL;
        assert(!psx_disc_read_sector(&damaged, 0u, output));
        damaged = disc;
        damaged.sector_count = SIZE_MAX;
        assert(!psx_disc_read_sector(&damaged, 0u, output));
        damaged = disc;
        damaged.mode = (PsxDiscTrackMode)99;
        damaged.tracks[0].mode = (PsxDiscTrackMode)99;
        assert(!psx_disc_read_sector(&damaged, 0u, output));
    }
    assert(!psx_disc_mount_cue(&disc, cue_bad_index_order,
                               sizeof(cue_bad_index_order) - 1u,
                               raw, sizeof(raw)));
    /* Two sequential data tracks share one raw BIN layout. INDEX 00 on
     * track 02 belongs to that track's pregap; INDEX 01 starts its program. */
    assert(psx_disc_mount_cue(&disc, cue_two_tracks,
                              sizeof(cue_two_tracks) - 1u,
                              raw, sizeof(raw)));
    assert(disc.track_count == 2u && disc.sector_count == 4u);
    assert(disc.tracks[0].number == 1u &&
           disc.tracks[0].start_lba == 0u &&
           disc.tracks[0].end_lba == 2u &&
           disc.tracks[0].file_index == 0u &&
           disc.tracks[0].source_start_sector == 0u);
    assert(disc.tracks[1].number == 2u &&
           disc.tracks[1].start_lba == 2u &&
           disc.tracks[1].index01_lba == 3u &&
           disc.tracks[1].end_lba == 4u &&
           disc.tracks[1].file_index == 0u &&
           disc.tracks[1].source_start_sector == 2u);
    assert(psx_disc_read_sector(&disc, 3u, output));
    assert(output[0] == 0x40u);
    {
        uint8_t track_number, index_number;
        size_t relative_frames, absolute_frames;
        assert(psx_disc_get_track_position(&disc, 2u, &track_number,
                                           &index_number, &relative_frames,
                                           &absolute_frames));
        assert(track_number == 2u && index_number == 0u);
        assert(relative_frames == 1u && absolute_frames == 152u);
        assert(psx_disc_get_track_position(&disc, 3u, &track_number,
                                           &index_number, &relative_frames,
                                           &absolute_frames));
        assert(track_number == 2u && index_number == 1u);
        assert(relative_frames == 0u && absolute_frames == 153u);
        assert(!psx_disc_get_track_position(&disc, 4u, &track_number,
                                            &index_number, &relative_frames,
                                            &absolute_frames));
    }
    psx_disc_unmount(&disc);
    /* Mixed MODE1 data + CDDA track: raw audio sectors stay byte-exact and
     * are never exposed as 2048-byte user-data sectors. */
    memset(raw + 4704u, 0x7bu, 2u * 2352u);
    assert(psx_disc_mount_cue(&disc, cue_data_audio,
                              sizeof(cue_data_audio) - 1u,
                              raw, sizeof(raw)));
    {
        PsxDiscTrackMode mode;
        uint8_t audio_sector[2352u];
        assert(disc.track_count == 2u);
        assert(psx_disc_get_track_mode(&disc, 2u, &mode));
        assert(mode == PSX_DISC_AUDIO_2352);
        assert(psx_disc_read_audio_sector(&disc, 2u, audio_sector));
        assert(audio_sector[0] == 0x7bu && audio_sector[2351] == 0x7bu);
        assert(!psx_disc_read_sector(&disc, 2u, output));
        assert(!psx_disc_read_audio_sector(&disc, 0u, audio_sector));
    }
    psx_disc_unmount(&disc);
    assert(!disc.mounted);

    make_raw(raw, 2u, 0x50u);
    assert(psx_disc_mount_cue(&disc, cue2, sizeof(cue2) - 1u,
                              raw, 2352u));
    assert(psx_disc_read_sector(&disc, 0u, output));
    assert(output[0] == 0x50u);
    raw[18] = 0x20u; /* XA Form 2 is not a 2048-byte Form 1 sector. */
    for (unsigned i = 0u; i < PSX_DISC_SECTOR_FORM2_DATA_SIZE; ++i)
        raw[24u + i] = (uint8_t)(0x80u + i);
    memcpy(raw + 20u, raw + 16u, 4u);
    assert(!psx_disc_read_sector(&disc, 0u, output));
    assert(psx_disc_read_sector_form2_ex(&disc, 0u, form2_output, &xa_info));
    assert(xa_info.file == 1u && xa_info.channel == 2u);
    assert(xa_info.submode == 0x20u && xa_info.coding == 4u);
    assert(!psx_disc_xa_audio_format(&xa_info, &xa_format));
    xa_info.submode |= 0x04u;
    assert(psx_disc_xa_audio_format(&xa_info, &xa_format));
    assert(xa_format.sample_rate_hz == 18900u);
    assert(xa_format.channels == 1u && xa_format.bits_per_sample == 4u);
    xa_info.coding = 0x11u; /* Stereo, 37.8 kHz, 8-bit. */
    assert(psx_disc_xa_audio_format(&xa_info, &xa_format));
    assert(xa_format.sample_rate_hz == 37800u);
    assert(xa_format.channels == 2u && xa_format.bits_per_sample == 8u);
    xa_info.coding = 0x51u; /* Emphasis is defined, not a reserved bit. */
    assert(psx_disc_xa_audio_format(&xa_info, &xa_format));
    assert(xa_format.emphasis);
    xa_info.coding = 0x08u; /* Reserved/unsupported rate encoding. */
    assert(!psx_disc_xa_audio_format(&xa_info, &xa_format));
    assert(form2_output[0] == 0x80u);
    assert(form2_output[2323] == (uint8_t)(0x80u + 2323u));
    raw[20] ^= 1u; /* Duplicated XA subheader must match. */
    assert(!psx_disc_read_sector_form2(&disc, 0u, form2_output));
    raw[20] ^= 1u;
    raw[18] = 0u; /* Form 1 must not pass the Form 2 reader. */
    assert(!psx_disc_read_sector_form2(&disc, 0u, form2_output));
    assert(!psx_disc_read_sector_form2(NULL, 0u, form2_output));
    assert(!psx_disc_read_sector_form2(&disc, 1u, form2_output));

    memset(plain, 0xa5, sizeof(plain));
    assert(psx_disc_mount_cue(&disc, cue3, sizeof(cue3) - 1u,
                              plain, sizeof(plain)));
    assert(psx_disc_read_sector(&disc, 2u, output));
    assert(output[0] == 0xa5u);
    psx_disc_unmount(&disc);
    assert(psx_disc_mount_cue_reader(&disc, cue3, sizeof(cue3) - 1u,
                                     sizeof(plain), memory_reader, plain));
    assert(disc.source == NULL && disc.read_at == memory_reader);
    assert(psx_disc_read_sector(&disc, 1u, output));
    assert(output[0] == 0xa5u && output[2047] == 0xa5u);
    assert(!psx_disc_read_sector(&disc, 3u, output));
    psx_disc_unmount(&disc);
    assert(!psx_disc_mount_cue(&disc, cue1, sizeof(cue1) - 1u,
                               raw, 2353u));
    {
        static const char multi_file_cue[] =
            "FILE \"a.bin\" BINARY\nFILE \"b.bin\" BINARY\n"
            "TRACK 01 MODE1/2048\nINDEX 01 00:00:00\n";
        assert(!psx_disc_mount_cue(&disc, multi_file_cue,
                                   sizeof(multi_file_cue) - 1u,
                                   plain, sizeof(plain)));
    }

    {
        static const char empty_file_cue[] =
            "FILE \"unused.bin\" BINARY\n"
            "FILE \"game.iso\" BINARY\n"
            "TRACK 01 MODE1/2048\n"
            "INDEX 01 00:00:00\n";
        const PsxDiscFileSource sources[] = {
            {"unused.bin", plain, sizeof(plain), NULL, NULL},
            {"game.iso", plain, sizeof(plain), NULL, NULL}
        };
        /* Reject declared source files that are not referenced by any track. */
        assert(!psx_disc_mount_cue_files(&disc, empty_file_cue,
                                         sizeof(empty_file_cue) - 1u,
                                         sources, 2u));
        assert(!disc.mounted && disc.file_count == 0u);
    }

    {
        static uint8_t second_raw[2u * 2352u];
        static uint8_t second_plain[2u * 2048u];
        static const char multi_cue[] =
            "FILE \"first.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n"
            "FILE \"second.iso\" BINARY\n"
            "TRACK 02 MODE1/2048\n"
            "INDEX 01 00:00:00\n";
        const PsxDiscFileSource sources[] = {
            {"first.bin", second_raw, sizeof(second_raw), NULL, NULL},
            {"second.iso", second_plain, sizeof(second_plain), NULL, NULL}
        };
        make_raw(second_raw, 1u, 0x61u);
        make_raw(second_raw + 2352u, 1u, 0x62u);
        /* The first file is raw 2352-byte sectors; the second is 2048-byte ISO. */
        assert(psx_disc_mount_cue_files(&disc, multi_cue,
                                        sizeof(multi_cue) - 1u,
                                        sources, 2u));
        assert(disc.file_count == 2u && disc.track_count == 2u);
        assert(disc.tracks[0].file_index == 0u &&
               disc.tracks[0].source_start_sector == 0u);
        assert(disc.tracks[1].file_index == 1u &&
               disc.tracks[1].source_start_sector == 0u &&
               disc.tracks[1].start_lba == 2u);
        assert(psx_disc_read_sector(&disc, 0u, output));
        assert(output[0] == 0x61u);
        assert(psx_disc_read_sector(&disc, 2u, output));
        assert(output[0] == 0u);
        psx_disc_unmount(&disc);
    }

    /* INDEX 00 pregap on a track in a new FILE remains part of the
       logical disc timeline, while INDEX 01 marks the playable program. */
    {
        static uint8_t first_file[2352u];
        static uint8_t second_file[3u * 2352u];
        static const char pregap_cue[] =
            "FILE \"first.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n"
            "FILE \"second.bin\" BINARY\n"
            "TRACK 02 MODE1/2352\n"
            "INDEX 00 00:00:00\n"
            "INDEX 01 00:00:02\n";
        const PsxDiscFileSource sources[] = {
            {"first.bin", first_file, sizeof(first_file), NULL, NULL},
            {"second.bin", second_file, sizeof(second_file), NULL, NULL}
        };
        uint8_t track_number = 0u, index_number = 0xffu;
        size_t relative = 0u, absolute = 0u;

        make_raw(first_file, 1u, 0x21u);
        make_raw(second_file, 1u, 0x31u);
        make_raw(second_file + 2352u, 1u, 0x32u);
        make_raw(second_file + 4704u, 1u, 0x33u);
        assert(psx_disc_mount_cue_files(&disc, pregap_cue,
                                        sizeof(pregap_cue) - 1u,
                                        sources, 2u));
        assert(disc.sector_count == 4u);
        assert(disc.tracks[1].start_lba == 1u &&
               disc.tracks[1].index01_lba == 3u);
        assert(psx_disc_read_sector(&disc, 1u, output));
        assert(output[0] == 0x31u);
        assert(psx_disc_read_sector(&disc, 3u, output));
        assert(output[0] == 0x33u);
        assert(psx_disc_get_track_position(&disc, 1u, &track_number,
                                           &index_number, &relative,
                                           &absolute));
        assert(track_number == 2u && index_number == 0u &&
               relative == 2u && absolute == 151u);
        assert(psx_disc_get_track_position(&disc, 3u, &track_number,
                                           &index_number, &relative,
                                           &absolute));
        assert(track_number == 2u && index_number == 1u &&
               relative == 0u && absolute == 153u);
        psx_disc_unmount(&disc);
    }

    /* Multi-file layout also routes XA Form 2 and raw CDDA reads to their
       own physical sources, not just ordinary 2048-byte data sectors. */
    {
        static uint8_t first_iso[2048u];
        static uint8_t xa_file[2352u];
        static uint8_t audio_file[2352u];
        static const char cue[] =
            "FILE \"data.iso\" BINARY\n"
            "TRACK 01 MODE1/2048\n"
            "INDEX 01 00:00:00\n"
            "FILE \"xa.bin\" BINARY\n"
            "TRACK 02 MODE2/2352\n"
            "INDEX 01 00:00:00\n"
            "FILE \"audio.bin\" BINARY\n"
            "TRACK 03 AUDIO\n"
            "INDEX 01 00:00:00\n";
        const PsxDiscFileSource sources[] = {
            {"data.iso", first_iso, sizeof(first_iso), NULL, NULL},
            {"xa.bin", xa_file, sizeof(xa_file), NULL, NULL},
            {"audio.bin", audio_file, sizeof(audio_file), NULL, NULL}
        };
        uint8_t form2[PSX_DISC_SECTOR_FORM2_DATA_SIZE];
        uint8_t audio[2352u];
        PsxDiscXaSubheader info;

        memset(first_iso, 0x31, sizeof(first_iso));
        make_raw(xa_file, 2u, 0x72u);
        xa_file[18] = 0x20u; /* XA Form 2 */
        memcpy(xa_file + 20u, xa_file + 16u, 4u);
        memset(audio_file, 0x9cu, sizeof(audio_file));

        assert(psx_disc_mount_cue_files(&disc, cue, sizeof(cue) - 1u,
                                        sources, 3u));
        assert(disc.track_count == 3u && disc.file_count == 3u);
        assert(psx_disc_read_sector(&disc, 0u, output));
        assert(output[0] == 0x31u);
        assert(psx_disc_read_sector_form2_ex(&disc, 1u, form2, &info));
        assert(info.submode == 0x20u && form2[0] == 0x72u);
        assert(psx_disc_read_audio_sector(&disc, 2u, audio));
        assert(audio[0] == 0x9cu && audio[2351] == 0x9cu);
        psx_disc_unmount(&disc);
    }


    /* Reject ambiguous or incomplete multi-file CUE source declarations. */
    {
        static uint8_t source_data[2048u];
        static const char unknown_file_cue[] =
            "FILE \"missing.bin\" BINARY\\n"
            "TRACK 01 MODE1/2048\\n"
            "INDEX 01 00:00:00\\n";
        static const char duplicate_file_cue[] =
            "FILE \"source.bin\" BINARY\\n"
            "TRACK 01 MODE1/2048\\n"
            "INDEX 01 00:00:00\\n"
            "FILE \"source.bin\" BINARY\\n"
            "TRACK 02 MODE1/2048\\n"
            "INDEX 01 00:00:00\\n";
        static const char undeclared_file_cue[] =
            "FILE \"source.bin\" BINARY\\n"
            "TRACK 01 MODE1/2048\\n"
            "INDEX 01 00:00:00\\n";
        const PsxDiscFileSource source = {
            "source.bin", source_data, sizeof(source_data), NULL, NULL
        };

        assert(!psx_disc_mount_cue_files(
            &disc, unknown_file_cue, sizeof(unknown_file_cue) - 1u,
            &source, 1u));
        assert(!disc.mounted);
        assert(!psx_disc_mount_cue_files(
            &disc, duplicate_file_cue, sizeof(duplicate_file_cue) - 1u,
            &source, 1u));
        assert(!disc.mounted);
        assert(!psx_disc_mount_cue_files(
            &disc, undeclared_file_cue, sizeof(undeclared_file_cue) - 1u,
            &source, 2u));
        assert(!disc.mounted);
    }

    puts("disc image tests passed");
    return 0;
}

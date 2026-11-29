#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dreampsx/cdrom.h"

static void select_bank(PsxCdrom *cdrom, uint8_t bank)
{
    assert(psx_cdrom_write8(cdrom, PSX_CDROM_BASE_ADDR, bank));
}

static void acknowledge(PsxCdrom *cdrom, uint8_t flags)
{
    select_bank(cdrom, 1u);
    assert(psx_cdrom_write8(cdrom, PSX_CDROM_BASE_ADDR + 3u, flags));
    select_bank(cdrom, 0u);
}

typedef struct { size_t reads; } ReaderState;
static bool cdrom_reader(void *context, size_t offset, uint8_t *destination, size_t size)
{
    ReaderState *state = (ReaderState *)context;
    if (!state || !destination || offset > 4096u || size > 4096u - offset) return false;
    ++state->reads;
    for (size_t i = 0u; i < size; ++i) destination[i] = (uint8_t)(0x5au + ((offset + i) & 0xffu));
    return true;
}
int main(void)
{
    PsxCdrom cdrom;
    uint8_t value = 0u;
    static uint8_t iso[PSX_CDROM_SECTOR_SIZE * 2u];
    unsigned i;

    assert(psx_cdrom_init(&cdrom));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR, &value));
    assert((value & 0x18u) == 0x18u); /* parameter FIFO empty and writable */
    assert(!psx_cdrom_irq_output(&cdrom));

    /* Program INT3 enable in bank 1, register 2. */
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x15u));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 0x15u);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
    assert(value == 0xf5u); /* HINTMSK is readable in bank 0. */

    /* Setloc consumes three parameter bytes in FIFO order. */
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x15u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(cdrom.location[0] == 0x00u);
    assert(cdrom.location[1] == 0x02u);
    assert(cdrom.location[2] == 0x15u);
    assert(cdrom.parameter_count == 0u);
    assert(psx_cdrom_irq_output(&cdrom));

    /* Read interrupt flags and the response through their proper banks. */
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
    assert((value & 0x1fu) == 0x04u);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);

    /* Acknowledge INT3; the interrupt output must fall. */
    acknowledge(&cdrom, 0x04u);
    assert(!psx_cdrom_irq_output(&cdrom));

    /* Getstat returns the drive status and raises INT3 again. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x01u));
    assert(psx_cdrom_irq_output(&cdrom));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);

    /* Unknown commands report an error through INT5, not fabricated data. */
    acknowledge(&cdrom, 0x04u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0xffu));
    assert(psx_cdrom_irq_output(&cdrom));
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
    assert((value & 0x1fu) == 0x10u);
    select_bank(&cdrom, 0u);
    acknowledge(&cdrom, 0x10u);

    /* Mount an in-memory ISO, ReadN LBA 0 (00:02:00), then drain its
     * 2048-byte sector through the byte data register when DRQ is enabled. */
    for (i = 0u; i < sizeof(iso); ++i)
        iso[i] = (uint8_t)(((i / PSX_CDROM_SECTOR_SIZE) * 0x40u) +
                          (i & 0xffu));
    /* XA PCM ring wrap and whole-sector overflow are deterministic. */
    {
        PsxCdrom xa_cdrom;
        static uint8_t wrap_stream[4u * 2352u];
        static const char wrap_cue[] =
            "FILE \"wrap.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        int16_t samples_l[PSX_CDROM_XA_PCM_QUEUE_FRAMES];
        int16_t samples_r[PSX_CDROM_XA_PCM_QUEUE_FRAMES];
        size_t frames = 0u;
        uint16_t rate = 0u;

        assert(psx_cdrom_init(&xa_cdrom));
        for (unsigned sector = 0u; sector < 4u; ++sector) {
            uint8_t *raw = wrap_stream + sector * 2352u;
            for (i = 1u; i <= 10u; ++i) raw[i] = 0xffu;
            raw[15] = 2u;
            raw[16] = 1u;
            raw[17] = 2u;
            raw[18] = 0x64u;
            raw[19] = 0x04u;
            memcpy(raw + 20u, raw + 16u, 4u);
            raw[24u + 16u] = 0x71u;
        }
        assert(psx_cdrom_mount_cue(&xa_cdrom, wrap_cue,
                                   sizeof(wrap_cue) - 1u,
                                   wrap_stream, sizeof(wrap_stream)));
        select_bank(&xa_cdrom, 0u);
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 2u, 1u));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0du));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x48u));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&xa_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(xa_cdrom.xa_pcm_count == 4032u);
        assert(psx_cdrom_advance_sector(&xa_cdrom));
        assert(xa_cdrom.xa_pcm_count == 8064u);

        assert(psx_cdrom_read_xa_audio(&xa_cdrom, samples_l, samples_r,
                                       4064u, &frames, &rate));
        assert(frames == 4064u && rate == 18900u);
        assert(xa_cdrom.xa_pcm_count == 4000u);
        assert(psx_cdrom_advance_sector(&xa_cdrom));
        assert(xa_cdrom.xa_pcm_count == 8032u);
        assert(xa_cdrom.xa_pcm_head == 4064u);
        /* Only 160 frames remain: the fourth 4032-frame sector is dropped. */
        assert(psx_cdrom_advance_sector(&xa_cdrom));
        assert(xa_cdrom.xa_pcm_count == 8032u);
        assert(xa_cdrom.xa_dropped_sectors == 1u);
        assert(psx_cdrom_read_xa_audio(&xa_cdrom, samples_l, samples_r,
                                       8032u, &frames, &rate));
        assert(frames == 8032u && rate == 0u);
        assert(xa_cdrom.xa_pcm_count == 0u && xa_cdrom.xa_pcm_head == 0u);
        assert(xa_cdrom.xa_pcm_sample_rate == 0u);
        psx_cdrom_unmount(&xa_cdrom);
    }

    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    assert(!psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso) - 1u));
    acknowledge(&cdrom, 0x10u);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    /* Drain ReadN's immediate status response before probing metadata. */
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.drive_status);
    /* Getparam (0Fh) and GetlocL (10h) use their documented command IDs and
     * return the current ISO sector metadata in FIFO order. */
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0fu));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.drive_status);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.mode);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.xa_filter_file);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.xa_filter_channel);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x10u));
    {
        static const uint8_t expected_locl[8] = {
            0x00u, 0x02u, 0x00u, 0x01u, 0u, 0u, 0u, 0u
        };
        for (i = 0u; i < sizeof(expected_locl); ++i) {
            assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u,
                                   &value));
            assert(value == expected_locl[i]);
        }
    }
    /* GetlocP (11h) returns the synthesized track/index and relative/absolute
     * MSF position for this single-track ISO. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x11u));
    {
        static const uint8_t expected_locp[8] = {
            0x01u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x02u, 0x00u
        };
        for (i = 0u; i < sizeof(expected_locp); ++i) {
            assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u,
                                   &value));
            assert(value == expected_locp[i]);
        }
    }
    acknowledge(&cdrom, 0x04u);
    select_bank(&cdrom, 0u);
    assert((cdrom.request & 0x80u) == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR, &value));
    assert((value & (1u << 6u)) == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 0u); /* RDDATA is gated until BFRD is requested. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
    assert((cdrom.request & 0x80u) != 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR, &value));
    assert((value & (1u << 6u)) != 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 1u);
    for (i = 2u; i < PSX_CDROM_SECTOR_SIZE; ++i)
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == (uint8_t)((PSX_CDROM_SECTOR_SIZE - 1u) & 0xffu));
    assert(cdrom.data_count == 0u);
    assert((cdrom.drive_status & 0x20u) == 0u);
    assert(psx_cdrom_irq_output(&cdrom)); /* INT1 remains latched to ack. */

    /* ReadN remains active: acknowledge prior reasons, then request the next
     * timed sector. The second sector has a distinct byte pattern. */
    select_bank(&cdrom, 0u);
    acknowledge(&cdrom, 0x05u);
    assert(psx_cdrom_advance_sector(&cdrom));
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    assert(psx_cdrom_irq_output(&cdrom));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 0x40u);
    for (i = 1u; i < PSX_CDROM_SECTOR_SIZE; ++i)
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == (uint8_t)(0x40u + 0xffu));
    assert(cdrom.data_count == 0u);
    assert(!psx_cdrom_advance_sector(&cdrom)); /* End of mounted image. */
    assert(!cdrom.read_active);
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
    assert((value & 0x10u) != 0u); /* INT5 reports end-of-image error. */

    /* CD-DA sectors decode as 588 interleaved signed 16-bit stereo frames. */
    {
        static uint8_t audio_raw[2u * PSX_DISC_AUDIO_SECTOR_SIZE];
        static const char audio_cue[] =
            "FILE \"audio.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n"
            "TRACK 02 AUDIO\n"
            "INDEX 01 00:00:01\n";
        int16_t pcm[PSX_CDROM_CDDA_SECTOR_FRAMES * 2u];
        size_t frames = 0u;
        memset(audio_raw, 0, sizeof(audio_raw));
        audio_raw[PSX_DISC_AUDIO_SECTOR_SIZE] = 0x34u;
        audio_raw[PSX_DISC_AUDIO_SECTOR_SIZE + 1u] = 0x12u;
        audio_raw[PSX_DISC_AUDIO_SECTOR_SIZE + 2u] = 0xccu;
        audio_raw[PSX_DISC_AUDIO_SECTOR_SIZE + 3u] = 0xedu;
        assert(psx_cdrom_mount_cue(&cdrom, audio_cue,
                                   sizeof(audio_cue) - 1u,
                                   audio_raw, sizeof(audio_raw)));
        assert(psx_cdrom_read_cdda_sector(&cdrom, 1u, pcm,
                                          PSX_CDROM_CDDA_SECTOR_FRAMES,
                                          &frames));
        assert(frames == PSX_CDROM_CDDA_SECTOR_FRAMES);
        assert(pcm[0] == 0x1234);
        assert(pcm[1] == (int16_t)0xedccu);
        assert(!psx_cdrom_read_cdda_sector(&cdrom, 0u, pcm,
                                           PSX_CDROM_CDDA_SECTOR_FRAMES,
                                           &frames));
        assert(!psx_cdrom_read_cdda_sector(&cdrom, 1u, pcm,
                                           PSX_CDROM_CDDA_SECTOR_FRAMES - 1u,
                                           &frames));
        psx_cdrom_unmount(&cdrom);
    }

    /* A raw MODE1/2352 CUE track now feeds the same ReadN FIFO. */
    {
        static uint8_t raw_track[2352u];
        static const char cue[] =
            "FILE \"disc.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n";
        uint32_t word = 0u;
        memset(raw_track, 0, sizeof(raw_track));
        for (i = 1u; i <= 10u; ++i) raw_track[i] = 0xffu;
        raw_track[15] = 1u;
        raw_track[16] = 0x11u;
        raw_track[17] = 0x22u;
        raw_track[18] = 0x33u;
        raw_track[19] = 0x44u;
        assert(psx_cdrom_mount_cue(&cdrom, cue, sizeof(cue) - 1u,
                                   raw_track, sizeof(raw_track)));
        assert(cdrom.disc.mounted && cdrom.iso_data == NULL);
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        select_bank(&cdrom, 2u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
        assert(psx_cdrom_read_data32(&cdrom, &word));
        assert(word == 0x44332211u);
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 4u);
        psx_cdrom_unmount(&cdrom);
        assert(!cdrom.disc.mounted && cdrom.iso_data == NULL);
    }

    /* A second data track is mapped to its own source range and GetlocP
     * reports the actual track number and track-relative position. */
    {
        static uint8_t multi_track_raw[4u * 2352u];
        static const char multi_track_cue[] =
            "FILE \"multi.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n"
            "TRACK 02 MODE2/2352\n"
            "INDEX 01 00:00:02\n";
        memset(multi_track_raw, 0, sizeof(multi_track_raw));
        for (i = 0u; i < 2u; ++i) {
            uint8_t *sector = multi_track_raw + i * 2352u;
            for (unsigned j = 1u; j <= 10u; ++j) sector[j] = 0xffu;
            sector[15] = 1u;
            sector[16] = (uint8_t)(0x10u + i);
        }
        for (i = 2u; i < 4u; ++i) {
            uint8_t *sector = multi_track_raw + i * 2352u;
            for (unsigned j = 1u; j <= 10u; ++j) sector[j] = 0xffu;
            sector[15] = 2u;
            sector[16] = 1u; sector[17] = 0u;
            sector[18] = 0x20u; sector[19] = 0u;
            memcpy(sector + 20u, sector + 16u, 4u);
            sector[24] = (uint8_t)(0x70u + i);
        }
        assert(psx_cdrom_mount_cue(&cdrom, multi_track_cue,
                                   sizeof(multi_track_cue) - 1u,
                                   multi_track_raw, sizeof(multi_track_raw)));
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(value == cdrom.drive_status); /* Setloc response */
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(value == cdrom.drive_status); /* ReadN response */
        assert(cdrom.data_count == PSX_DISC_SECTOR_FORM2_DATA_SIZE);
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
        assert(value == 0x72u);
        /* Drain remaining sector bytes before issuing metadata commands. */
        for (i = 1u; i < PSX_DISC_SECTOR_FORM2_DATA_SIZE; ++i)
            assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x11u));
        {
            static const uint8_t expected_multi_locp[8] = {
                0x02u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x02u, 0x02u
            };
            for (i = 0u; i < sizeof(expected_multi_locp); ++i) {
                assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u,
                                       &value));
                assert(value == expected_multi_locp[i]);
            }
        }
        /* GetlocL reports the mode and XA subheader from track 2, not
         * the first track's MODE1 format. */
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x10u));
        {
            static const uint8_t expected_multi_locl[8] = {
                0x00u, 0x02u, 0x02u, 0x02u, 0x01u, 0x00u, 0x20u, 0x00u
            };
            for (i = 0u; i < sizeof(expected_multi_locl); ++i) {
                assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u,
                                       &value));
                assert(value == expected_multi_locl[i]);
            }
        }
        /* Seek completion must also retain track 2's MODE2 metadata. */
        select_bank(&cdrom, 0u);
        acknowledge(&cdrom, 0x04u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(value == cdrom.drive_status); /* Setloc response */
        acknowledge(&cdrom, 0x04u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x15u));
        assert(cdrom.pending_command == 0x15u);
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_SEEK_APPROX_CYCLES);
        assert(cdrom.pending_command == 0u);
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(cdrom.current_sector_valid && cdrom.current_sector_mode == 2u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x10u));
        {
            static const uint8_t seek_track2_locl[8] = {
                0x00u, 0x02u, 0x02u, 0x02u, 0x01u, 0x00u, 0x20u, 0x00u
            };
            for (i = 0u; i < sizeof(seek_track2_locl); ++i) {
                assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u,
                                       &value));
                assert(value == seek_track2_locl[i]);
            }
        }
        psx_cdrom_unmount(&cdrom);
    }

    /* MODE2/XA Form2 sectors expose all 2324 payload bytes to the
     * existing byte/word data FIFO, without truncating to 2048 bytes. */
    {
        static uint8_t xa_track[2352u];
        static const char xa_cue[] =
            "FILE \"xa.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        uint32_t word = 0u;
        PsxDiscXaAudioFormat xa_format;
        memset(xa_track, 0, sizeof(xa_track));
        for (i = 1u; i <= 10u; ++i) xa_track[i] = 0xffu;
        xa_track[15] = 2u;
        xa_track[16] = 1u; xa_track[17] = 2u;
        xa_track[18] = 0x24u; xa_track[19] = 4u;
        memcpy(xa_track + 20u, xa_track + 16u, 4u);
        for (i = 0u; i < PSX_DISC_SECTOR_FORM2_DATA_SIZE; ++i)
            xa_track[24u + i] = (uint8_t)(0x60u + i);
        assert(psx_cdrom_mount_cue(&cdrom, xa_cue, sizeof(xa_cue) - 1u,
                                   xa_track, sizeof(xa_track)));
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == PSX_DISC_SECTOR_FORM2_DATA_SIZE);
        assert(cdrom.xa_subheader_valid);
        assert(cdrom.xa_subheader.file == 1u);
        assert(cdrom.xa_subheader.channel == 2u);
        assert(cdrom.xa_subheader.submode == 0x24u);
        assert(psx_cdrom_get_xa_audio_format(&cdrom, &xa_format));
        assert(xa_format.sample_rate_hz == 18900u);
        assert(xa_format.channels == 1u && xa_format.bits_per_sample == 4u);
        assert(cdrom.xa_subheader.coding == 4u);
        assert(!psx_cdrom_xa_sector_matches_filter(&cdrom));
        /* Setfilter selects the XA file/channel pair from two parameters. */
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 3u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0du));
        assert(!psx_cdrom_xa_sector_matches_filter(&cdrom));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0du));
        assert(psx_cdrom_xa_sector_matches_filter(&cdrom));
        select_bank(&cdrom, 2u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
        assert(psx_cdrom_read_data32(&cdrom, &word));
        assert(word == 0x63626160u);
        assert(cdrom.data_count ==
               PSX_DISC_SECTOR_FORM2_DATA_SIZE - 4u);
        psx_cdrom_unmount(&cdrom);
    }

    /* Filtered-out XA sectors still advance their own decoder history,
     * but must not be appended to the audible PCM queue.
     */
    {
        static uint8_t filtered[2u * 2352u];
        static const char filtered_cue[] =
            "FILE \"filtered.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        size_t stream_slot = PSX_CDROM_XA_STREAM_CONTEXTS;
        int32_t before;
        for (unsigned sector = 0u; sector < 2u; ++sector) {
            uint8_t *raw = filtered + sector * 2352u;
            for (i = 1u; i <= 10u; ++i) raw[i] = 0xffu;
            raw[15] = 2u;
            raw[16] = 1u;
            raw[17] = (uint8_t)(sector == 0u ? 2u : 3u);
            raw[18] = 0x64u;
            raw[19] = 0x04u;
            memcpy(raw + 20u, raw + 16u, 4u);
            memset(raw + 24u, (int)(0x33u + sector * 0x22u),
                   2352u - 24u);
        }
        assert(psx_cdrom_mount_cue(&cdrom, filtered_cue,
            sizeof(filtered_cue) - 1u, filtered, sizeof(filtered)));
        select_bank(&cdrom, 0u);
        /* Enable XA decoding and file/channel filtering; select file 1/channel 2. */
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0du));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x48u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.xa_pcm_count == 2016u);
        assert(psx_cdrom_advance_sector(&cdrom));
        for (size_t slot = 0u; slot < PSX_CDROM_XA_STREAM_CONTEXTS; ++slot) {
            const PsxCdromXaStreamContext *stream = &cdrom.xa_streams[slot];
            if (stream->valid && stream->file == 1u && stream->channel == 3u)
                stream_slot = slot;
        }
        assert(stream_slot < PSX_CDROM_XA_STREAM_CONTEXTS);
        before = cdrom.xa_streams[stream_slot].decoder_state[0].history_1;
        assert(before != 0);
        assert(cdrom.xa_pcm_count == 2016u);
        psx_cdrom_unmount(&cdrom);
    }

    /* Interleaved XA file/channel streams retain independent ADPCM
     * predictor histories, even when the same stream resumes later.
     */
    {
        static uint8_t interleaved[4u * 2352u];
        static const char interleaved_cue[] =
            "FILE \"interleaved.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        int16_t left[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        int16_t right[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        size_t frames = 0u;
        uint16_t rate = 0u;
        size_t a_slot = PSX_CDROM_XA_STREAM_CONTEXTS;
        size_t b_slot = PSX_CDROM_XA_STREAM_CONTEXTS;
        int32_t b_history = 0;
        for (unsigned sector = 0u; sector < 4u; ++sector) {
            uint8_t *raw = interleaved + sector * 2352u;
            for (i = 1u; i <= 10u; ++i) raw[i] = 0xffu;
            raw[15] = 2u;
            raw[16] = 1u;
            raw[17] = (uint8_t)(sector == 1u ? 3u : 2u);
            raw[18] = 0x64u;
            raw[19] = 0x04u;
            memcpy(raw + 20u, raw + 16u, 4u);
            memset(raw + 24u, (int)(0x11u + sector * 0x22u),
                   2352u - 24u);
        }
        assert(psx_cdrom_mount_cue(&cdrom, interleaved_cue,
            sizeof(interleaved_cue) - 1u, interleaved, sizeof(interleaved)));
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x40u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        for (size_t slot = 0u; slot < PSX_CDROM_XA_STREAM_CONTEXTS; ++slot) {
            const PsxCdromXaStreamContext *stream = &cdrom.xa_streams[slot];
            if (stream->valid && stream->file == 1u && stream->channel == 2u)
                a_slot = slot;
        }
        assert(a_slot < PSX_CDROM_XA_STREAM_CONTEXTS);
        {
            const int32_t a_history = cdrom.xa_streams[a_slot].decoder_state[0].history_1;
            assert(psx_cdrom_advance_sector(&cdrom));
            for (size_t slot = 0u; slot < PSX_CDROM_XA_STREAM_CONTEXTS; ++slot) {
                const PsxCdromXaStreamContext *stream = &cdrom.xa_streams[slot];
                if (stream->valid && stream->file == 1u && stream->channel == 3u)
                    b_slot = slot;
            }
            assert(b_slot < PSX_CDROM_XA_STREAM_CONTEXTS);
            b_history = cdrom.xa_streams[b_slot].decoder_state[0].history_1;
            assert(cdrom.xa_streams[a_slot].decoder_state[0].history_1 == a_history);
            /* Queue the third sector while only 128 frames remain: its
             * PCM is dropped, but its predictor history must still advance.
             */
            assert(psx_cdrom_advance_sector(&cdrom));
            assert(cdrom.xa_dropped_sectors == 1u);
            assert(cdrom.xa_streams[a_slot].decoder_state[0].history_1 !=
                   a_history);
            {
                const int32_t after_drop =
                    cdrom.xa_streams[a_slot].decoder_state[0].history_1;
                assert(cdrom.xa_streams[b_slot].valid);
                assert(cdrom.xa_streams[b_slot].decoder_state[0].history_1 ==
                       b_history);
                assert(psx_cdrom_read_xa_audio(&cdrom, left, right,
                    PSX_XA_ADPCM_MAX_SECTOR_SAMPLES * 2u, &frames, &rate));
                assert(frames == 8064u);
                assert(psx_cdrom_advance_sector(&cdrom));
                assert(cdrom.xa_streams[a_slot].decoder_state[0].history_1 !=
                       after_drop);
            }
        }
        psx_cdrom_unmount(&cdrom);
    }

    /* XA audio+realtime sectors are filtered and decoded into the PCM queue. */
    {
        static uint8_t xa_stream[2u * 2352u];
        static const char xa_stream_cue[] =
            "FILE \"stream.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        int16_t left[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        int16_t right[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        size_t frames = 0u;
        uint16_t rate = 0u;

        for (unsigned sector = 0u; sector < 2u; ++sector) {
            uint8_t *raw = xa_stream + sector * 2352u;
            for (i = 1u; i <= 10u; ++i) raw[i] = 0xffu;
            raw[15] = 2u;
            raw[16] = 1u;
            raw[17] = (uint8_t)(sector == 0u ? 2u : 3u);
            raw[18] = 0x64u; /* Form2 + audio + realtime. */
            raw[19] = 0x04u; /* 4-bit, mono, 18.9 kHz. */
            memcpy(raw + 20u, raw + 16u, 4u);
        }
        xa_stream[24u + 16u] = 0x71u;
        xa_stream[2352u + 24u + 16u] = 0x71u;
        assert(psx_cdrom_mount_cue(&cdrom, xa_stream_cue,
                                   sizeof(xa_stream_cue) - 1u,
                                   xa_stream, sizeof(xa_stream)));

        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0du));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x48u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));

        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == 0u); /* Routed to XA, not CPU data FIFO. */
        assert(cdrom.xa_pcm_count == 4032u);
        /* 18.9 kHz means one PCM frame every 1792 PS1 system cycles. */
        psx_cdrom_advance_xa_audio_cycles(&cdrom, 1791u);
        assert(psx_cdrom_read_xa_audio_timed(
            &cdrom, left, right, 8u, &frames, &rate));
        assert(frames == 0u);
        psx_cdrom_advance_xa_audio_cycles(&cdrom, 1u);
        assert(psx_cdrom_read_xa_audio_timed(
            &cdrom, left, right, 8u, &frames, &rate));
        assert(frames == 1u && rate == 18900u);
        assert(left[0] == 4096 && right[0] == 4096);
        psx_cdrom_advance_xa_audio_cycles(&cdrom, 1792u);
        assert(psx_cdrom_read_xa_audio_timed(
            &cdrom, left, right, 8u, &frames, &rate));
        assert(frames == 1u && rate == 18900u);
        assert(psx_cdrom_read_xa_audio(&cdrom, left, right, 64u,
                                       &frames, &rate));
        assert(frames == 64u && rate == 18900u);

        assert(psx_cdrom_read_xa_audio(&cdrom, left, right,
                                       PSX_XA_ADPCM_MAX_SECTOR_SAMPLES,
                                       &frames, &rate));
        assert(frames == 4032u - 66u);
        assert(rate == 0u && cdrom.xa_pcm_count == 0u);
        psx_cdrom_advance_xa_audio_cycles(&cdrom, 1792u);
        assert(cdrom.xa_audio_underrun_frames == 1u);

        /* The next sector has a different channel and is suppressed by the
           active file/channel filter instead of leaking into the CPU FIFO. */
        assert(psx_cdrom_advance_sector(&cdrom));
        assert(cdrom.data_count == 0u && cdrom.xa_pcm_count == 0u);
        assert(psx_cdrom_read_xa_audio(&cdrom, left, right, 8u,
                                       &frames, &rate));
        assert(frames == 0u && rate == 0u);
        psx_cdrom_unmount(&cdrom);
    }

    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    psx_cdrom_reset(&cdrom);
    assert(cdrom.iso_data == iso); /* reset does not eject mounted media */
    assert(!psx_cdrom_irq_output(&cdrom));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR, &value));
    assert((value & 0x18u) == 0x18u);

    /* Setmode selects the drive transfer speed; reset defaults to normal. */
    assert(psx_cdrom_sector_period_cycles(&cdrom) ==
           PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
    assert(cdrom.mode == 0x80u);
    assert(psx_cdrom_sector_period_cycles(&cdrom) ==
           PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES);

    /* Pause acknowledges immediately but completes asynchronously. */
    acknowledge(&cdrom, 0x1fu);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
    assert(cdrom.pending_command == 0x09u);
    assert(cdrom.command_cycles_remaining ==
           PSX_CDROM_PAUSE_DOUBLE_CYCLES);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_PAUSE_DOUBLE_CYCLES - 1u);
    assert(cdrom.pending_command == 0x09u);
    assert((cdrom.interrupt_flags & (1u << 1u)) == 0u);
    psx_cdrom_advance_cycles(&cdrom, 1u);
    assert(cdrom.pending_command == 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) != 0u);

    /* Stop has its own measured completion interval and clears buffered data. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x08u));
    assert(cdrom.pending_command == 0x08u);
    assert(cdrom.command_cycles_remaining ==
           PSX_CDROM_STOP_DOUBLE_CYCLES);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_STOP_DOUBLE_CYCLES);
    assert(cdrom.pending_command == 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert((cdrom.drive_status & 0x02u) == 0u);

    /* Returning to normal speed doubles the sector interval. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
    assert(psx_cdrom_sector_period_cycles(&cdrom) ==
           PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES);
    assert(!psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 4u, &value));
    assert(!psx_cdrom_read8(NULL, PSX_CDROM_BASE_ADDR, &value));

    /* CD-ROM can mount a random-access image and fetch a sector on demand. */
    {
        PsxDiscImage reader_disc;
        ReaderState reader_state = { 0u };
        uint8_t first = 0u;
        psx_cdrom_reset(&cdrom);
        assert(psx_disc_mount_reader(&reader_disc, 4096u, PSX_DISC_MODE1_2048, cdrom_reader, &reader_state));
        assert(psx_cdrom_mount_disc(&cdrom, &reader_disc));
        assert(cdrom.disc.source == NULL && cdrom.disc.read_at != NULL);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(reader_state.reads == 1u);
        select_bank(&cdrom, 2u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &first));
        assert(first == 0x5au);
        assert(reader_state.reads == 1u);
        psx_cdrom_unmount(&cdrom);
    }
    /* CD-ROM interrupt flags are latched independently from their enable
     * mask. Enabling a pending source asserts IRQ; acknowledging one source
     * must leave other pending enabled sources asserted. */
    psx_cdrom_reset(&cdrom);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x01u));
    assert((cdrom.interrupt_flags & (1u << 2u)) != 0u); /* INT3 */
    assert(!psx_cdrom_irq_output(&cdrom));
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u,
                            (1u << 2u) | (1u << 4u)));
    assert(psx_cdrom_irq_output(&cdrom));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0xffu));
    assert((cdrom.interrupt_flags & (1u << 4u)) != 0u); /* INT5 */
    assert(psx_cdrom_irq_output(&cdrom));
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u,
                            (1u << 2u)));
    assert((cdrom.interrupt_flags & (1u << 2u)) == 0u);
    assert((cdrom.interrupt_flags & (1u << 4u)) != 0u);
    assert(psx_cdrom_irq_output(&cdrom));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u,
                            (1u << 4u)));
    assert(!psx_cdrom_irq_output(&cdrom));
    /* Re-enable INT3 after acknowledgement: no stale IRQ may reappear. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u,
                            (1u << 2u)));
    assert(!psx_cdrom_irq_output(&cdrom));

    /* Exercise the response FIFO as a ring: consume part of it, refill
     * across the physical end, then verify byte order and status transitions.
     * Response reads do not acknowledge the independent INT3 latch. */
    psx_cdrom_reset(&cdrom);
    select_bank(&cdrom, 0u);
    for (i = 0u; i < PSX_CDROM_FIFO_CAPACITY / 2u; ++i)
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x01u));
    assert(cdrom.response_count == PSX_CDROM_FIFO_CAPACITY / 2u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR, &value));
    assert((value & (1u << 5u)) != 0u);
    for (i = 0u; i < PSX_CDROM_FIFO_CAPACITY / 2u; ++i) {
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(value == cdrom.drive_status);
    }
    assert(cdrom.response_count == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR, &value));
    assert((value & (1u << 5u)) == 0u);
    for (i = 0u; i < PSX_CDROM_FIFO_CAPACITY; ++i)
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x01u));
    assert(cdrom.response_count == PSX_CDROM_FIFO_CAPACITY);
    for (i = 0u; i < PSX_CDROM_FIFO_CAPACITY; ++i) {
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(value == cdrom.drive_status);
    }
    assert(cdrom.response_count == 0u);

    /* Pause/Stop return an immediate INT3 acknowledgement, then a
     * separate INT2 completion only after their mechanical delay expires. */
    psx_cdrom_reset(&cdrom);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
    assert(cdrom.pending_command == 0x09u);
    assert(cdrom.command_cycles_remaining == PSX_CDROM_PAUSE_NORMAL_CYCLES);
    assert(cdrom.response_count == 1u);
    assert((cdrom.interrupt_flags & (1u << 2u)) != 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) == 0u);
    psx_cdrom_advance_cycles(&cdrom,
                             PSX_CDROM_PAUSE_NORMAL_CYCLES - 1u);
    assert(cdrom.pending_command == 0x09u);
    assert(cdrom.response_count == 1u);
    assert((cdrom.interrupt_flags & (1u << 1u)) == 0u);
    psx_cdrom_advance_cycles(&cdrom, 1u);
    assert(cdrom.pending_command == 0u);
    assert(cdrom.command_cycles_remaining == 0u);
    assert(cdrom.response_count == 2u);
    assert((cdrom.drive_status & 0x02u) != 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0x02u);

    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x08u));
    assert(cdrom.pending_command == 0x08u);
    assert(cdrom.command_cycles_remaining == PSX_CDROM_STOP_NORMAL_CYCLES);
    assert(cdrom.response_count == 1u);
    assert((cdrom.interrupt_flags & (1u << 2u)) != 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) == 0u);
    psx_cdrom_advance_cycles(&cdrom,
                             PSX_CDROM_STOP_NORMAL_CYCLES);
    assert(cdrom.pending_command == 0u);
    assert(cdrom.response_count == 2u);
    assert((cdrom.drive_status & 0x02u) == 0u);
    assert((cdrom.drive_status & 0x20u) == 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);

    /* Pause a real ReadN stream: the motor stops at command completion,
     * but already-buffered sector bytes remain readable. */
    psx_cdrom_reset(&cdrom);
    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(cdrom.read_active && cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
    assert(cdrom.read_active && cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_PAUSE_NORMAL_CYCLES);
    assert(!cdrom.read_active);
    assert((cdrom.drive_status & 0x02u) != 0u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    select_bank(&cdrom, 2u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 0u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 1u);

    /* ReadN resumes the paused stream without reloading the current sector:
     * the unread byte position and buffered payload must remain continuous. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(cdrom.read_active);
    assert(cdrom.data_index == 1u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 1u);
    assert((cdrom.drive_status & 0x02u) == 0u);
    assert((cdrom.drive_status & 0x20u) != 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 1u);
    assert(cdrom.data_index == 2u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 2u);

    /* Stop differs from Pause: it discards the remaining sector and clears
     * the data-request latch when its longer completion interval expires. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x08u));
    assert(cdrom.pending_command == 0x08u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 1u);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_STOP_NORMAL_CYCLES);
    assert(!cdrom.read_active && cdrom.pending_command == 0u);
    assert(cdrom.data_count == 0u && cdrom.data_index == 0u);
    assert((cdrom.request & 0x80u) == 0u);
    assert((cdrom.drive_status & 0x02u) == 0u);

    /* Continuous ReadN advances MSF exactly once after the current sector
     * is fully consumed, then exposes the next sector's first bytes. */
    psx_cdrom_reset(&cdrom);
    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    select_bank(&cdrom, 2u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
    select_bank(&cdrom, 0u);
    for (i = 0u; i < PSX_CDROM_SECTOR_SIZE; ++i) {
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
        assert(value == (uint8_t)i);
    }
    assert(cdrom.data_count == 0u);
    assert(psx_cdrom_advance_sector(&cdrom));
    assert(cdrom.location[0] == 0x00u);
    assert(cdrom.location[1] == 0x02u);
    assert(cdrom.location[2] == 0x01u);
    assert(cdrom.data_index == 0u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    for (i = 0u; i < 4u; ++i) {
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
        assert(value == (uint8_t)(0x40u + i));
    }
    assert(cdrom.data_index == 4u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 4u);

    /* If the host drains the preserved FIFO while paused, ReadN resumes
     * from the next MSF sector instead of replaying the exhausted one. */
    psx_cdrom_reset(&cdrom);
    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_PAUSE_NORMAL_CYCLES);
    select_bank(&cdrom, 2u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
    select_bank(&cdrom, 0u);
    for (i = 0u; i < PSX_CDROM_SECTOR_SIZE; ++i) {
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
        assert(value == (uint8_t)i);
    }
    assert(cdrom.data_count == 0u && !cdrom.read_active);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(cdrom.read_active);
    assert(cdrom.location[0] == 0x00u);
    assert(cdrom.location[1] == 0x02u);
    assert(cdrom.location[2] == 0x01u);
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(value == 0x40u);

    /* Reaching beyond the final ISO sector stops ReadN cleanly, sets the
     * drive error bit, clears the reading bit and raises the error IRQ. */
    psx_cdrom_reset(&cdrom);
    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x01u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(cdrom.read_active && cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    /* Consume ReadN's initial command response so the terminal error
     * response can be checked independently. */
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    select_bank(&cdrom, 2u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
    select_bank(&cdrom, 0u);
    for (i = 0u; i < PSX_CDROM_SECTOR_SIZE; ++i)
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, &value));
    assert(cdrom.data_count == 0u);
    assert(!psx_cdrom_advance_sector(&cdrom));
    assert(!cdrom.read_active);
    assert((cdrom.drive_status & 0x01u) != 0u);
    assert((cdrom.drive_status & 0x20u) == 0u);
    assert((cdrom.interrupt_flags & (1u << 4u)) != 0u);
    assert(cdrom.response_count == 1u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert((value & 0x01u) != 0u);

    /* Invalid Setloc must not partially overwrite the previous MSF
     * address when one of the supplied BCD fields is malformed. */
    psx_cdrom_reset(&cdrom);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x15u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(cdrom.location[0] == 0x00u &&
           cdrom.location[1] == 0x02u &&
           cdrom.location[2] == 0x15u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x01u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x6au));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(cdrom.location[0] == 0x00u &&
           cdrom.location[1] == 0x02u &&
           cdrom.location[2] == 0x15u);
    assert(cdrom.parameter_count == 0u);
    assert((cdrom.drive_status & 0x01u) != 0u);
    assert((cdrom.interrupt_flags & (1u << 4u)) != 0u);

    /* Each MSF component is validated independently; malformed minutes and
     * frame numbers must preserve the previously accepted seek address. */
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0xa0u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(cdrom.location[0] == 0x00u &&
           cdrom.location[1] == 0x02u &&
           cdrom.location[2] == 0x15u);

    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x75u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(cdrom.location[0] == 0x00u &&
           cdrom.location[1] == 0x02u &&
           cdrom.location[2] == 0x15u);

    /* SeekL and SeekP both acknowledge immediately with INT3, then
     * complete asynchronously with INT2. Their fixed latency is explicitly
     * an emulator approximation, not a measured hardware timing. */
    psx_cdrom_reset(&cdrom);
    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x01u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    acknowledge(&cdrom, 0x04u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x15u));
    assert(cdrom.pending_command == 0x15u);
    assert(cdrom.command_cycles_remaining == PSX_CDROM_SEEK_APPROX_CYCLES);
    assert((cdrom.interrupt_flags & (1u << 2u)) != 0u);
    assert(!cdrom.read_active && cdrom.data_count == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.drive_status);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_SEEK_APPROX_CYCLES - 1u);
    assert(cdrom.pending_command == 0x15u);
    assert((cdrom.interrupt_flags & (1u << 1u)) == 0u);
    psx_cdrom_advance_cycles(&cdrom, 1u);
    assert(cdrom.pending_command == 0u);
    /* Consume the asynchronous completion status before issuing GetlocL. */
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.drive_status);
    assert((cdrom.drive_status & 0x02u) != 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert(cdrom.location[2] == 0x01u);
    assert(cdrom.current_sector_valid && cdrom.current_sector_mode == 1u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x10u));
    {
        static const uint8_t seek_locl[8] = {
            0x00u, 0x02u, 0x01u, 0x01u, 0u, 0u, 0u, 0u
        };
        for (i = 0u; i < sizeof(seek_locl); ++i) {
            assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u,
                                   &value));
            assert(value == seek_locl[i]);
        }
    }

    /* GetlocP follows the completed seek and reports relative LBA 1
     * plus absolute MSF 00:02:01. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x11u));
    {
        static const uint8_t seek_locp[8] = {
            0x01u, 0x01u, 0x00u, 0x00u, 0x01u, 0x00u, 0x02u, 0x01u
        };
        for (i = 0u; i < sizeof(seek_locp); ++i) {
            assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u,
                                   &value));
            assert(value == seek_locp[i]);
        }
    }

    /* A new seek is rejected while the previous mechanical operation is
     * still pending; the original completion deadline is preserved. */
    acknowledge(&cdrom, 0x06u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x15u));
    assert(cdrom.pending_command == 0x15u);
    {
        uint32_t remaining = cdrom.command_cycles_remaining;
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x16u));
        assert(cdrom.pending_command == 0x15u);
        assert(cdrom.command_cycles_remaining == remaining);
        assert((cdrom.interrupt_flags & (1u << 4u)) != 0u);
    }
    acknowledge(&cdrom, 0x10u);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_SEEK_APPROX_CYCLES);
    assert(cdrom.pending_command == 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == cdrom.drive_status);

    /* A second seek type uses the same deterministic timing model and
     * leaves CD-DA playback stopped until an explicit Play command. */
    acknowledge(&cdrom, 0x06u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x16u));
    assert(cdrom.pending_command == 0x16u);
    assert((cdrom.interrupt_flags & (1u << 2u)) != 0u);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_SEEK_APPROX_CYCLES);
    assert(cdrom.pending_command == 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) != 0u);

    /* Seeking outside the mounted image is rejected without scheduling a
     * completion event or changing the requested location. */
    acknowledge(&cdrom, 0x06u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x15u));
    assert(cdrom.pending_command == 0u);
    assert((cdrom.drive_status & 0x01u) != 0u);
    assert((cdrom.interrupt_flags & (1u << 4u)) != 0u);

    /* Play starts at the selected audio track and clocks decoded PCM. */
    {
        static uint8_t play_raw[2u * PSX_DISC_AUDIO_SECTOR_SIZE];
        static const char play_cue[] =
            "FILE \"play.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n"
            "TRACK 02 AUDIO\n"
            "INDEX 01 00:00:01\n";
        int16_t output[PSX_CDROM_CDDA_SECTOR_FRAMES * 2u];
        memset(play_raw, 0, sizeof(play_raw));
        play_raw[PSX_DISC_AUDIO_SECTOR_SIZE] = 0x11u;
        play_raw[PSX_DISC_AUDIO_SECTOR_SIZE + 1u] = 0x22u;
        play_raw[PSX_DISC_AUDIO_SECTOR_SIZE + 2u] = 0x33u;
        play_raw[PSX_DISC_AUDIO_SECTOR_SIZE + 3u] = 0x44u;
        assert(psx_cdrom_mount_cue(&cdrom, play_cue,
                                   sizeof(play_cue) - 1u,
                                   play_raw, sizeof(play_raw)));
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x01u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x03u));
        assert(cdrom.cdda_active);
        assert((cdrom.drive_status & 0x80u) != 0u);
        /* Sector cadence is exact: one cycle short must not enqueue early. */
        psx_cdrom_advance_cdda_cycles(
            &cdrom, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES - 1u);
        assert(cdrom.cdda_pcm_count == 0u);
        assert(cdrom.cdda_active);
        psx_cdrom_advance_cdda_cycles(&cdrom, 1u);
        assert(cdrom.cdda_pcm_count == PSX_CDROM_CDDA_SECTOR_FRAMES);
        assert(psx_cdrom_read_cdda_audio(&cdrom, output,
                                         PSX_CDROM_CDDA_SECTOR_FRAMES) ==
               PSX_CDROM_CDDA_SECTOR_FRAMES);
        assert(output[0] == 0x2211);
        assert(output[1] == 0x4433);
        assert(cdrom.cdda_pcm_count == 0u);

        /* The following tick reaches the data/end boundary: playback stops
         * without trying to decode the following non-audio sector. */
        psx_cdrom_advance_cdda_cycles(
            &cdrom, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES);
        assert(!cdrom.cdda_active);
        assert((cdrom.drive_status & 0x80u) == 0u);
        assert((cdrom.drive_status & 0x02u) != 0u);
        assert(cdrom.cdda_pcm_count == 0u);
        psx_cdrom_unmount(&cdrom);
    }

    /* Bank 2/3 CD audio attenuators are shadowed until ADPCTL.CHNGATV. */
    {
        assert(cdrom.audio_volume[0] == 0x80u);
        assert(cdrom.audio_volume[1] == 0u);
        assert(cdrom.audio_volume[2] == 0x80u);
        assert(cdrom.audio_volume[3] == 0u);
        select_bank(&cdrom, 2u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x40u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x20u));
        select_bank(&cdrom, 3u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x10u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x30u));
        assert(cdrom.audio_volume[0] == 0x80u);
        assert(cdrom.audio_volume[1] == 0u);
        assert(cdrom.audio_volume[2] == 0x80u);
        assert(cdrom.audio_volume[3] == 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x20u));
        assert(cdrom.audio_volume[0] == 0x40u);
        assert(cdrom.audio_volume[1] == 0x20u);
        assert(cdrom.audio_volume[2] == 0x10u);
        assert(cdrom.audio_volume[3] == 0x30u);
        /* ADPCTL bit 0 mutes XA ADPCM without muting CD-DA. */
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x01u));
        assert(cdrom.audio_adpcm_muted);
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0bu));
        assert(cdrom.audio_muted);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0cu));
        assert(!cdrom.audio_muted);
    }

    puts("cdrom tests passed");
    return 0;
}

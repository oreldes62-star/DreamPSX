#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dreampsx/cdrom.h"
#include "dreampsx/xa_adpcm.h"

typedef struct {
    const uint8_t *bytes;
    size_t size;
    size_t reads;
} CdromReaderFixture;

static bool cdrom_memory_read_at(void *context, size_t offset,
                                 void *destination, size_t length)
{
    CdromReaderFixture *fixture = (CdromReaderFixture *)context;
    if (!fixture || offset > fixture->size ||
        length > fixture->size - offset)
        return false;
    memcpy(destination, fixture->bytes + offset, length);
    ++fixture->reads;
    return true;
}

static void select_bank(PsxCdrom *cdrom, uint8_t bank)
{
    assert(psx_cdrom_write8(cdrom, PSX_CDROM_BASE_ADDR, bank));
}

static void setup_xa_clock_fixture(PsxCdrom *cdrom)
{
    assert(psx_cdrom_init(cdrom));
    cdrom->xa_pcm_count = 4u;
    cdrom->xa_audio_clock_rate_hz = 18900u;
    cdrom->xa_pcm_sample_rate = 18900u;
    cdrom->xa_pcm_segment_count = 2u;
    cdrom->xa_pcm_segments[0].frames = 2u;
    cdrom->xa_pcm_segments[0].sample_rate_hz = 18900u;
    cdrom->xa_pcm_segments[1].frames = 2u;
    cdrom->xa_pcm_segments[1].sample_rate_hz = 37800u;
}

static void test_xa_clock_chunking_across_rate_boundary(void)
{
    PsxCdrom whole;
    PsxCdrom chunked;
    static const uint32_t chunks[] = {701u, 1091u, 1792u, 17u, 400u, 1374u};
    const uint32_t total_cycles = 5375u;
    uint32_t consumed = 0u;

    setup_xa_clock_fixture(&whole);
    setup_xa_clock_fixture(&chunked);
    psx_cdrom_advance_xa_audio_cycles(&whole, total_cycles);
    for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
        psx_cdrom_advance_xa_audio_cycles(&chunked, chunks[i]);
        consumed += chunks[i];
    }

    assert(consumed == total_cycles);
    assert(whole.xa_audio_due_frames == 3u);
    assert(whole.xa_audio_clock_rate_hz == 37800u);
    assert(whole.xa_audio_clock_phase == 33831000u);
    assert(chunked.xa_audio_due_frames == whole.xa_audio_due_frames);
    assert(chunked.xa_audio_clock_rate_hz == whole.xa_audio_clock_rate_hz);
    assert(chunked.xa_audio_clock_phase == whole.xa_audio_clock_phase);
    assert(chunked.xa_audio_underrun_frames == whole.xa_audio_underrun_frames);

    {
        int16_t left[4] = {0};
        int16_t right[4] = {0};
        size_t whole_frames = 0u;
        size_t chunked_frames = 0u;
        uint16_t whole_rate = 0u;
        uint16_t chunked_rate = 0u;
        assert(psx_cdrom_read_xa_audio_timed(
            &whole, left, right, 4u, &whole_frames, &whole_rate));
        assert(psx_cdrom_read_xa_audio_timed(
            &chunked, left, right, 4u, &chunked_frames, &chunked_rate));
        assert(whole_frames == 2u && whole_rate == 18900u);
        assert(chunked_frames == whole_frames && chunked_rate == whole_rate);
        assert(whole.xa_audio_due_frames == 1u);
        assert(chunked.xa_audio_due_frames == 1u);
    }
}

/* Tekken 3 sans ses videos, en CHD : la video retiree commence juste apres la fin de l'image, la ou des pistes muettes sont ajoutees.
 * Lire des donnees a cet endroit doit avancer dans le vide, pas echouer. */
static void test_data_read_past_trimmed_disc(void)
{
    static const char cue[] = "REM DREAMPSX ALLEGE 60 30\nFILE \"A.BIN\" BINARY\nTRACK 01 MODE2/2352\nINDEX 01 00:00:00\n";
    static uint8_t image[4u * 2352u];
    static PsxCdrom drive;
    static PsxDiscImage disc;
    CdromReaderFixture fixture = { image, sizeof image, 0u };
    assert(psx_disc_mount_cue_reader(&disc, cue, sizeof cue - 1u, sizeof image, cdrom_memory_read_at, &fixture));
    assert(disc.track_count == 61u && disc.stripped);
    for (unsigned lba = 4u; lba < 7u; ++lba) {
        assert(psx_cdrom_init(&drive) && psx_cdrom_mount_disc(&drive, &disc));
        select_bank(&drive, 0u);
        assert(psx_cdrom_write8(&drive, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&drive, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&drive, PSX_CDROM_BASE_ADDR + 2u, (uint8_t)lba));
        assert(psx_cdrom_write8(&drive, PSX_CDROM_BASE_ADDR + 1u, 0x02u));          /* Setloc */
        assert(psx_cdrom_write8(&drive, PSX_CDROM_BASE_ADDR + 1u, 0x06u));          /* ReadN */
        assert(drive.read_active && drive.data_count == PSX_CDROM_SECTOR_SIZE);
    }
}

int main(void)
{
    PsxCdrom cdrom;
    uint8_t value = 0u;
    static uint8_t iso[PSX_CDROM_SECTOR_SIZE * 2u];
    unsigned i;

    test_data_read_past_trimmed_disc();
    assert(psx_cdrom_init(&cdrom));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR, &value));
    assert((value & 0x18u) == 0x18u); /* parameter FIFO empty and writable */
    assert(!psx_cdrom_irq_output(&cdrom));

    /* Program INT3 enable in bank 1, register 2. */
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x15u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
    assert((value & 0x1fu) == 0x15u);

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
    assert((value & 0x1fu) == 0x03u);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);

    /* Acknowledge INT3; the interrupt output must fall. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x07u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
    assert(!psx_cdrom_irq_output(&cdrom));

    /* Getstat returns the drive status and raises INT3 again. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x01u));
    assert(psx_cdrom_irq_output(&cdrom));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
    assert(value == 0u);

    /* Unknown commands report an error through INT5, not fabricated data. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x07u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0xffu));
    assert(psx_cdrom_irq_output(&cdrom));
    select_bank(&cdrom, 1u);
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
    assert((value & 0x1fu) == 0x05u);
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));

    /* Mount an in-memory ISO, ReadN LBA 0 (00:02:00), then drain its
     * 2048-byte sector through the byte data register when DRQ is enabled. */
    for (i = 0u; i < sizeof(iso); ++i)
        iso[i] = (uint8_t)(((i / PSX_CDROM_SECTOR_SIZE) * 0x40u) +
                          (i & 0xffu));
    /* XA PCM ring wrap and whole-sector overflow are deterministic. */
    {
        PsxCdrom xa_cdrom;
        static uint8_t wrap_stream[6u * 2352u];
        static const char wrap_cue[] =
            "FILE \"wrap.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        int16_t samples_l[PSX_CDROM_XA_PCM_QUEUE_FRAMES];
        int16_t samples_r[PSX_CDROM_XA_PCM_QUEUE_FRAMES];
        size_t frames = 0u;
        uint16_t rate = 0u;

        assert(psx_cdrom_init(&xa_cdrom));
        for (unsigned sector = 0u; sector < 6u; ++sector) {
            uint8_t *raw = wrap_stream + sector * 2352u;
            for (i = 1u; i <= 10u; ++i) raw[i] = 0xffu;
            raw[15] = 2u;
            raw[16] = 1u;
            raw[17] = 2u;
            raw[18] = 0x64u;
            raw[19] = 0x04u;
            memcpy(raw + 20u, raw + 16u, 4u);
            /* Give every XA group a non-zero ADPCM history so that a
               discontinuity is observable in the first resumed PCM sample. */
            for (unsigned group = 0u; group < PSX_XA_ADPCM_SECTOR_GROUPS;
                 ++group) {
                uint8_t *sound = raw + 24u +
                    group * PSX_XA_ADPCM_GROUP_SIZE;
                for (unsigned unit = 0u; unit < 8u; ++unit)
                    sound[4u + unit] = 0x10u;
                memset(sound + 16u, 0x11u, PSX_XA_ADPCM_GROUP_SIZE - 16u);
            }
        }
        /* Sector four belongs to another XA channel and is filtered out. */
        wrap_stream[4u * 2352u + 17u] = 3u;
        wrap_stream[4u * 2352u + 21u] = 3u;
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
        assert(frames == 8032u && rate == 18900u);
        assert(xa_cdrom.xa_pcm_count == 0u && xa_cdrom.xa_pcm_head == 0u);
        assert(xa_cdrom.xa_pcm_sample_rate == 0u);
        /* The fifth sector follows the dropped fourth one. It must resume
           decoding from a clean predictor history instead of remaining
           disabled or reusing the state from before the gap. */
        assert(psx_cdrom_advance_sector(&xa_cdrom));
        assert(xa_cdrom.xa_pcm_count == 0u);
        assert(!xa_cdrom.xa_decoder_format_valid);
        assert(psx_cdrom_advance_sector(&xa_cdrom));
        assert(xa_cdrom.xa_dropped_sectors == 1u);
        assert(xa_cdrom.xa_pcm_count == 4032u);
        assert(xa_cdrom.xa_decoder_format_valid);
        assert(psx_cdrom_read_xa_audio(&xa_cdrom, samples_l, samples_r,
                                       1u, &frames, &rate));
        assert(frames == 1u && rate == 18900u);
        assert(samples_l[0] == 4096 && samples_r[0] == 4096);
        psx_cdrom_unmount(&xa_cdrom);
    }

    /* With Setfilter disabled, a change of XA file/channel must still
       start a fresh ADPCM predictor stream. */
    {
        PsxCdrom stream_cdrom;
        static uint8_t stream[6u * 2352u];
        static const char stream_cue[] =
            "FILE \"stream.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        int16_t left[PSX_CDROM_XA_PCM_QUEUE_FRAMES];
        int16_t right[PSX_CDROM_XA_PCM_QUEUE_FRAMES];
        size_t frames = 0u;
        uint16_t rate = 0u;
        PsxXaAdpcmState fresh_state[2];
        PsxDiscXaAudioFormat fresh_format;
        static int16_t fresh_left[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        static int16_t fresh_right[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        size_t fresh_frames = 0u;

        assert(psx_cdrom_init(&stream_cdrom));
        for (unsigned sector = 0u; sector < 6u; ++sector) {
            uint8_t *raw = stream + sector * 2352u;
            for (i = 1u; i <= 10u; ++i) raw[i] = 0xffu;
            raw[15] = 2u;
            raw[16] = sector >= 2u ? 2u : 1u;
            raw[17] = sector == 1u ? 3u : 2u;
            raw[18] = 0x64u;
            raw[19] = 0x04u;
            memcpy(raw + 20u, raw + 16u, 4u);
            for (unsigned group = 0u; group < PSX_XA_ADPCM_SECTOR_GROUPS;
                 ++group) {
                uint8_t *sound = raw + 24u +
                    group * PSX_XA_ADPCM_GROUP_SIZE;
                for (unsigned unit = 0u; unit < 8u; ++unit)
                    sound[4u + unit] = 0x10u;
                memset(sound + 16u, 0x11u, PSX_XA_ADPCM_GROUP_SIZE - 16u);
            }
        }
        /* Sector three uses reserved XA shift 13, which decodes as shift 9.
           Sector four switches to stereo 8-bit/37.8 kHz; sector five changes
           only the sampling rate to 18.9 kHz. */
        stream[3u * 2352u + 24u + 4u] = 0x1du;
        stream[4u * 2352u + 19u] = 0x11u;
        stream[4u * 2352u + 23u] = 0x11u;
        stream[5u * 2352u + 19u] = 0x15u;
        stream[5u * 2352u + 23u] = 0x15u;
        assert(psx_cdrom_mount_cue(&stream_cdrom, stream_cue,
                                   sizeof(stream_cue) - 1u,
                                   stream, sizeof(stream)));
        select_bank(&stream_cdrom, 0u);
        assert(psx_cdrom_write8(&stream_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&stream_cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&stream_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&stream_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&stream_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x40u));
        assert(psx_cdrom_write8(&stream_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
        assert(psx_cdrom_write8(&stream_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(stream_cdrom.xa_pcm_count == 4032u);
        assert(stream_cdrom.xa_decoder_channel == 2u);
        assert(psx_cdrom_advance_sector(&stream_cdrom));
        assert(stream_cdrom.xa_pcm_count == 8064u);
        assert(stream_cdrom.xa_decoder_channel == 3u);
        /* With filtering disabled, a channel switch must still start a new
           predictor history, matching a decode from a clean state. */
        assert(psx_cdrom_get_xa_audio_format(&stream_cdrom, &fresh_format));
        psx_xa_adpcm_reset(&fresh_state[0]);
        psx_xa_adpcm_reset(&fresh_state[1]);
        assert(psx_xa_adpcm_decode_sector(
            stream + 2352u + 24u, PSX_XA_ADPCM_SECTOR_PAYLOAD_SIZE,
            &fresh_format, fresh_state, fresh_left, fresh_right,
            PSX_XA_ADPCM_MAX_SECTOR_SAMPLES, &fresh_frames));
        assert(fresh_frames == PSX_XA_ADPCM_MAX_SECTOR_SAMPLES);
        assert(stream_cdrom.xa_decoder_state[0].history_1 ==
               fresh_state[0].history_1);
        assert(stream_cdrom.xa_decoder_state[0].history_2 ==
               fresh_state[0].history_2);
        assert(stream_cdrom.xa_decoder_state[1].history_1 ==
               fresh_state[1].history_1);
        assert(stream_cdrom.xa_decoder_state[1].history_2 ==
               fresh_state[1].history_2);
        assert(psx_cdrom_read_xa_audio(&stream_cdrom, left, right,
                                       4032u, &frames, &rate));
        assert(frames == 4032u && rate == 18900u);
        assert(psx_cdrom_read_xa_audio(&stream_cdrom, left, right,
                                       4031u, &frames, &rate));
        assert(frames == 4031u && rate == 18900u);
        assert(psx_cdrom_read_xa_audio(&stream_cdrom, left, right,
                                       1u, &frames, &rate));
        assert(frames == 1u && rate == 18900u);
        assert(psx_cdrom_advance_sector(&stream_cdrom));
        assert(stream_cdrom.xa_decoder_file == 2u);
        assert(stream_cdrom.xa_decoder_channel == 2u);
        assert(stream_cdrom.xa_pcm_count == 4032u);
        /* A file switch, like a channel switch, resets predictors even when
           XA filtering is disabled. Compare with a clean standalone decode. */
        assert(psx_cdrom_get_xa_audio_format(&stream_cdrom, &fresh_format));
        psx_xa_adpcm_reset(&fresh_state[0]);
        psx_xa_adpcm_reset(&fresh_state[1]);
        assert(psx_xa_adpcm_decode_sector(
            stream + 2u * 2352u + 24u, PSX_XA_ADPCM_SECTOR_PAYLOAD_SIZE,
            &fresh_format, fresh_state, fresh_left, fresh_right,
            PSX_XA_ADPCM_MAX_SECTOR_SAMPLES, &fresh_frames));
        assert(fresh_frames == PSX_XA_ADPCM_MAX_SECTOR_SAMPLES);
        assert(stream_cdrom.xa_decoder_state[0].history_1 ==
               fresh_state[0].history_1);
        assert(stream_cdrom.xa_decoder_state[0].history_2 ==
               fresh_state[0].history_2);
        assert(stream_cdrom.xa_decoder_state[1].history_1 ==
               fresh_state[1].history_1);
        assert(stream_cdrom.xa_decoder_state[1].history_2 ==
               fresh_state[1].history_2);
        assert(psx_cdrom_read_xa_audio(&stream_cdrom, left, right,
                                       PSX_XA_ADPCM_MAX_SECTOR_SAMPLES,
                                       &frames, &rate));
        assert(frames == PSX_XA_ADPCM_MAX_SECTOR_SAMPLES);
        assert(psx_cdrom_advance_sector(&stream_cdrom));
        assert(stream_cdrom.xa_pcm_count == 4032u);
        assert(stream_cdrom.data_count == 0u);
        assert(stream_cdrom.xa_decoder_format_valid);
        assert(stream_cdrom.xa_dropped_sectors == 0u);
        assert(psx_cdrom_read_xa_audio(&stream_cdrom, left, right,
                                       4031u, &frames, &rate));
        assert(frames == 4031u && rate == 18900u);
        assert(psx_cdrom_read_xa_audio(&stream_cdrom, left, right,
                                       1u, &frames, &rate));
        assert(frames == 1u && rate == 18900u);
        assert(psx_cdrom_advance_sector(&stream_cdrom));
        assert(stream_cdrom.xa_decoder_file == 2u);
        assert(stream_cdrom.xa_decoder_channel == 2u);
        assert(stream_cdrom.xa_pcm_count == 1008u);
        assert(stream_cdrom.xa_decoder_format_valid);
        assert(psx_cdrom_get_xa_audio_format(&stream_cdrom, &fresh_format));
        assert(fresh_format.channels == 2u &&
               fresh_format.bits_per_sample == 8u &&
               fresh_format.sample_rate_hz == 37800u);
        assert(psx_cdrom_read_xa_audio(
            &stream_cdrom, left, right, PSX_XA_ADPCM_MAX_SECTOR_SAMPLES,
            &frames, &rate));
        assert(frames == 1008u && rate == 37800u);
        psx_xa_adpcm_reset(&fresh_state[0]);
        psx_xa_adpcm_reset(&fresh_state[1]);
        assert(psx_xa_adpcm_decode_sector(
            stream + 4u * 2352u + 24u, PSX_XA_ADPCM_SECTOR_PAYLOAD_SIZE,
            &fresh_format, fresh_state, fresh_left, fresh_right,
            PSX_XA_ADPCM_MAX_SECTOR_SAMPLES, &fresh_frames));
        assert(fresh_frames == 1008u);
        assert(stream_cdrom.xa_decoder_state[0].history_1 ==
               fresh_state[0].history_1);
        assert(stream_cdrom.xa_decoder_state[0].history_2 ==
               fresh_state[0].history_2);
        assert(stream_cdrom.xa_decoder_state[1].history_1 ==
               fresh_state[1].history_1);
        assert(stream_cdrom.xa_decoder_state[1].history_2 ==
               fresh_state[1].history_2);
        assert(psx_cdrom_advance_sector(&stream_cdrom));
        assert(stream_cdrom.xa_pcm_count == 1008u);
        assert(psx_cdrom_get_xa_audio_format(&stream_cdrom, &fresh_format));
        assert(fresh_format.channels == 2u &&
               fresh_format.bits_per_sample == 8u &&
               fresh_format.sample_rate_hz == 18900u);
        psx_xa_adpcm_reset(&fresh_state[0]);
        psx_xa_adpcm_reset(&fresh_state[1]);
        assert(psx_xa_adpcm_decode_sector(
            stream + 5u * 2352u + 24u, PSX_XA_ADPCM_SECTOR_PAYLOAD_SIZE,
            &fresh_format, fresh_state, fresh_left, fresh_right,
            PSX_XA_ADPCM_MAX_SECTOR_SAMPLES, &fresh_frames));
        assert(fresh_frames == 1008u);
        assert(stream_cdrom.xa_decoder_state[0].history_1 ==
               fresh_state[0].history_1);
        assert(stream_cdrom.xa_decoder_state[0].history_2 ==
               fresh_state[0].history_2);
        assert(stream_cdrom.xa_decoder_state[1].history_1 ==
               fresh_state[1].history_1);
        assert(stream_cdrom.xa_decoder_state[1].history_2 ==
               fresh_state[1].history_2);
        assert(psx_cdrom_read_xa_audio(
            &stream_cdrom, left, right, PSX_XA_ADPCM_MAX_SECTOR_SAMPLES,
            &frames, &rate));
        assert(frames == 1008u && rate == 18900u);
        psx_cdrom_unmount(&stream_cdrom);
    }

    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
    assert(!psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso) - 1u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
    select_bank(&cdrom, 0u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    select_bank(&cdrom, 2u);
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 2u));
    select_bank(&cdrom, 0u);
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
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x05u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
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
    assert((value & 7u) == 1u); /* INT1 (secteur) pas encore acquitte : il passe avant */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
    assert((value & 7u) == 3u); /* puis INT3 (reponse de la commande) */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
    assert(psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, &value));
    assert((value & 7u) == 5u);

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
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_read_data32(&cdrom, &word));
        assert(word == 0x44332211u);
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 4u);
        psx_cdrom_unmount(&cdrom);
        assert(!cdrom.disc.mounted && cdrom.iso_data == NULL);
    }

    /* The same ReadN path must work when sectors are fetched through a
     * random-access file reader rather than a resident BIN buffer. */
    {
        static uint8_t raw_track[2352u];
        static const char cue[] =
            "FILE \"disc.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n";
        CdromReaderFixture fixture = {raw_track, sizeof(raw_track), 0u};
        PsxDiscImage disc;
        uint32_t word = 0u;

        memset(raw_track, 0, sizeof(raw_track));
        for (i = 1u; i <= 10u; ++i) raw_track[i] = 0xffu;
        raw_track[15] = 1u;
        raw_track[16] = 0x55u;
        raw_track[17] = 0x66u;
        raw_track[18] = 0x77u;
        raw_track[19] = 0x88u;
        assert(psx_disc_mount_cue_reader(&disc, cue, sizeof(cue) - 1u,
            sizeof(raw_track), cdrom_memory_read_at, &fixture));
        assert(psx_cdrom_mount_disc(&cdrom, &disc));
        select_bank(&cdrom, 0u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        select_bank(&cdrom, 2u);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_read_data32(&cdrom, &word));
        assert(word == 0x88776655u);
        assert(fixture.reads == 1u);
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
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_read_data32(&cdrom, &word));
        assert(word == 0x63626160u);
        assert(cdrom.data_count ==
               PSX_DISC_SECTOR_FORM2_DATA_SIZE - 4u);
        psx_cdrom_unmount(&cdrom);
    }

    /* Play selects a CDDA track and exposes byte-exact little-endian PCM. */
    {
        static uint8_t mixed_disc[4u * 2352u];
        static const char mixed_cue[] =
            "FILE \"mixed.bin\" BINARY\n"
            "TRACK 01 MODE1/2352\n"
            "INDEX 01 00:00:00\n"
            "TRACK 02 AUDIO\n"
            "INDEX 01 00:00:01\n"
            "TRACK 03 AUDIO\n"
            "INDEX 01 00:00:02\n"
            "TRACK 04 MODE1/2352\n"
            "INDEX 01 00:00:03\n";
        PsxCdrom cdda;
        for (size_t frame = 0u; frame < PSX_CDROM_CDDA_SECTOR_FRAMES; ++frame) {
            const size_t byte = 2352u + frame * 4u;
            const uint16_t left = (uint16_t)(0x1234u + frame);
            const uint16_t right = (uint16_t)(0xedccu - frame);
            mixed_disc[byte] = (uint8_t)left;
            mixed_disc[byte + 1u] = (uint8_t)(left >> 8u);
            mixed_disc[byte + 2u] = (uint8_t)right;
            mixed_disc[byte + 3u] = (uint8_t)(right >> 8u);
            const size_t next_byte = 2u * 2352u + frame * 4u;
            const uint16_t next_left = (uint16_t)(0x2345u + frame);
            const uint16_t next_right = (uint16_t)(0xdcba - frame);
            mixed_disc[next_byte] = (uint8_t)next_left;
            mixed_disc[next_byte + 1u] = (uint8_t)(next_left >> 8u);
            mixed_disc[next_byte + 2u] = (uint8_t)next_right;
            mixed_disc[next_byte + 3u] = (uint8_t)(next_right >> 8u);
        }
        assert(psx_cdrom_init(&cdda));
        assert(psx_cdrom_mount_cue(&cdda, mixed_cue,
                                   sizeof(mixed_cue) - 1u,
                                   mixed_disc, sizeof(mixed_disc)));
        select_bank(&cdda, 0u);
        assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
        assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
        assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 1u, 0x03u));
        assert(cdda.cdda_play_active && cdda.read_active);
        assert(cdda.current_disc_lba_valid && cdda.current_disc_lba == 1u);
        assert(cdda.data_count == 0u);
        assert(psx_cdrom_sector_period_cycles(&cdda) ==
               PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES);
        {
            int16_t left_sample = 0;
            int16_t right_sample = 0;
            assert(psx_cdrom_read_cdda_sample(&cdda, &left_sample,
                                              &right_sample));
            assert(left_sample == 0x1234);
            assert(right_sample == (int16_t)0xedcc);

            /* Pause preserves the current sector and exact PCM frame cursor. */
            assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
            assert(cdda.cdda_paused && !cdda.cdda_play_active);
            assert(cdda.cdda_pcm_index == 1u);
            psx_cdrom_advance_cycles(&cdda, PSX_CDROM_PAUSE_DOUBLE_CYCLES);
            assert(cdda.pending_command == 0u);
            assert(cdda.cdda_paused && cdda.cdda_pcm_index == 1u);

            /* Play without a track parameter resumes, not reloads, the sector. */
            assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 1u, 0x03u));
            assert(cdda.cdda_play_active && !cdda.cdda_paused);
            assert(cdda.cdda_pcm_index == 1u);
            assert(psx_cdrom_read_cdda_sample(
                &cdda, &left_sample, &right_sample));
            assert(left_sample == 0x1235);
            assert(right_sample == (int16_t)0xedcb);

            for (size_t frame = 2u;
                 frame < PSX_CDROM_CDDA_SECTOR_FRAMES; ++frame) {
                assert(psx_cdrom_read_cdda_sample(
                    &cdda, &left_sample, &right_sample));
                assert(left_sample == (int16_t)(0x1234u + frame));
                assert(right_sample == (int16_t)(0xedccu - frame));
            }
            assert(!psx_cdrom_read_cdda_sample(
                &cdda, &left_sample, &right_sample));
        }
        /* Consecutive AUDIO tracks must continue without a false stop. */
        {
            int16_t next_left_sample = 0;
            int16_t next_right_sample = 0;
            assert(psx_cdrom_advance_sector(&cdda));
            assert(cdda.cdda_play_active && cdda.current_disc_lba_valid);
            assert(cdda.current_disc_lba == 2u);
            /* GetlocP must follow the actual track across the boundary. */
            while (cdda.response_count != 0u)
                assert(psx_cdrom_read8(
                    &cdda, PSX_CDROM_BASE_ADDR + 1u, &value));
            assert(psx_cdrom_write8(
                &cdda, PSX_CDROM_BASE_ADDR + 1u, 0x11u));
            {
                static const uint8_t expected_track_position[8] = {
                    0x03u, 0x01u, 0x00u, 0x00u,
                    0x00u, 0x00u, 0x02u, 0x02u
                };
                for (size_t position_byte = 0u;
                     position_byte < sizeof(expected_track_position);
                     ++position_byte) {
                    assert(psx_cdrom_read8(
                        &cdda, PSX_CDROM_BASE_ADDR + 1u, &value));
                    assert(value == expected_track_position[position_byte]);
                }
            }
            assert(psx_cdrom_read_cdda_sample(
                &cdda, &next_left_sample, &next_right_sample));
            assert(next_left_sample == 0x2345);
            assert(next_right_sample == (int16_t)0xdcba);
            for (size_t frame = 1u;
                 frame < PSX_CDROM_CDDA_SECTOR_FRAMES; ++frame) {
                assert(psx_cdrom_read_cdda_sample(
                    &cdda, &next_left_sample, &next_right_sample));
                assert(next_left_sample == (int16_t)(0x2345u + frame));
                assert(next_right_sample == (int16_t)(0xdcba - frame));
            }
            assert(!psx_cdrom_read_cdda_sample(
                &cdda, &next_left_sample, &next_right_sample));
        }
        /* The following data track is a clean end of the CDDA stream. */
        assert(!psx_cdrom_advance_sector(&cdda));
        assert(!cdda.read_active && !cdda.cdda_play_active);
        assert((cdda.drive_status & 0x01u) == 0u);

        /* Stop cancels a paused CDDA stream and discards its partial cursor. */
        {
            int16_t stop_left = 0;
            int16_t stop_right = 0;
            assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 1u, 0x03u));
        assert(cdda.cdda_play_active);
            assert(psx_cdrom_read_cdda_sample(&cdda, &stop_left,
                                              &stop_right));
            assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
            assert(cdda.cdda_paused);
            psx_cdrom_advance_cycles(&cdda, PSX_CDROM_PAUSE_DOUBLE_CYCLES);
            assert(psx_cdrom_write8(&cdda, PSX_CDROM_BASE_ADDR + 1u, 0x08u));
            assert(!cdda.cdda_paused && !cdda.cdda_play_active);
            assert(cdda.cdda_pcm_index == 0u);
            psx_cdrom_advance_cycles(&cdda, PSX_CDROM_STOP_DOUBLE_CYCLES);
            assert(!cdda.read_active && !cdda.cdda_paused);
        }
        psx_cdrom_unmount(&cdda);
    }

    /* XA audio+realtime sectors are filtered and decoded into the PCM queue. */
    {
        static uint8_t xa_stream[3u * 2352u];
        static const char xa_stream_cue[] =
            "FILE \"stream.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 01 00:00:00\n";
        int16_t left[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        int16_t right[PSX_XA_ADPCM_MAX_SECTOR_SAMPLES];
        size_t frames = 0u;
        uint16_t rate = 0u;

        for (unsigned sector = 0u; sector < 3u; ++sector) {
            uint8_t *raw = xa_stream + sector * 2352u;
            for (i = 1u; i <= 10u; ++i) raw[i] = 0xffu;
            raw[15] = 2u;
            raw[16] = 1u;
            raw[17] = (uint8_t)(sector == 1u ? 3u : 2u);
            raw[18] = 0x64u; /* Form2 + audio + realtime. */
            raw[19] = (uint8_t)(sector == 2u ? 0x00u : 0x04u); /* 37.8 kHz on final sector. */
            memcpy(raw + 20u, raw + 16u, 4u);
        }
        /* Keep non-zero ADPCM history at the end of the first matching
           sector. The final sector changes coding rate but keeps file and
           channel, so its first decoded sample must start with fresh state. */
        for (unsigned sector_index = 0u; sector_index < 3u;
             sector_index += 2u) {
            uint8_t *payload = xa_stream + sector_index * 2352u + 24u;
            for (unsigned group_index = 0u;
                 group_index < PSX_XA_ADPCM_SECTOR_GROUPS; ++group_index) {
                uint8_t *sound_group =
                    payload + group_index * PSX_XA_ADPCM_GROUP_SIZE;
                for (unsigned unit = 0u; unit < 8u; ++unit)
                    sound_group[4u + unit] = 0x10u;
                for (unsigned byte = 0u; byte < 56u; ++byte)
                    sound_group[16u + byte] = 0x11u;
            }
        }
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
        /* The next sector is filtered out, but the first decoded sector
           remains queued while the stream advances. */
        assert(psx_cdrom_advance_sector(&cdrom));
        assert(cdrom.data_count == 0u && cdrom.xa_pcm_count == 4031u);
        assert(psx_cdrom_advance_sector(&cdrom));
        assert(cdrom.data_count == 0u && cdrom.xa_pcm_count == 8063u);
        assert(cdrom.xa_pcm_segment_count == 2u);
        assert(cdrom.xa_pcm_segments[cdrom.xa_pcm_segment_head].sample_rate_hz
               == 18900u);
        /* One earlier timed read already consumed one frame from segment 1. */
        /* One clock advance crosses the 18.9 -> 37.8 kHz boundary and
           includes exactly one sample from the new segment. */
        psx_cdrom_advance_xa_audio_cycles(&cdrom,
            (uint32_t)((uint64_t)4031u * 1792u + 896u));
        assert(cdrom.xa_audio_due_frames == 4032u);
        assert(psx_cdrom_read_xa_audio_timed(
            &cdrom, left, right, PSX_XA_ADPCM_MAX_SECTOR_SAMPLES,
            &frames, &rate));
        assert(frames == 4031u && rate == 18900u);
        assert(cdrom.xa_audio_due_frames == 1u);
        assert(cdrom.xa_pcm_count == 4032u);
        assert(cdrom.xa_pcm_sample_rate == 37800u);
        assert(psx_cdrom_read_xa_audio_timed(
            &cdrom, left, right, 8u, &frames, &rate));
        assert(frames == 1u && rate == 37800u);
        assert(left[0] == 4096 && right[0] == 4096);
        psx_cdrom_unmount(&cdrom);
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
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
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
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x08u));
    assert(cdrom.pending_command == 0x08u);
    assert(cdrom.command_cycles_remaining ==
           PSX_CDROM_STOP_DOUBLE_CYCLES);
    psx_cdrom_advance_cycles(&cdrom, PSX_CDROM_STOP_DOUBLE_CYCLES);
    assert(cdrom.pending_command == 0u);
    assert((cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert((cdrom.drive_status & 0x02u) == 0u);

    /* Returning to normal speed doubles the sector interval. */
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
    assert(psx_cdrom_sector_period_cycles(&cdrom) ==
           PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES);
    assert(!psx_cdrom_read8(&cdrom, PSX_CDROM_BASE_ADDR + 4u, &value));
    assert(!psx_cdrom_read8(NULL, PSX_CDROM_BASE_ADDR, &value));

    /* A full second of XA playback must cap due frames to the bounded
       PCM queue and account for every unavailable source frame. */
    {
        PsxCdrom clock_cdrom;
        int16_t left[1] = {0};
        int16_t right[1] = {0};
        size_t frames = 0u;
        uint16_t rate = 0u;

        assert(psx_cdrom_init(&clock_cdrom));
        clock_cdrom.xa_audio_clock_rate_hz = 18900u;
        clock_cdrom.xa_pcm_sample_rate = 18900u;
        clock_cdrom.xa_pcm_count = PSX_CDROM_XA_PCM_QUEUE_FRAMES;
        psx_cdrom_advance_xa_audio_cycles(
            &clock_cdrom, PSX_CDROM_SYSTEM_CLOCK_HZ);
        assert(clock_cdrom.xa_audio_clock_phase == 0u);
        assert(clock_cdrom.xa_audio_due_frames ==
               PSX_CDROM_XA_PCM_QUEUE_FRAMES);
        assert(clock_cdrom.xa_audio_underrun_frames ==
               18900u - PSX_CDROM_XA_PCM_QUEUE_FRAMES);

        assert(psx_cdrom_read_xa_audio_timed(
            &clock_cdrom, left, right, 1u, &frames, &rate));
        assert(frames == 1u && rate == 18900u);
        assert(clock_cdrom.xa_pcm_count ==
               PSX_CDROM_XA_PCM_QUEUE_FRAMES - 1u);
        assert(clock_cdrom.xa_audio_due_frames ==
               PSX_CDROM_XA_PCM_QUEUE_FRAMES - 1u);

        /* The next sample interval has elapsed, but no undecoded PCM is
           available: count one underrun without advancing the due cursor. */
        psx_cdrom_advance_xa_audio_cycles(&clock_cdrom, 1792u);
        assert(clock_cdrom.xa_audio_underrun_frames ==
               18900u - PSX_CDROM_XA_PCM_QUEUE_FRAMES + 1u);
        assert(clock_cdrom.xa_audio_due_frames ==
               PSX_CDROM_XA_PCM_QUEUE_FRAMES - 1u);
    }

    /* Draining the final XA segment must still report the rate of the
       frames returned; clearing the queue must not erase output metadata. */
    {
        PsxCdrom final_segment;
        int16_t left[2] = {0};
        int16_t right[2] = {0};
        size_t frames = 0u;
        uint16_t rate = 0u;

        assert(psx_cdrom_init(&final_segment));
        final_segment.xa_pcm_count = 2u;
        final_segment.xa_audio_due_frames = 2u;
        final_segment.xa_pcm_sample_rate = 37800u;
        final_segment.xa_audio_clock_rate_hz = 37800u;
        final_segment.xa_pcm_left[0] = 123;
        final_segment.xa_pcm_left[1] = -456;
        final_segment.xa_pcm_right[0] = -123;
        final_segment.xa_pcm_right[1] = 456;
        final_segment.xa_pcm_segment_count = 1u;
        final_segment.xa_pcm_segments[0].frames = 2u;
        final_segment.xa_pcm_segments[0].sample_rate_hz = 37800u;

        assert(psx_cdrom_read_xa_audio_timed(
            &final_segment, left, right, 2u, &frames, &rate));
        assert(frames == 2u && rate == 37800u);
        assert(left[0] == 123 && left[1] == -456);
        assert(right[0] == -123 && right[1] == 456);
        assert(final_segment.xa_pcm_count == 0u);
        assert(final_segment.xa_pcm_segment_count == 0u);
    }

    /* GetlocL (command 10h) returns the current raw sector header and
       Mode2 subheader. Command 11h is GetlocP, not GetlocL. */
    {
        PsxCdrom loc_cdrom;
        static uint8_t raw_sector[4704u];
        static const char loc_cue[] =
            "FILE \"loc.bin\" BINARY\n"
            "TRACK 01 MODE2/2352\n"
            "INDEX 00 00:00:00\n"
            "INDEX 01 00:00:01\n";
        static const uint8_t expected[8] = {
            0x00u, 0x02u, 0x01u, 0x02u,
            0x03u, 0x05u, 0x08u, 0x04u
        };

        memset(raw_sector, 0, sizeof(raw_sector));
        for (i = 1u; i <= 10u; ++i) raw_sector[i] = 0xffu;
        raw_sector[12] = 0x00u;
        raw_sector[13] = 0x02u;
        raw_sector[14] = 0x00u;
        raw_sector[15] = 0x02u;
        raw_sector[16] = 0x03u;
        raw_sector[17] = 0x05u;
        raw_sector[18] = 0x08u;
        raw_sector[19] = 0x04u;
        memcpy(raw_sector + 20u, raw_sector + 16u, 4u);
        /* INDEX 01 starts at source sector 1; build its valid Mode2 header. */
        for (i = 1u; i <= 10u; ++i) raw_sector[2352u + i] = 0xffu;
        raw_sector[2364u] = 0x00u;
        raw_sector[2365u] = 0x02u;
        raw_sector[2366u] = 0x01u;
        raw_sector[2367u] = 0x02u;
        raw_sector[2368u] = 0x03u;
        raw_sector[2369u] = 0x05u;
        raw_sector[2370u] = 0x08u;
        raw_sector[2371u] = 0x04u;
        memcpy(raw_sector + 2372u, raw_sector + 2368u, 4u);

        assert(psx_cdrom_init(&loc_cdrom));
        select_bank(&loc_cdrom, 1u);
        assert(psx_cdrom_write8(&loc_cdrom,
                               PSX_CDROM_BASE_ADDR + 2u, 0x1fu));
        select_bank(&loc_cdrom, 0u);
        assert(psx_cdrom_mount_cue(&loc_cdrom, loc_cue,
                                   sizeof(loc_cue) - 1u,
                                   raw_sector, sizeof(raw_sector)));
        select_bank(&loc_cdrom, 0u);
        assert(psx_cdrom_write8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(loc_cdrom.sector_info_valid);

        /* Drain Setloc and ReadN's one-byte INT3 responses before GetlocL. */
        assert(psx_cdrom_read8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(psx_cdrom_read8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 1u, &value));
        assert(psx_cdrom_write8(&loc_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x10u));
        for (i = 0u; i < sizeof(expected); ++i) {
            assert(psx_cdrom_read8(&loc_cdrom,
                                   PSX_CDROM_BASE_ADDR + 1u, &value));
            assert(value == expected[i]);
        }
        assert(loc_cdrom.response_count == 0u);
        assert(psx_cdrom_irq_output(&loc_cdrom));

        /* GetlocP (11h): track/index, relative MSF, absolute MSF. */
        {
            static const uint8_t expected_position[8] = {
                0x01u, 0x01u, 0x00u, 0x00u,
                0x00u, 0x00u, 0x02u, 0x01u
            };
            assert(psx_cdrom_write8(&loc_cdrom,
                                    PSX_CDROM_BASE_ADDR + 1u, 0x11u));
            for (i = 0u; i < sizeof(expected_position); ++i) {
                assert(psx_cdrom_read8(&loc_cdrom,
                                       PSX_CDROM_BASE_ADDR + 1u, &value));
                assert(value == expected_position[i]);
            }
            assert(loc_cdrom.response_count == 0u);
        }
        psx_cdrom_unmount(&loc_cdrom);
        assert(!loc_cdrom.sector_info_valid);
        assert(!loc_cdrom.current_disc_lba_valid);
    }

    test_xa_clock_chunking_across_rate_boundary();

    puts("cdrom tests passed");
    return 0;
}

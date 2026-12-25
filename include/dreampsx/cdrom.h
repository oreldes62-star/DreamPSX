#ifndef DREAMPSX_CDROM_H
#define DREAMPSX_CDROM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dreampsx/disc_image.h"
#include "dreampsx/xa_adpcm.h"

#define PSX_CDROM_BASE_ADDR 0x1f801800u
#define PSX_CDROM_FIFO_CAPACITY 16u
#define PSX_CDROM_SECTOR_SIZE 2048u
#define PSX_CDROM_MAX_SECTOR_SIZE 2340u
#define PSX_CDROM_XA_PCM_QUEUE_FRAMES 8192u
#define PSX_CDROM_XA_PCM_SEGMENTS 16u
#define PSX_CDROM_SYSTEM_CLOCK_HZ 33868800u
#define PSX_CDROM_XA_PCM_STORAGE_FRAMES \
    (PSX_CDROM_XA_PCM_QUEUE_FRAMES + PSX_XA_ADPCM_MAX_SECTOR_SAMPLES)
#define PSX_CDROM_CDDA_SECTOR_FRAMES 588u
/* PS1 system cycles per sector at double speed (33,868,800 / 150). */
#define PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES 225792u
#define PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES 451584u
/* Measured command-completion averages from PSX-SPX, in PS1 system cycles. */
#define PSX_CDROM_PAUSE_NORMAL_CYCLES 0x021181cu
#define PSX_CDROM_PAUSE_DOUBLE_CYCLES 0x010bd93u
#define PSX_CDROM_STOP_NORMAL_CYCLES 0x0d38acau
#define PSX_CDROM_STOP_DOUBLE_CYCLES 0x18a6076u

typedef struct {
    uint32_t frames;
    uint16_t sample_rate_hz;
} PsxCdromXaPcmSegment;

typedef struct {
    uint8_t index;
    uint8_t parameters[PSX_CDROM_FIFO_CAPACITY];
    uint8_t parameter_head;
    uint8_t parameter_count;
    uint8_t responses[PSX_CDROM_FIFO_CAPACITY];
    uint8_t response_head;
    uint8_t response_count;
    uint8_t interrupt_enable;
    uint8_t interrupt_flags;
    uint8_t request;
    uint8_t drive_status;
    uint8_t sector_data[PSX_CDROM_MAX_SECTOR_SIZE];
    uint8_t sector_header[4];
    uint8_t sector_subheader[4];
    bool sector_info_valid;
    size_t current_disc_lba;
    bool current_disc_lba_valid;
    bool seek_position_valid;      /* la tete vient d'etre deplacee : GetlocP rend seek_frame, pas le dernier secteur lu */
    uint32_t seek_frame;           /* position absolue, en trames (75 par seconde) */
    uint16_t data_index;
    uint16_t data_count;
    bool read_active;
    uint8_t mode;
    uint8_t pending_command;
    uint32_t command_cycles_remaining;
    /* Latence materielle : la premiere reponse (INT3) arrive N cycles apres l'ecriture de la commande (0 = immediate). */
    uint32_t command_latency_cycles;
    uint32_t delayed_command_cycles;
    uint8_t delayed_command;
    bool delayed_command_active;
    uint32_t int1_delay;
    bool int1_due; /* INT1 (secteur pret) en attente : elle ne doit arriver qu'apres l'acquittement de l'INT3 precedente */
    PsxDiscImage disc;
    PsxDiscXaSubheader xa_subheader;
    bool xa_subheader_valid;
    uint8_t xa_filter_file;
    uint8_t xa_filter_channel;
    PsxXaAdpcmState xa_decoder_state[2];
    PsxDiscXaAudioFormat xa_decoder_format;
    uint8_t xa_decoder_file;
    uint8_t xa_decoder_channel;
    bool xa_decoder_format_valid;
    int16_t xa_pcm_left[PSX_CDROM_XA_PCM_STORAGE_FRAMES];
    int16_t xa_pcm_right[PSX_CDROM_XA_PCM_STORAGE_FRAMES];
    uint16_t xa_pcm_sample_rate;
    uint16_t xa_pcm_head;
    uint16_t xa_pcm_count;
    PsxCdromXaPcmSegment xa_pcm_segments[PSX_CDROM_XA_PCM_SEGMENTS];
    uint8_t xa_pcm_segment_head;
    uint8_t xa_pcm_segment_count;
    uint32_t xa_dropped_sectors;
    uint64_t xa_audio_clock_phase;
    uint16_t xa_audio_clock_rate_hz;
    uint32_t xa_audio_due_frames;
    uint32_t xa_audio_underrun_frames;
    int16_t cdda_pcm_left[PSX_CDROM_CDDA_SECTOR_FRAMES];
    int16_t cdda_pcm_right[PSX_CDROM_CDDA_SECTOR_FRAMES];
    uint16_t cdda_pcm_index;
    bool cdda_play_active;
    bool cdda_paused;
    bool cdda_skip_read;      /* sortie audio arretee : la musique avance sans que le disque soit lu */
    const uint8_t *iso_data;
    size_t iso_size;
    uint8_t location[3];
    bool initialized;
} PsxCdrom;

bool psx_cdrom_init(PsxCdrom *cdrom);
bool psx_cdrom_mount_iso(PsxCdrom *cdrom, const uint8_t *image, size_t size);
bool psx_cdrom_mount_disc(PsxCdrom *cdrom, const PsxDiscImage *disc);
/* Mounts a CUE-described BIN track without copying the image. */
bool psx_cdrom_mount_cue(PsxCdrom *cdrom, const char *cue_text,
                         size_t cue_size, const uint8_t *bin_data,
                         size_t bin_size);
void psx_cdrom_unmount(PsxCdrom *cdrom);
/* Deliver the next sector of an active ReadN stream once the previous
 * sector has been fully consumed. The caller supplies CD-sector timing. */
bool psx_cdrom_advance_sector(PsxCdrom *cdrom);
/* Read one little-endian word from the data FIFO for CD-ROM DMA. */
bool psx_cdrom_read_data32(PsxCdrom *cdrom, uint32_t *value);
/* Advance asynchronous command completion using PS1 system cycles. */
void psx_cdrom_advance_cycles(PsxCdrom *cdrom, uint32_t cycles);
/* Active la latence de reponse des commandes (environ 50000 cycles sur la console). Necessaire pour les BIOS reels :
 * ils notent qu'une commande est en cours APRES l'avoir ecrite, donc une reponse instantanee est perdue. */
void psx_cdrom_set_command_latency(PsxCdrom *cdrom, uint32_t cycles);
uint32_t psx_cdrom_sector_period_cycles(const PsxCdrom *cdrom);
void psx_cdrom_reset(PsxCdrom *cdrom);
bool psx_cdrom_read8(PsxCdrom *cdrom, uint32_t address, uint8_t *value);
bool psx_cdrom_write8(PsxCdrom *cdrom, uint32_t address, uint8_t value);
bool psx_cdrom_irq_output(const PsxCdrom *cdrom);
/* Returns the format only when the currently loaded sector is XA audio. */
bool psx_cdrom_get_xa_audio_format(const PsxCdrom *cdrom,
                                   PsxDiscXaAudioFormat *format);
/* True when the current XA audio sector matches the programmed Setfilter. */
bool psx_cdrom_xa_sector_matches_filter(const PsxCdrom *cdrom);
/* Drain decoded XA PCM frames. Both outputs are required; each call returns
 * at most one contiguous sample-rate segment. sample_rate_hz identifies it. */
/* Advance the deterministic XA playback clock using PS1 system cycles. */
void psx_cdrom_advance_xa_audio_cycles(PsxCdrom *cdrom, uint32_t cycles);
/* Drain only frames whose playback time has elapsed. */
bool psx_cdrom_read_xa_audio_timed(PsxCdrom *cdrom, int16_t *left,
                                   int16_t *right, size_t max_frames,
                                   size_t *frames_read,
                                   uint16_t *sample_rate_hz);
bool psx_cdrom_read_xa_audio(PsxCdrom *cdrom, int16_t *left, int16_t *right,
                             size_t max_frames, size_t *frames_read,
                             uint16_t *sample_rate_hz);
/* Drain one decoded CDDA stereo frame from the currently playing audio track. */
bool psx_cdrom_read_cdda_sample(PsxCdrom *cdrom, int16_t *left,
                                int16_t *right);

#endif

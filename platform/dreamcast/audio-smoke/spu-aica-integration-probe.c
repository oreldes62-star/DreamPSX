#include <kos.h>

#include <stdint.h>
#include <stdio.h>

#include "dreampsx/audio_buffer.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include "dreampsx/kos_audio_backend.h"
#include "dreampsx/spu.h"

#define FRAMES_PER_TICK 441u
#define DURATION_TICKS 500u

static PsxSpu spu;
static PsxAudioBuffer audio_buffer;
static PsxDreamcastAudioStream audio_stream;
static PsxKosAudioBackend audio_backend;

static bool queue_spu_audio(size_t frames)
{
    int16_t pcm[FRAMES_PER_TICK * PSX_AUDIO_CHANNEL_COUNT];
    size_t rendered = 0u;
    if (frames > FRAMES_PER_TICK) return false;
    if (!psx_spu_mix_block(&spu, pcm, frames, &rendered) ||
        rendered != frames)
        return false;
    return psx_audio_buffer_write(&audio_buffer, pcm, rendered) == rendered;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    vid_set_mode(DM_640x480, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DREAMPSX SPU -> AICA PROBE\n");
    printf("Real PS1 SPU mixer feeds the Dreamcast stream.\n\n");

    if (!psx_spu_init(&spu) || !psx_audio_buffer_init(&audio_buffer)) {
        printf("SPU/PCM INIT: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    printf("SPU/PCM INIT: OK\n");

    /* Configure voice 0 as a sustained noise source. The SPU's own mixer,
       master/voice gains and noise generator produce the PCM; no test tone
       bypasses the PS1 audio device. */
    if (!psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu) ||
        !psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu) ||
        !psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x000u, 0x3fffu) ||
        !psx_spu_write16(&spu, PSX_SPU_BASE_ADDR + 0x002u, 0x3fffu) ||
        !psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_NOISE_ENABLE_LOW_OFFSET, 0x0001u) ||
        !psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
            PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u)) {
        printf("SPU CONFIG: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    spu.voices[0].envelope_level = PSX_SPU_ENVELOPE_MAX;
    spu.voices[0].envelope_phase = PSX_SPU_ADSR_SUSTAIN;
    spu.noise_level = 0x4000u;
    spu.noise_timer = 0;
    printf("PS1 SPU MIXER: OK\n");

    if (!psx_dreamcast_audio_stream_init(&audio_stream, &audio_buffer)) {
        printf("STREAM BRIDGE: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    if (!queue_spu_audio(PSX_AUDIO_BUFFER_CAPACITY_FRAMES)) {
        printf("SPU PCM PREFILL: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) {
        printf("AICA START: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    printf("AICA OUTPUT: OK\n");
    printf("Listen for PS1 SPU noise for 5 seconds.\n");

    for (uint32_t tick = 0u; tick < DURATION_TICKS; ++tick) {
        if (!psx_kos_audio_backend_poll(&audio_backend) ||
            !queue_spu_audio(FRAMES_PER_TICK)) {
            printf("SPU/AICA STREAM: FAILED\n");
            psx_kos_audio_backend_stop(&audio_backend);
            for (;;) thd_sleep(1000);
        }
        thd_sleep(10);
    }

    psx_kos_audio_backend_stop(&audio_backend);
    printf("\nSPU -> AICA PROBE: PASS\n");
    printf("Callbacks: %llu\n",
           (unsigned long long)audio_stream.callback_count);
    printf("Silence frames: %llu\n",
           (unsigned long long)audio_stream.silence_frames);
    printf("Backend stopped cleanly.\n");
    for (;;) thd_sleep(1000);
}

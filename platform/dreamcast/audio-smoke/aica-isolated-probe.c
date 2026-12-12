#include <kos.h>

#include <stdint.h>
#include <stdio.h>

#include "dreampsx/audio_buffer.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include "dreampsx/kos_audio_backend.h"

#define TONE_FRAMES_PER_TICK 441u
#define TONE_DURATION_TICKS 500u
#define TONE_AMPLITUDE 6000

static PsxAudioBuffer audio_buffer;
static PsxDreamcastAudioStream audio_stream;
static PsxKosAudioBackend audio_backend;
static uint32_t tone_phase;

static void queue_tone_frames(size_t frames)
{
    int16_t samples[TONE_FRAMES_PER_TICK * PSX_AUDIO_CHANNEL_COUNT];

    if (frames > TONE_FRAMES_PER_TICK)
        frames = TONE_FRAMES_PER_TICK;

    for (size_t i = 0u; i < frames; ++i) {
        /* Integer-only 440 Hz square wave; no libm or PS1 core dependency. */
        tone_phase += 440u;
        if (tone_phase >= 44100u)
            tone_phase -= 44100u;
        {
            const int16_t sample = tone_phase < 22050u ?
                (int16_t)TONE_AMPLITUDE : (int16_t)-TONE_AMPLITUDE;
            samples[i * 2u] = sample;
            samples[i * 2u + 1u] = sample;
        }
    }
    (void)psx_audio_buffer_write(&audio_buffer, samples, frames);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    vid_set_mode(DM_640x480, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DREAMPSX AICA ISOLATION PROBE\n");
    printf("No PS1 machine, BIOS, disc or SPU is initialized.\n\n");

    if (!psx_audio_buffer_init(&audio_buffer)) {
        printf("PCM QUEUE: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    printf("PCM QUEUE: OK\n");

    if (!psx_dreamcast_audio_stream_init(&audio_stream, &audio_buffer)) {
        printf("STREAM BRIDGE: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    printf("STREAM BRIDGE: OK\n");

    /* Prime the bounded queue before KOS asks for the first callback block. */
    for (size_t remaining = PSX_AUDIO_BUFFER_CAPACITY_FRAMES;
         remaining != 0u;) {
        size_t chunk = remaining;
        if (chunk > TONE_FRAMES_PER_TICK)
            chunk = TONE_FRAMES_PER_TICK;
        queue_tone_frames(chunk);
        remaining -= chunk;
    }

    if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) {
        printf("AICA START: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    printf("AICA START: OK\n");
    printf("440 Hz test tone for 5 seconds.\n");

    for (uint32_t tick = 0u; tick < TONE_DURATION_TICKS; ++tick) {
        if (!psx_kos_audio_backend_poll(&audio_backend)) {
            printf("AICA POLL: FAILED\n");
            psx_kos_audio_backend_stop(&audio_backend);
            for (;;) thd_sleep(1000);
        }
        queue_tone_frames(TONE_FRAMES_PER_TICK);
        thd_sleep(10);
    }

    psx_kos_audio_backend_stop(&audio_backend);
    printf("\nAICA PROBE: PASS\n");
    printf("Callbacks: %llu\n",
           (unsigned long long)audio_stream.callback_count);
    printf("Silence frames: %llu\n",
           (unsigned long long)audio_stream.silence_frames);
    printf("Oversized requests: %llu\n",
           (unsigned long long)audio_stream.oversized_requests);
    printf("Backend stopped cleanly.\n");
    for (;;) thd_sleep(1000);
}

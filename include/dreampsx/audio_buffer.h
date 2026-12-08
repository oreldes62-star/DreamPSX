#ifndef DREAMPSX_AUDIO_BUFFER_H
#define DREAMPSX_AUDIO_BUFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#define PSX_AUDIO_BUFFER_CAPACITY_FRAMES 4096u
#define PSX_AUDIO_CHANNEL_COUNT 2u

typedef struct {
    int16_t samples[PSX_AUDIO_BUFFER_CAPACITY_FRAMES * PSX_AUDIO_CHANNEL_COUNT];
    /* Single-producer/single-consumer counters: producer publishes write_index,
     * callback publishes read_index. Counters intentionally wrap modulo 2^32. */
    atomic_uint read_index;
    atomic_uint write_index;
    atomic_uint frame_count; /* Approximate occupancy/diagnostic snapshot. */
    /* Producer-owned / consumer-owned diagnostics; inspect only while stopped. */
    uint64_t dropped_frames;
    uint64_t underrun_frames;
    bool initialized;
} PsxAudioBuffer;

/* Bounded interleaved stereo SPSC queue. One producer and one consumer may
 * access it concurrently. Reset/init require both sides to be stopped. */
bool psx_audio_buffer_init(PsxAudioBuffer *buffer);
void psx_audio_buffer_reset(PsxAudioBuffer *buffer);
/* Writes as many frames as fit and returns the number accepted. */
size_t psx_audio_buffer_write(PsxAudioBuffer *buffer,
                              const int16_t *interleaved_stereo,
                              size_t frame_count);
/* Reads available frames, zero-fills any shortfall, and returns frames read. */
size_t psx_audio_buffer_read(PsxAudioBuffer *buffer,
                             int16_t *interleaved_stereo,
                             size_t frame_capacity);

#endif

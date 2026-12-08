#include "dreampsx/audio_buffer.h"

#include <string.h>

bool psx_audio_buffer_init(PsxAudioBuffer *buffer)
{
    if (!buffer) return false;
    memset(buffer->samples, 0, sizeof(buffer->samples));
    atomic_init(&buffer->read_index, 0u);
    atomic_init(&buffer->write_index, 0u);
    atomic_init(&buffer->frame_count, 0u);
    atomic_init(&buffer->dropped_frames, 0u);
    atomic_init(&buffer->underrun_frames, 0u);
    buffer->initialized = true;
    return true;
}

void psx_audio_buffer_reset(PsxAudioBuffer *buffer)
{
    if (!buffer || !buffer->initialized) return;
    /* The stream must be stopped before reset; this is not a concurrent op. */
    atomic_store_explicit(&buffer->read_index, 0u, memory_order_relaxed);
    atomic_store_explicit(&buffer->write_index, 0u, memory_order_relaxed);
    atomic_store_explicit(&buffer->frame_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&buffer->dropped_frames, 0u, memory_order_relaxed);
    atomic_store_explicit(&buffer->underrun_frames, 0u, memory_order_relaxed);
    memset(buffer->samples, 0, sizeof(buffer->samples));
}

size_t psx_audio_buffer_write(PsxAudioBuffer *buffer,
                              const int16_t *interleaved_stereo,
                              size_t frame_count)
{
    uint32_t write_index;
    uint32_t read_index;
    size_t accepted;

    if (!buffer || !buffer->initialized ||
        (!interleaved_stereo && frame_count != 0u))
        return 0u;

    write_index = atomic_load_explicit(&buffer->write_index,
                                       memory_order_relaxed);
    read_index = atomic_load_explicit(&buffer->read_index,
                                      memory_order_acquire);
    accepted = frame_count;
    {
        const uint32_t used = write_index - read_index;
        const size_t free_frames = used >= PSX_AUDIO_BUFFER_CAPACITY_FRAMES ?
            0u : PSX_AUDIO_BUFFER_CAPACITY_FRAMES - used;
        if (accepted > free_frames) accepted = free_frames;
    }

    for (size_t i = 0u; i < accepted; ++i) {
        const uint32_t slot = (write_index + (uint32_t)i) %
                             PSX_AUDIO_BUFFER_CAPACITY_FRAMES;
        buffer->samples[slot * 2u] = interleaved_stereo[i * 2u];
        buffer->samples[slot * 2u + 1u] = interleaved_stereo[i * 2u + 1u];
    }
    atomic_fetch_add_explicit(&buffer->frame_count, (uint32_t)accepted,
                              memory_order_relaxed);
    atomic_fetch_add_explicit(&buffer->dropped_frames,
                              (uint64_t)(frame_count - accepted),
                              memory_order_relaxed);
    /* Publish sample writes only after the complete accepted range is ready. */
    atomic_store_explicit(&buffer->write_index,
                          write_index + (uint32_t)accepted,
                          memory_order_release);
    return accepted;
}

size_t psx_audio_buffer_read(PsxAudioBuffer *buffer,
                             int16_t *interleaved_stereo,
                             size_t frame_capacity)
{
    uint32_t read_index;
    uint32_t write_index;
    size_t available;

    if (!buffer || !buffer->initialized ||
        (!interleaved_stereo && frame_capacity != 0u))
        return 0u;

    read_index = atomic_load_explicit(&buffer->read_index,
                                      memory_order_relaxed);
    write_index = atomic_load_explicit(&buffer->write_index,
                                       memory_order_acquire);
    available = write_index - read_index;
    if (available > PSX_AUDIO_BUFFER_CAPACITY_FRAMES)
        available = PSX_AUDIO_BUFFER_CAPACITY_FRAMES;
    if (available > frame_capacity) available = frame_capacity;

    for (size_t i = 0u; i < available; ++i) {
        const uint32_t slot = (read_index + (uint32_t)i) %
                             PSX_AUDIO_BUFFER_CAPACITY_FRAMES;
        interleaved_stereo[i * 2u] = buffer->samples[slot * 2u];
        interleaved_stereo[i * 2u + 1u] = buffer->samples[slot * 2u + 1u];
    }
    for (size_t i = available; i < frame_capacity; ++i) {
        interleaved_stereo[i * 2u] = 0;
        interleaved_stereo[i * 2u + 1u] = 0;
    }

    atomic_fetch_sub_explicit(&buffer->frame_count, (uint32_t)available,
                              memory_order_relaxed);
    atomic_fetch_add_explicit(&buffer->underrun_frames,
                              (uint64_t)(frame_capacity - available),
                              memory_order_relaxed);
    /* Release slots only after the callback has finished copying them. */
    atomic_store_explicit(&buffer->read_index,
                          read_index + (uint32_t)available,
                          memory_order_release);
    return available;
}

#include "dreampsx/dreamcast_audio_stream.h"

#include <string.h>

bool psx_dreamcast_audio_stream_init(PsxDreamcastAudioStream *stream,
                                     PsxAudioBuffer *source)
{
    if (!stream || !source || !source->initialized) return false;
    memset(stream, 0, sizeof(*stream));
    stream->source = source;
    stream->initialized = true;
    return true;
}

void psx_dreamcast_audio_stream_reset(PsxDreamcastAudioStream *stream)
{
    if (!stream || !stream->initialized) return;
    memset(stream->pcm, 0, sizeof(stream->pcm));
    stream->callback_count = 0u;
    stream->silence_frames = 0u;
    stream->oversized_requests = 0u;
}

void *psx_dreamcast_audio_stream_callback(PsxDreamcastAudioStream *stream,
                                          int samples_requested,
                                          int *samples_received)
{
    size_t requested_bytes;
    size_t requested_frames;
    size_t available;
    const size_t bytes_per_frame =
        PSX_AUDIO_CHANNEL_COUNT * sizeof(int16_t);
    if (samples_received) *samples_received = 0;
    if (!stream || !stream->initialized || !stream->source ||
        !stream->source->initialized || !samples_received ||
        samples_requested < 0)
        return NULL;

    requested_bytes = (size_t)samples_requested;
    if (requested_bytes >
        PSX_DREAMCAST_AUDIO_CALLBACK_MAX_FRAMES * bytes_per_frame) {
        requested_bytes =
            PSX_DREAMCAST_AUDIO_CALLBACK_MAX_FRAMES * bytes_per_frame;
        stream->oversized_requests++;
    }
    /* KOS requests byte counts. Ignore an incomplete trailing frame rather
     * than returning a buffer whose stereo channel alignment is ambiguous. */
    requested_bytes -= requested_bytes % bytes_per_frame;
    requested_frames = requested_bytes / bytes_per_frame;

    if (stream->target_frames != 0u && requested_frames != 0u) {
        const uint32_t level = atomic_load_explicit(&stream->source->write_index, memory_order_acquire) -
                               atomic_load_explicit(&stream->source->read_index, memory_order_relaxed);
        const int32_t target = (int32_t)stream->target_frames;
        int32_t adj = ((int32_t)level - target) * 2621 / target;            /* 2621 = 4 % de 65536 */
        uint32_t step, pos = 0u, take;
        if (adj > 2621) adj = 2621; else if (adj < -2621) adj = -2621;
        step = (uint32_t)(65536 + adj);
        take = (uint32_t)(((uint64_t)step * requested_frames) >> 16);
        if (take != 0u && take <= level) {
            (void)psx_audio_buffer_read(stream->source, stream->work, take);
            for (size_t i = 0u; i < requested_frames; ++i, pos += step) {
                const uint32_t k = pos >> 16, k1 = k + 1u < take ? k + 1u : take - 1u;
                const int32_t f = (int32_t)((pos & 0xffffu) >> 2);          /* 14 bits : le produit tient dans 32 bits */
                const uint32_t k0 = k < take ? k : take - 1u;
                for (unsigned ch = 0u; ch < 2u; ++ch) {
                    const int32_t a = stream->work[k0 * 2u + ch], b = stream->work[k1 * 2u + ch];
                    stream->pcm[i * 2u + ch] = (int16_t)(a + (((b - a) * f) >> 14));
                }
            }
            stream->callback_count++;
            *samples_received = (int)requested_bytes;
            return stream->pcm;
        }
    }
    available = psx_audio_buffer_read(stream->source, stream->pcm,
                                      requested_frames);
    stream->callback_count++;
    stream->silence_frames += (uint64_t)(requested_frames - available);
    *samples_received = (int)requested_bytes;
    return stream->pcm;
}

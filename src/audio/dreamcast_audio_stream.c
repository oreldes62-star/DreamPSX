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

    available = psx_audio_buffer_read(stream->source, stream->pcm,
                                      requested_frames);
    stream->callback_count++;
    stream->silence_frames += (uint64_t)(requested_frames - available);
    *samples_received = (int)requested_bytes;
    return stream->pcm;
}

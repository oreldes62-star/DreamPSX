#ifndef DREAMPSX_DREAMCAST_AUDIO_STREAM_H
#define DREAMPSX_DREAMCAST_AUDIO_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dreampsx/audio_buffer.h"

/* KallistiOS snd_stream_callback_t uses byte counts for both request and
 * response, despite the parameter names. The payload is interleaved stereo
 * PCM16; keep the scratch area bounded and 32-byte aligned.
 */
#define PSX_DREAMCAST_AUDIO_CALLBACK_MAX_FRAMES 2048u

typedef struct {
    PsxAudioBuffer *source;
    _Alignas(32) int16_t pcm[PSX_DREAMCAST_AUDIO_CALLBACK_MAX_FRAMES *
                             PSX_AUDIO_CHANNEL_COUNT];
    uint64_t callback_count;
    uint64_t silence_frames;
    uint64_t oversized_requests;
    /* Reserve visee dans la file (trames), 0 = lecture directe. Sinon la lecture accelere ou ralentit de 4 % au plus pour garder cette
     * reserve : une emulation a 97 % ou un pas plus long que les autres ne fait pas de trou dans le son. */
    uint32_t target_frames;
    int16_t work[(PSX_DREAMCAST_AUDIO_CALLBACK_MAX_FRAMES + PSX_DREAMCAST_AUDIO_CALLBACK_MAX_FRAMES / 16u) * PSX_AUDIO_CHANNEL_COUNT];
    bool initialized;
} PsxDreamcastAudioStream;

/* Initialize a host-testable bridge from the machine PCM queue to the
 * KallistiOS interleaved-stream callback contract.
 */
bool psx_dreamcast_audio_stream_init(PsxDreamcastAudioStream *stream,
                                     PsxAudioBuffer *source);
void psx_dreamcast_audio_stream_reset(PsxDreamcastAudioStream *stream);
/* KallistiOS callback contract: requested/received are byte counts. The
 * function converts complete interleaved stereo PCM16 frames and pads short
 * source reads with silence. Returned data is interleaved stereo PCM16.
 */
void *psx_dreamcast_audio_stream_callback(PsxDreamcastAudioStream *stream,
                                          int samples_requested,
                                          int *samples_received);

#endif

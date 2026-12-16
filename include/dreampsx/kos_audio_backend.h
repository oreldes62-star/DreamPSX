#ifndef DREAMPSX_KOS_AUDIO_BACKEND_H
#define DREAMPSX_KOS_AUDIO_BACKEND_H

#include <stdbool.h>
#include "dreampsx/dreamcast_audio_stream.h"

typedef struct {
    int stream_handle;
    bool stream_system_initialized;
    bool initialized;
    bool paused;
} PsxKosAudioBackend;

/* KallistiOS lifecycle wrapper. Build this source with KOS headers/library. */
bool psx_kos_audio_backend_start(PsxKosAudioBackend *backend,
                                 PsxDreamcastAudioStream *stream);
bool psx_kos_audio_backend_poll(PsxKosAudioBackend *backend);
void psx_kos_audio_backend_stop(PsxKosAudioBackend *backend);
/* Pause / reprise du flux (emulation trop lente : le flux ne sert a rien et coute du temps CPU). */
void psx_kos_audio_backend_pause(PsxKosAudioBackend *backend);
void psx_kos_audio_backend_resume(PsxKosAudioBackend *backend);
bool psx_kos_audio_backend_paused(const PsxKosAudioBackend *backend);

#endif

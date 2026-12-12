#include <kos.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dreampsx/disc_image.h"
#include "dreampsx/machine.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include "dreampsx/kos_audio_backend.h"

#define PROBE_STEPS_PER_TICK 2048u
#define AUDIO_FRAMES_PER_VBLANK 735u

static uint8_t psx_ram[PSX_RAM_SIZE];
static uint8_t psx_bios[PSX_BIOS_SIZE];
static uint16_t psx_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxMachine machine;
static PsxDreamcastAudioStream audio_stream;
static PsxKosAudioBackend audio_backend;
static file_t bin_file = FILEHND_INVALID;
static char cue_text[4096];
static size_t cue_size;
static size_t bin_size;

static bool read_bin_at(void *context, size_t offset,
                        void *destination, size_t length)
{
    file_t file = *(const file_t *)context;
    size_t done = 0u;
    if (file == FILEHND_INVALID || offset > 0x7fffffffu ||
        length > 0x7fffffffu - offset ||
        fs_seek(file, (off_t)offset, SEEK_SET) != (off_t)offset)
        return false;
    while (done < length) {
        ssize_t count = fs_read(file, (uint8_t *)destination + done,
                                length - done);
        if (count <= 0) return false;
        done += (size_t)count;
    }
    return true;
}

static bool load_disc_files(void)
{
    file_t cue_file = fs_open("/cd/GAME.CUE", O_RDONLY);
    char filename[128];
    size_t p = 0u, start, length;
    ssize_t size;
    if (cue_file == FILEHND_INVALID) {
        printf("DISC ERROR: GAME.CUE missing\n");
        return false;
    }
    size = fs_total(cue_file);
    if (size <= 0 || (size_t)size > sizeof(cue_text)) {
        fs_close(cue_file);
        printf("DISC ERROR: invalid CUE size\n");
        return false;
    }
    while (p < (size_t)size) {
        ssize_t n = fs_read(cue_file, cue_text + p, (size_t)size - p);
        if (n <= 0) break;
        p += (size_t)n;
    }
    fs_close(cue_file);
    if (p != (size_t)size) return false;
    cue_size = p;

    /* The redistributable test CUE has one quoted root-level BIN filename. */
    {
        const char *file_line = strstr(cue_text, "FILE \"");
        if (!file_line) file_line = strstr(cue_text, "file \"");
        if (!file_line) {
            printf("DISC ERROR: CUE FILE line missing\n");
            return false;
        }
        start = (size_t)(file_line - cue_text) + 6u;
        p = start;
        while (p < cue_size && cue_text[p] != '\"') ++p;
        length = p - start;
        if (p >= cue_size || length == 0u || length >= sizeof(filename) ||
            memchr(cue_text + start, '/', length) ||
            memchr(cue_text + start, '\\', length)) {
            printf("DISC ERROR: unsupported BIN path\n");
            return false;
        }
        memcpy(filename, cue_text + start, length);
        filename[length] = '\0';
    }
    {
        char path[160];
        if (snprintf(path, sizeof(path), "/cd/%s", filename) >= (int)sizeof(path))
            return false;
        bin_file = fs_open(path, O_RDONLY);
    }
    if (bin_file == FILEHND_INVALID) {
        printf("DISC ERROR: referenced BIN missing\n");
        return false;
    }
    size = fs_total(bin_file);
    if (size <= 0) return false;
    bin_size = (size_t)size;
    printf("DISC: CUE/BIN opened (%lu bytes)\n", (unsigned long)bin_size);
    return true;
}

int main(int argc, char **argv)
{
    PsxBootConfig config;
    (void)argc;
    (void)argv;

    vid_set_mode(DM_320x240, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DREAMPSX - PS1 HOMEBREW BOOT PROBE\n");
    printf("Initializing PS1 machine...\n");

    if (!psx_machine_init(&machine, psx_ram, sizeof(psx_ram),
                          psx_bios, sizeof(psx_bios), psx_vram,
                          PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT)) {
        printf("CORE INIT: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    printf("CORE INIT: OK\n");

    if (!load_disc_files() ||
        !psx_machine_boot_from_cue_reader(&machine, cue_text, cue_size,
            bin_size, read_bin_at, &bin_file, &config)) {
        printf("PS1 DISC BOOT: FAILED\n");
        for (;;) thd_sleep(1000);
    }

    if (!psx_gpu_gp1_write(&machine.gpu, 0x05000000u) ||
        !psx_gpu_gp1_write(&machine.gpu, 0x060c0200u) ||
        !psx_gpu_gp1_write(&machine.gpu, 0x07040010u) ||
        !psx_gpu_gp1_write(&machine.gpu, 0x08000001u) ||
        !psx_gpu_gp1_write(&machine.gpu, 0x03000000u)) {
        printf("GPU SETUP: FAILED\n");
        for (;;) thd_sleep(1000);
    }

    printf("PS1 DISC BOOT: OK\n");
    printf("ENTRY: %08lx\n", (unsigned long)machine.cpu.pc);
    printf("Expected: red square on PS1 framebuffer\n");

    if (!psx_dreamcast_audio_stream_init(&audio_stream, &machine.audio_output)) {
        printf("AUDIO STREAM INIT: FAILED\\n");
        for (;;) thd_sleep(1000);
    }
    /* Prime the stream before AICA starts requesting callback blocks. */
    for (size_t remaining = PSX_AUDIO_BUFFER_CAPACITY_FRAMES;
         remaining != 0u;) {
        size_t queued = 0u;
        const size_t chunk = remaining > 128u ? 128u : remaining;
        if (!psx_machine_render_audio(&machine, chunk, &queued) || queued != chunk) {
            printf("SPU AUDIO PREFILL: FAILED\\n");
            for (;;) thd_sleep(1000);
        }
        remaining -= chunk;
    }
    if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) {
        printf("AICA START: FAILED\\n");
        for (;;) thd_sleep(1000);
    }
    printf("PS1 SPU -> AICA: RUNNING\\n");

    for (;;) {
        for (unsigned step = 0u; step < PROBE_STEPS_PER_TICK; ++step) {
            if (!psx_machine_step(&machine)) {
                printf("PS1 CPU FAULT: PC=%08lx BADVADDR=%08lx\n",
                       (unsigned long)machine.cpu.pc,
                       (unsigned long)machine.cpu.fault_address);
                for (;;) thd_sleep(1000);
            }
        }
        {
            size_t queued = 0u;
            if (!psx_kos_audio_backend_poll(&audio_backend) ||
                !psx_machine_render_audio(&machine, AUDIO_FRAMES_PER_VBLANK,
                                          &queued) ||
                queued != AUDIO_FRAMES_PER_VBLANK) {
                printf("SPU/AICA RUNTIME: FAILED\\n");
                psx_kos_audio_backend_stop(&audio_backend);
                for (;;) thd_sleep(1000);
            }
        }
        if (!vram_s ||
            !psx_gpu_scanout_rgb565(&machine.gpu, 320u, 240u,
                                    vram_s, 320u)) {
            printf("VIDEO SCANOUT: FAILED\n");
            for (;;) thd_sleep(1000);
        }
        vid_waitvbl();

    }
}

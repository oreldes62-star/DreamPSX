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
static file_t bin_files[PSX_DISC_MAX_FILES];
static char bin_names[PSX_DISC_MAX_FILES][128];
static size_t bin_sizes[PSX_DISC_MAX_FILES];
static PsxDiscFileSource bin_sources[PSX_DISC_MAX_FILES];
static size_t bin_count;
static char cue_text[4096];
static size_t cue_size;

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

static char cue_upper(char value)
{
    if (value >= 'a' && value <= 'z')
        return (char)(value - ('a' - 'A'));
    return value;
}

static bool cue_text_equal(const char *text, size_t length,
                           const char *expected)
{
    size_t i;
    for (i = 0u; i < length && expected[i] != '\0'; ++i)
        if (cue_upper(text[i]) != cue_upper(expected[i])) return false;
    return i == length && expected[i] == '\0';
}

static bool cue_bin_filenames(const char *cue, size_t size,
                              char names[PSX_DISC_MAX_FILES][128],
                              size_t *count_out)
{
    size_t position = 0u, count = 0u;
    if (!cue || !names || !count_out) return false;
    while (position < size) {
        size_t end = position, p, name_start, name_length;
        while (end < size && cue[end] != '\n') ++end;
        p = position;
        while (p < end && (cue[p] == ' ' || cue[p] == '\t' ||
                           cue[p] == '\r')) ++p;
        if (end - p >= 4u && cue_text_equal(cue + p, 4u, "FILE") &&
            (p + 4u == end || cue[p + 4u] == ' ' ||
             cue[p + 4u] == '\t')) {
            p += 4u;
            while (p < end && (cue[p] == ' ' || cue[p] == '\t')) ++p;
            if (p >= end || cue[p++] != '"') return false;
            name_start = p;
            while (p < end && cue[p] != '"') ++p;
            name_length = p - name_start;
            if (p >= end || name_length == 0u ||
                name_length >= sizeof(names[0]) ||
                memchr(cue + name_start, '/', name_length) != NULL ||
                memchr(cue + name_start, '\\', name_length) != NULL ||
                count >= PSX_DISC_MAX_FILES)
                return false;
            memcpy(names[count], cue + name_start, name_length);
            names[count][name_length] = '\0';
            ++p;
            while (p < end && (cue[p] == ' ' || cue[p] == '\t')) ++p;
            if (!cue_text_equal(cue + p, end - p, "BINARY")) return false;
            for (size_t i = 0u; i < count; ++i) {
                size_t j = 0u;
                while (names[i][j] && names[count][j] &&
                       cue_upper(names[i][j]) == cue_upper(names[count][j]))
                    ++j;
                if (names[i][j] == '\0' && names[count][j] == '\0')
                    return false;
            }
            ++count;
        }
        position = end + (end < size ? 1u : 0u);
    }
    *count_out = count;
    return count != 0u;
}

static bool load_disc_files(void)
{
    file_t cue_file;
    ssize_t size;
    size_t completed = 0u;

    for (size_t i = 0u; i < PSX_DISC_MAX_FILES; ++i)
        bin_files[i] = FILEHND_INVALID;

    cue_file = fs_open("/cd/GAME.CUE", O_RDONLY);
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
    while (completed < (size_t)size) {
        ssize_t n = fs_read(cue_file, cue_text + completed,
                            (size_t)size - completed);
        if (n <= 0) break;
        completed += (size_t)n;
    }
    fs_close(cue_file);
    if (completed != (size_t)size ||
        !cue_bin_filenames(cue_text, completed, bin_names, &bin_count)) {
        printf("DISC ERROR: invalid CUE or unsupported BIN entry\n");
        return false;
    }
    cue_size = completed;

    for (size_t i = 0u; i < bin_count; ++i) {
        char path[160];
        ssize_t bin_size;
        if (snprintf(path, sizeof(path), "/cd/%s", bin_names[i]) >=
            (int)sizeof(path)) {
            printf("DISC ERROR: BIN path too long\n");
            return false;
        }
        bin_files[i] = fs_open(path, O_RDONLY);
        if (bin_files[i] == FILEHND_INVALID) {
            printf("DISC ERROR: referenced BIN missing: %s\n", path);
            return false;
        }
        bin_size = fs_total(bin_files[i]);
        if (bin_size <= 0 || (uint64_t)bin_size > 0x7fffffffu) {
            printf("DISC ERROR: invalid BIN size: %s\n", path);
            return false;
        }
        bin_sizes[i] = (size_t)bin_size;
        bin_sources[i].name = bin_names[i];
        bin_sources[i].source = NULL;
        bin_sources[i].source_size = bin_sizes[i];
        bin_sources[i].read_at = read_bin_at;
        bin_sources[i].read_context = &bin_files[i];
        printf("DISC: BIN %lu opened (%s, %lu bytes)\n",
               (unsigned long)(i + 1u), bin_names[i],
               (unsigned long)bin_sizes[i]);
    }
    printf("DISC: %lu BIN file(s) ready for multi-file boot\n",
           (unsigned long)bin_count);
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
        !psx_machine_boot_from_cue_files(&machine, cue_text, cue_size,
            bin_sources, bin_count, &config)) {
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
        printf("AUDIO STREAM INIT: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    /* Prime the stream before AICA starts requesting callback blocks. */
    for (size_t remaining = PSX_AUDIO_BUFFER_CAPACITY_FRAMES;
         remaining != 0u;) {
        size_t queued = 0u;
        const size_t chunk = remaining > 128u ? 128u : remaining;
        if (!psx_machine_render_audio(&machine, chunk, &queued) || queued != chunk) {
            printf("SPU AUDIO PREFILL: FAILED\n");
            for (;;) thd_sleep(1000);
        }
        remaining -= chunk;
    }
    if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) {
        printf("AICA START: FAILED\n");
        for (;;) thd_sleep(1000);
    }
    printf("PS1 SPU -> AICA: RUNNING\n");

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
                printf("SPU/AICA RUNTIME: FAILED\n");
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

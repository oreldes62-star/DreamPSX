#include "dreampsx/fast_cpu.h"
#include <kos.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dreampsx/audio_buffer.h"
#include "dreampsx/disc_image.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include "dreampsx/kos_audio_backend.h"
#include "dreampsx/machine.h"

#define TICK_CYCLES 338688u
#define AUDIO_PREFILL_FRAMES PSX_AUDIO_BUFFER_CAPACITY_FRAMES

static uint8_t ram[PSX_RAM_SIZE] __attribute__((aligned(32)));
static uint8_t bios[PSX_BIOS_SIZE] __attribute__((aligned(32)));
static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
static PsxMachine machine;
static PsxDiscImage disc;
static PsxDreamcastAudioStream audio_stream;
static PsxKosAudioBackend audio_backend;
static file_t bin_file = FILEHND_INVALID;
static size_t bin_size;
static char cue_text[4096];
static size_t cue_size;

static bool read_at(void *context, size_t offset, void *dst, size_t length)
{
    file_t f = *(file_t *)context;
    size_t done = 0;
    if (f == FILEHND_INVALID || offset > 0x7fffffffu ||
        length > 0x7fffffffu - offset ||
        fs_seek(f, (off_t)offset, SEEK_SET) != (off_t)offset) return false;
    while (done < length) {
        ssize_t n = fs_read(f, (uint8_t *)dst + done, length - done);
        if (n <= 0) return false;
        done += (size_t)n;
    }
    return true;
}

/* This frontend accepts one root-level BIN referenced by GAME.CUE. */
static bool open_disc(void)
{
    file_t f = fs_open("/cd/GAME.CUE", O_RDONLY);
    if (f == FILEHND_INVALID) return false;
    ssize_t n = fs_total(f);
    if (n <= 0 || (size_t)n >= sizeof(cue_text)) { fs_close(f); return false; }
    size_t done = 0;
    while (done < (size_t)n) {
        ssize_t got = fs_read(f, cue_text + done, (size_t)n - done);
        if (got <= 0) break;
        done += (size_t)got;
    }
    fs_close(f);
    if (done != (size_t)n) return false;
    cue_size = done;

    /* Extract FILE "name.bin" BINARY; reject paths and malformed CUEs. */
    const char *p = cue_text;
    const char *end = cue_text + cue_size;
    while (p + 5 < end && !((p[0]=='F'||p[0]=='f') &&
           (p[1]=='I'||p[1]=='i') && (p[2]=='L'||p[2]=='l') &&
           (p[3]=='E'||p[3]=='e') && (p[4]==' '||p[4]=='\t'))) ++p;
    if (p + 6 >= end) return false;
    p += 5;
    while (p < end && (*p==' ' || *p=='\t')) ++p;
    if (p >= end || *p++ != '"') return false;
    char name[128]; size_t len = 0;
    while (p < end && *p != '"' && len + 1 < sizeof(name)) {
        if (*p=='/' || *p=='\\') return false;
        name[len++] = *p++;
    }
    if (p >= end || *p != '"' || len == 0) return false;
    name[len] = 0;
    char path[160];
    if (snprintf(path, sizeof(path), "/cd/%s", name) >= (int)sizeof(path))
        return false;
    bin_file = fs_open(path, O_RDONLY);
    if (bin_file == FILEHND_INVALID) return false;
    off_t size = fs_total(bin_file);
    if (size <= 0) { fs_close(bin_file); bin_file=FILEHND_INVALID; return false; }
    bin_size = (size_t)size;
    return psx_disc_mount_cue_reader(&disc, cue_text, cue_size, bin_size,
                                     read_at, &bin_file);
}

static bool load_bios(void)
{
    file_t f = fs_open("/cd/PSXBIOS.BIN", O_RDONLY);
    if (f == FILEHND_INVALID) return false;
    if (fs_total(f) != (ssize_t)sizeof(bios)) { fs_close(f); return false; }
    size_t done = 0;
    while (done < sizeof(bios)) {
        ssize_t n = fs_read(f, bios + done, sizeof(bios) - done);
        if (n <= 0) break;
        done += (size_t)n;
    }
    fs_close(f);
    return done == sizeof(bios);
}

/* Sortie video par le PowerVR : l'image affichee par le GPU PS1 est copiee dans une texture RGB565, puis dessinee
 * comme un quad plein ecran. Le PVR fait la mise a l'echelle (filtre bilineaire) : plus de blit logiciel 320x240. */
#define PVR_TEX_W 1024u
#define PVR_TEX_H 512u
static uint16_t stage[PVR_TEX_W * PVR_TEX_H] __attribute__((aligned(32)));
static pvr_ptr_t pvr_tex;

static bool pvr_present_init(void)
{
    pvr_init_defaults();
    pvr_set_bg_color(0.0f, 0.0f, 0.0f);
    pvr_tex = pvr_mem_malloc(PVR_TEX_W * PVR_TEX_H * 2u);
    return pvr_tex != NULL;
}

static bool present_frame(void)
{
    PsxGpuDisplayModeInfo mi;
    unsigned w = 320u, h = 240u;
    if (psx_gpu_get_display_mode_info(&machine.gpu, &mi) && mi.width && mi.height) {
        w = mi.width; h = mi.height;
    }
    if (w > 640u) w = 640u;
    if (h > 480u) h = 480u;
    const unsigned tw = w <= 512u ? 512u : 1024u;
    const unsigned th = h <= 256u ? 256u : 512u;
    if (!psx_gpu_scanout_rgb565(&machine.gpu, w, h, stage, tw)) return false;

    pvr_wait_ready();
    pvr_txr_load(stage, pvr_tex, tw * h * 2u);
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_OP_POLY);

    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    pvr_vertex_t v;
    pvr_poly_cxt_txr(&cxt, PVR_LIST_OP_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED,
                     (int)tw, (int)th, pvr_tex, PVR_FILTER_BILINEAR);
    pvr_poly_compile(&hdr, &cxt);
    pvr_prim(&hdr, sizeof(hdr));
    const float u1 = (float)w / (float)tw, v1 = (float)h / (float)th;
    memset(&v, 0, sizeof v);
    v.argb = 0xffffffffu;
    v.z = 1.0f;
    v.flags = PVR_CMD_VERTEX;
    v.x = 0.0f;   v.y = 0.0f;   v.u = 0.0f; v.v = 0.0f; pvr_prim(&v, sizeof(v));
    v.x = 640.0f; v.y = 0.0f;   v.u = u1;   v.v = 0.0f; pvr_prim(&v, sizeof(v));
    v.x = 0.0f;   v.y = 480.0f; v.u = 0.0f; v.v = v1;   pvr_prim(&v, sizeof(v));
    v.flags = PVR_CMD_VERTEX_EOL;
    v.x = 640.0f; v.y = 480.0f; v.u = u1;   v.v = v1;   pvr_prim(&v, sizeof(v));

    pvr_list_finish();
    pvr_scene_finish();
    return true;
}

/* Manette Dreamcast -> manette PS1 numerique (boutons actifs a l'etat bas) :
 * A=croix B=rond X=carre Y=triangle, croix directionnelle, gachettes = L1/R1, START = START. Y+START = SELECT. */
static void poll_pad(void)
{
    maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    cont_state_t *st = dev ? (cont_state_t *)maple_dev_status(dev) : NULL;
    uint16_t b = 0xffffu;
    if (st) {
        const uint32_t k = st->buttons;
        if (k & CONT_A) b &= (uint16_t)~(1u << 14);
        if (k & CONT_B) b &= (uint16_t)~(1u << 13);
        if (k & CONT_X) b &= (uint16_t)~(1u << 15);
        if (k & CONT_Y) b &= (uint16_t)~(1u << 12);
        if (k & CONT_START) b &= (uint16_t)~(1u << 3);
        if ((k & CONT_START) && (k & CONT_Y)) { b |= (uint16_t)((1u << 3) | (1u << 12)); b &= (uint16_t)~(1u << 0); }
        if (k & CONT_DPAD_UP) b &= (uint16_t)~(1u << 4);
        if (k & CONT_DPAD_RIGHT) b &= (uint16_t)~(1u << 5);
        if (k & CONT_DPAD_DOWN) b &= (uint16_t)~(1u << 6);
        if (k & CONT_DPAD_LEFT) b &= (uint16_t)~(1u << 7);
        if (st->ltrig > 128) b &= (uint16_t)~(1u << 10);
        if (st->rtrig > 128) b &= (uint16_t)~(1u << 11);
    }
    psx_sio0_set_buttons(&machine.sio, b);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!pvr_present_init()) return 9;

    if (!load_bios()) return 10;
    if (!psx_machine_init(&machine, ram, sizeof(ram), bios, sizeof(bios),
                          vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT))
        return 11;
    psx_machine_reset(&machine);
    /* Latences materielles realistes, indispensables aux vrais BIOS/jeux (voir tools/boot_bios) */
    psx_cdrom_set_command_latency(&machine.cdrom, 50000u);
    psx_sio0_set_ack_delay(&machine.sio, 300u);

    if (!open_disc()) return 12;
    if (!psx_cdrom_mount_disc(&machine.cdrom, &disc)) return 13;
    psx_irq_set_line(&machine.irq, 2u, psx_cdrom_irq_output(&machine.cdrom));
    psx_machine_refresh_interrupts(&machine);

    if (!psx_dreamcast_audio_stream_init(&audio_stream, &machine.audio_output))
        return 14;
    size_t remaining = AUDIO_PREFILL_FRAMES;
    while (remaining) {
        size_t frames = remaining > 441u ? 441u : remaining;
        if (!psx_machine_advance_system_cycles(&machine, (uint32_t)(frames * 768u)))
            return 15;
        remaining -= frames;
    }
    if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) return 16;

    for (;;) {
        poll_pad();
        /* mode rapide : instructions simples en ligne, cas rares via le coeur precis */
        if (!psx_fast_run(&machine, (uint32_t)TICK_CYCLES)) {
            psx_kos_audio_backend_stop(&audio_backend);
            return 17;
        }
        if (!present_frame() || !psx_kos_audio_backend_poll(&audio_backend)) {
            psx_kos_audio_backend_stop(&audio_backend);
            return 18;
        }
        thd_sleep(10);
    }
}

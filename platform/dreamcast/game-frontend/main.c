#include "dreampsx/fast_cpu.h"
#include "dreampsx/jit.h"
#include <kos.h>
#include <dc/cdrom.h>
#ifdef DREAMPSX_HWGPU
#include "hw_pvr.h"
#endif
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dreampsx/audio_buffer.h"
#include "dreampsx/disc_image.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include "dreampsx/kos_audio_backend.h"
#include "dreampsx/machine.h"
static char g_prof2[64] = "", g_prof3[64] = "", g_prof4[80] = "";

#define TICK_CYCLES 338688u
#define AUDIO_START_FRAMES 7680u         /* de quoi remplir le tampon de l'AICA et garder 70 ms d'avance */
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

/* Images GDI : KallistiOS cherche le systeme de fichiers dans la zone basse densite (piste 1). Sur un GD-ROM, les fichiers du jeu sont
 * dans la zone haute densite (piste 3). L'edition de liens remplace cdrom_read_toc par cette version (voir --wrap dans le Makefile). */
int __real_cdrom_read_toc(cd_toc_t *toc, bool high_density);
int __wrap_cdrom_read_toc(cd_toc_t *toc, bool high_density);
int __wrap_cdrom_read_toc(cd_toc_t *toc, bool high_density)
{
    int status = 0, type = 0;
    if (!high_density && cdrom_get_status(&status, &type) == ERR_OK && type == CD_GDROM && __real_cdrom_read_toc(toc, true) == ERR_OK &&
        cdrom_locate_data_track(toc) != 0u) return ERR_OK;
    return __real_cdrom_read_toc(toc, high_density);
}

/* Diagnostic : messages d'etape a l'ecran (framebuffer) avant l'initialisation du PowerVR. */
static bool g_pvr_on;

static void stage_msg(const char *m)
{
    dbgio_printf("%s\n", m);
}

static void fail_screen(int code, const char *m)
{
    dbgio_dev_select("scif");
    dbgio_printf("\nERREUR %d : %s\n", code, m);      /* aussi sur le port serie */
    if (g_pvr_on) { pvr_shutdown(); vid_set_mode(DM_640x480, PM_RGB565); dbgio_dev_select("fb"); g_pvr_on = false; }
    dbgio_printf("\nERREUR %d : %s\n", code, m);
    for (;;) thd_sleep(1000);
}

/* Lecture sur le GD-ROM. Un tampon aligne sur 32 octets est lu par DMA, en flux continu, sans occuper le SH4. Si cette voie echoue,
 * on passe pour de bon par un tampon non aligne : KallistiOS lit alors secteur par secteur (plus lent). */
static uint8_t g_bounce_raw[32768u + 64u] __attribute__((aligned(32)));
#define BOUNCE (g_bounce_raw + 4)
#define BOUNCE_SIZE 32768u
static bool g_dma_bad;
static size_t g_file_pos = (size_t)-1;   /* position reelle dans GAME.BIN : un fs_seek inutile couperait le flux */

static bool safe_read(file_t f, size_t off, uint8_t *dst, size_t length)
{
    size_t done = 0;
    if (!g_dma_bad && ((uintptr_t)dst & 31u) == 0u) {
        if (g_file_pos == off || fs_seek(f, (off_t)off, SEEK_SET) == (off_t)off) {
            while (done < length) {
                const ssize_t n = fs_read(f, dst + done, length - done);
                if (n <= 0) break;
                done += (size_t)n;
            }
        }
        if (done == length) { g_file_pos = off + length; return true; }
        g_dma_bad = true; done = 0;
    }
    g_file_pos = (size_t)-1;
    if (fs_seek(f, (off_t)off, SEEK_SET) != (off_t)off) return false;
    while (done < length) {
        size_t want = length - done;
        if (want > BOUNCE_SIZE) want = BOUNCE_SIZE;
        ssize_t n = fs_read(f, BOUNCE, want);
        if (n <= 0) return false;
        memcpy(dst + done, BOUNCE, (size_t)n);
        done += (size_t)n;
    }
    return true;
}

/* Autre fichier que GAME.BIN, lu depuis son debut. */
static bool safe_read_file(file_t f, uint8_t *dst, size_t length)
{
    g_file_pos = (size_t)-1;
    const bool ok = safe_read(f, 0u, dst, length);
    g_file_pos = (size_t)-1;
    return ok;
}

/* Cache de lecture : blocs de 64 Ko (16 blocs, remplacement tournant). Le BIOS PS1 relit les memes secteurs et les jeux lisent
 * surtout a la suite : un fil d'execution lit donc les blocs suivants en avance pendant que l'emulation tourne. */
#define RC_BLK 65536u
#define RC_N 16u
#define RC_AHEAD 2u
static uint8_t g_rc_data[RC_N][RC_BLK] __attribute__((aligned(32)));
static uint32_t g_rc_idx[RC_N];
static uint32_t g_rc_len[RC_N];
static volatile bool g_rc_ok[RC_N];
static unsigned g_rc_next;
static volatile unsigned g_rc_pin = RC_N;         /* bloc en cours de copie par l'emulation : ne pas le remplacer */
static uint64_t g_rc_us;            /* temps passe a attendre le disque (affiche : "dsk") */
static uint32_t g_rc_last = 0xfffffffeu;
static volatile uint32_t g_rc_want = 0xffffffffu; /* premier bloc a lire en avance */
static mutex_t g_rc_lock = MUTEX_INITIALIZER;     /* tenu pendant toute lecture du disque */
static semaphore_t g_rc_sem = SEM_INITIALIZER(0);

static bool rc_find(uint32_t blk, unsigned *slot)
{
    for (unsigned i = 0; i < RC_N; i++) if (g_rc_ok[i] && g_rc_idx[i] == blk) { *slot = i; return true; }
    return false;
}

static bool rc_load(file_t f, uint32_t blk, unsigned *slot)      /* g_rc_lock tenu */
{
    const size_t off = (size_t)blk * RC_BLK;
    if (rc_find(blk, slot)) return true;
    if (off >= bin_size) return false;
    size_t len = bin_size - off; if (len > RC_BLK) len = RC_BLK;
    unsigned s = g_rc_next;
    if (s == g_rc_pin) s = (s + 1u) % RC_N;
    g_rc_next = (s + 1u) % RC_N;
    g_rc_ok[s] = false;
    if (!safe_read(f, off, g_rc_data[s], len)) return false;
    g_rc_idx[s] = blk; g_rc_len[s] = (uint32_t)len; g_rc_ok[s] = true;
    *slot = s;
    return true;
}

static void *rc_thread(void *arg)
{
    const file_t f = *(file_t *)arg;
    for (;;) {
        sem_wait(&g_rc_sem);
        for (uint32_t k = 0u; k < RC_AHEAD; k++) {
            unsigned s;
            const uint32_t w = g_rc_want;
            if (w == 0xffffffffu) break;
            mutex_lock(&g_rc_lock);
            (void)rc_load(f, w + k, &s);
            mutex_unlock(&g_rc_lock);
        }
    }
    return NULL;
}

static bool rc_fetch(file_t f, uint32_t blk, unsigned *slot)
{
    g_rc_pin = RC_N;
    if (!rc_find(blk, slot)) {
        const uint64_t t0 = timer_us_gettime64();
        mutex_lock(&g_rc_lock);
        const bool ok = rc_load(f, blk, slot);
        if (ok) g_rc_pin = *slot;
        mutex_unlock(&g_rc_lock);
        g_rc_us += timer_us_gettime64() - t0;
        if (!ok) return false;
    }
    g_rc_pin = *slot;
    if (blk != g_rc_last) {
        const bool seq = blk == g_rc_last + 1u;
        g_rc_last = blk;
        if (seq) { g_rc_want = blk + 1u; if (sem_count(&g_rc_sem) <= 0) sem_signal(&g_rc_sem); }
    }
    return true;
}

static bool read_at(void *context, size_t offset, void *dst, size_t length)
{
    file_t f = *(file_t *)context;
    if (f == FILEHND_INVALID || offset > 0x7fffffffu || length > 0x7fffffffu - offset) return false;
    uint8_t *out = (uint8_t *)dst;
    while (length) {
        unsigned slot;
        const uint32_t blk = (uint32_t)(offset / RC_BLK), in = (uint32_t)(offset % RC_BLK);
        if (!rc_fetch(f, blk, &slot) || in >= g_rc_len[slot]) return false;
        size_t n = g_rc_len[slot] - in; if (n > length) n = length;
        memcpy(out, g_rc_data[slot] + in, n);
        out += n; offset += n; length -= n;
    }
    g_rc_pin = RC_N;
    return true;
}

static bool open_disc(void)
{
    file_t f = fs_open("/cd/GAME.CUE", O_RDONLY);
    if (f == FILEHND_INVALID) return false;
    ssize_t n = fs_total(f);
    if (n <= 0 || (size_t)n >= sizeof(cue_text)) { fs_close(f); return false; }
    size_t done = safe_read_file(f, (uint8_t *)cue_text, (size_t)n) ? (size_t)n : 0u;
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
    {
        kthread_t *const t = thd_create(true, rc_thread, &bin_file);
        if (t) thd_set_prio(t, PRIO_DEFAULT - 1);    /* passe devant l'emulation, mais dort pendant que le lecteur travaille */
    }
    return psx_disc_mount_cue_reader(&disc, cue_text, cue_size, bin_size,
                                     read_at, &bin_file);
}

/* Options d'experimentation : fichier /cd/OPT.TXT facultatif (lettres). n = sans audio AICA. */
static char g_opt[16];
static bool has_opt(char c) { for (const char *p = g_opt; *p; ++p) if (*p == c) return true; return false; }
static void load_opts(void)
{
    file_t f = fs_open("/cd/OPT.TXT", O_RDONLY);
    if (f == FILEHND_INVALID) return;
    ssize_t n = fs_total(f);
    if (n > 0 && n < (ssize_t)sizeof g_opt && safe_read_file(f, (uint8_t *)g_opt, (size_t)n)) g_opt[n] = 0;
    fs_close(f);
}

static bool load_bios(void)
{
    file_t f = fs_open("/cd/PSXBIOS.BIN", O_RDONLY);
    if (f == FILEHND_INVALID) return false;
    if (fs_total(f) != (ssize_t)sizeof(bios)) { fs_close(f); return false; }
    size_t done = safe_read_file(f, bios, sizeof(bios)) ? sizeof(bios) : 0u;
    fs_close(f);
    return done == sizeof(bios);
}

/* Sortie video par le PowerVR : l'image affichee par le GPU PS1 est copiee dans une texture RGB565, puis dessinee
 * comme un quad plein ecran. Le PVR fait la mise a l'echelle (filtre bilineaire) : plus de blit logiciel 320x240. */
#define PVR_TEX_W 1024u
#define PVR_TEX_H 512u
#ifdef DREAMPSX_PVR
static uint16_t stage[PVR_TEX_W * PVR_TEX_H] __attribute__((aligned(32)));
static pvr_ptr_t pvr_tex;
#endif

#if defined(DREAMPSX_HWGPU)
/* Rendu 3D par le PowerVR (voir hw_pvr.c). */
static bool pvr_present_init(void)
{
    g_pvr_on = true;
    return hwpvr_init(&machine);
}

static bool present_frame(void)
{
    static uint64_t t0; static unsigned n; static char txt[40] = "vitesse: ...";
    if (!t0) t0 = timer_ms_gettime64();
    static unsigned lines;
    if (++n >= (lines < 12u ? 20u : 60u)) {
        lines++;
        const uint64_t t1 = timer_ms_gettime64();
        const unsigned ms = (unsigned)(t1 - t0);
        /* temps PS1 reellement emule (une image affichee = 4 pas de 10 ms) */
        static uint64_t c0; const uint64_t c1 = machine.elapsed_system_cycles;
        const unsigned ps = (unsigned)((c1 - c0) / 33869u); c0 = c1;
        snprintf(txt, sizeof txt, "vitesse: %u%% (%u ms/%u ms)", ms ? ps * 100u / ms : 0u, ms, ps);
        t0 = t1; n = 0;
    }
    return hwpvr_present(&machine, txt, g_prof2, g_prof3, g_prof4);
}
#elif !defined(DREAMPSX_PVR)
/* Sortie video LOGICIELLE (mode par defaut) : framebuffer KOS 640x480 RGB565, mise a l'echelle au plus proche voisin.
 * C'est le chemin deja valide dans Flycast par les autres programmes de test. Le chemin PowerVR reste disponible
 * avec -DDREAMPSX_PVR, en attendant sa validation sur Dreamcast. */
static bool pvr_present_init(void) { return vram_s != NULL; }

static bool present_frame(void)
{
    PsxGpuDisplayModeInfo mi;
    unsigned w = 320u, h = 240u;
    static uint16_t sbuf[640u * 480u];
    if (!vram_s) return false;
    if (psx_gpu_get_display_mode_info(&machine.gpu, &mi) && mi.width && mi.height) { w = mi.width; h = mi.height; }
    if (w > 640u) w = 640u;
    if (h > 480u) h = 480u;
    /* ecran PS1 eteint (BIOS au demarrage) : le scanout refuse, on affiche du noir au lieu de s'arreter */
    if (!psx_gpu_scanout_rgb565(&machine.gpu, w, h, sbuf, 640u)) memset(sbuf, 0, sizeof sbuf);
    static unsigned beat = 640u;
    unsigned len = (beat++ / 4u) % 640u;
    for (unsigned y = 0; y < 3u; y++) for (unsigned x = 0; x < len; x++) sbuf[y * 640u + x] = 0x07e0u;
    uint16_t xmap[640];
    for (unsigned x = 0; x < 640u; x++) xmap[x] = (uint16_t)(x * w / 640u);
    for (unsigned y = 0; y < 480u; y++) {
        const uint16_t *src = sbuf + (y * h / 480u) * 640u;
        uint16_t *dst = vram_s + y * 640u;
        for (unsigned x = 0; x < 640u; x++) dst[x] = src[xmap[x]];
    }
    {
        static uint64_t t0; static unsigned n; static char txt[40] = "vitesse: ...";
        if (!t0) t0 = timer_ms_gettime64();
        if (++n >= 20u) {
            const uint64_t t1 = timer_ms_gettime64();
            const unsigned ms = (unsigned)(t1 - t0);
            /* temps PS1 reellement emule (une image affichee = 4 pas de 10 ms) */
        static uint64_t c0; const uint64_t c1 = machine.elapsed_system_cycles;
        const unsigned ps = (unsigned)((c1 - c0) / 33869u); c0 = c1;
        snprintf(txt, sizeof txt, "vitesse: %u%% (%u ms/%u ms)", ms ? ps * 100u / ms : 0u, ms, ps);
            t0 = t1; n = 0;
        }
        bfont_set_foreground_color(0xffffffffu);
        bfont_draw_str(vram_s + 8u * 640u + 8u, 640u, 1, txt);
        bfont_draw_str(vram_s + 8u * 640u + 8u + 30u * 640u, 640u, 1, g_prof2);
        bfont_draw_str(vram_s + 8u * 640u + 8u + 60u * 640u, 640u, 1, g_prof3);
        bfont_draw_str(vram_s + 8u * 640u + 8u + 90u * 640u, 640u, 1, g_prof4);
    }
    vid_waitvbl();
    return true;
}
#else
static bool pvr_present_init(void)
{
    pvr_init_defaults();
    g_pvr_on = true;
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
    /* Temoin d'activite : barre en haut de l'ecran qui avance a chaque image emulee (visible meme si le GPU PS1 n'affiche rien). */
    {
        static unsigned beat = 640u;
        unsigned len = (beat++ / 4u) % w;
        for (unsigned y = 0; y < 3u && y < h; y++)
            for (unsigned x = 0; x < len; x++) stage[y * tw + x] = 0x07e0u;
    }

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
#endif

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


/* Micro-mesures sur la vraie machine (ou Flycast) : donnent le cout de chaque brique. */
#ifdef DREAMPSX_BENCH
static void run_bench(uint32_t *tiny)
{
    char b[96];
    uint64_t t;
    static volatile uint32_t sink;
    static uint32_t mb[1u << 19];
    uint32_t x = 1u;
    unsigned i;

    stage_msg("-- mesures (patiente ~20 s) --");
    t = timer_ms_gettime64();
    for (i = 0; i < 20000000u; i++) x = x * 3u + i;
    sink = x;
    snprintf(b, sizeof b, "A boucle 20M ops : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);

    t = timer_ms_gettime64();
    for (i = 0; i < 4000000u; i++) mb[(i * 37u) & ((1u << 19) - 1u)] = i;
    snprintf(b, sizeof b, "B 4M ecritures 2 Mo : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);

    ((uint16_t *)tiny)[0] = 0x000bu; ((uint16_t *)tiny)[1] = 0x0009u;   /* rts ; nop */
    dcache_flush_range((uintptr_t)tiny, 16); icache_flush_range((uintptr_t)tiny, 16);
    {
        void (*volatile fn)(void) = (void (*)(void))tiny;
        t = timer_ms_gettime64();
        for (i = 0; i < 1000000u; i++) fn();
        snprintf(b, sizeof b, "C 1M appels bloc vide : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);
    }

    t = timer_ms_gettime64();
    for (i = 0; i < 20000u; i++) sink += (uint32_t)timer_us_gettime64();
    snprintf(b, sizeof b, "D 20k lectures timer : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);

    t = timer_ms_gettime64();
    for (i = 0; i < 20000u; i++) psx_machine_advance_system_cycles(&machine, 128u);
    snprintf(b, sizeof b, "E 20k mises a jour periph (128 cyc) : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);

    t = timer_ms_gettime64();
    for (i = 0; i < 20000u; i++) psx_machine_step(&machine);
    snprintf(b, sizeof b, "F 20k pas coeur precis : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);

    t = timer_ms_gettime64();
    psx_fast_run(&machine, 676376u);
    snprintf(b, sizeof b, "G interpreteur rapide 20 ms PS1 : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);

    t = timer_ms_gettime64();
    psx_jit_run(&machine, 676376u);
    snprintf(b, sizeof b, "H dynarec 20 ms PS1 : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);
    t = timer_ms_gettime64();
    psx_jit_run(&machine, 676376u);
    snprintf(b, sizeof b, "I dynarec 20 ms PS1 (2e) : %u ms", (unsigned)(timer_ms_gettime64() - t)); stage_msg(b);
    stage_msg("-- fin des mesures --");
    thd_sleep(15000);
}
#endif

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    vid_set_mode(DM_640x480, PM_RGB565);
    dbgio_dev_select("fb");
    stage_msg("DreamPSX : demarrage");

    stage_msg("1. lecture /cd/PSXBIOS.BIN");
    if (!load_bios()) fail_screen(10, "PSXBIOS.BIN introuvable ou taille != 512 Ko");
    stage_msg("   BIOS lu");
    stage_msg("2. init machine");
    if (!psx_machine_init(&machine, ram, sizeof(ram), bios, sizeof(bios),
                          vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT))
        fail_screen(11, "psx_machine_init");
    psx_machine_reset(&machine);
    /* Latences materielles realistes, indispensables aux vrais BIOS/jeux (voir tools/boot_bios) */
    psx_cdrom_set_command_latency(&machine.cdrom, 50000u);
    psx_sio0_set_ack_delay(&machine.sio, 300u);

    stage_msg("3. ouverture GAME.CUE / BIN");
    if (!open_disc()) fail_screen(12, "GAME.CUE ou fichier BIN introuvable / invalide");
    if (!psx_cdrom_mount_disc(&machine.cdrom, &disc)) fail_screen(13, "montage du disque");
    psx_irq_set_line(&machine.irq, 2u, psx_cdrom_irq_output(&machine.cdrom));
    psx_machine_refresh_interrupts(&machine);

    stage_msg("4. audio");
    if (!psx_dreamcast_audio_stream_init(&audio_stream, &machine.audio_output))
        fail_screen(14, "init audio");
    size_t remaining = AUDIO_PREFILL_FRAMES;
    while (remaining) {
        size_t frames = remaining > 441u ? 441u : remaining;
        if (!psx_machine_advance_system_cycles(&machine, (uint32_t)(frames * 768u)))
            fail_screen(15, "pre-remplissage audio");
        remaining -= frames;
    }
    {
        static uint32_t jit_pad_a[4096 / 4] __attribute__((aligned(4096), used));
        static uint32_t jit_buf[(3u * 1024u * 1024u) / 4u] __attribute__((aligned(4096)));
        static uint32_t jit_pad_b[4096 / 4] __attribute__((aligned(4096), used));
        (void)jit_pad_a; (void)jit_pad_b;
        stage_msg(psx_jit_init(&machine, jit_buf, sizeof(jit_buf)) ? "   JIT SH4 actif" : "   JIT indisponible");
#ifdef DREAMPSX_BENCH
        run_bench(jit_buf + (sizeof(jit_buf) / 4) - 8);
#endif
    }
    stage_msg("5. demarrage audio KOS (AICA)");
    load_opts();
    machine.debug_spu_skip = has_opt('s');
    machine.debug_noadv = has_opt('a');
    machine.lite = !has_opt('x');
    /* l'audio ne demarre que quand l'emulation est assez rapide (le pilote AICA coute du temps CPU) */
    stage_msg("   audio KOS differe");
    stage_msg("6. Video logicielle (barre verte attendue en haut)");
    thd_sleep(3000);
    if (!pvr_present_init()) fail_screen(9, "initialisation video");
    /* premiere image avant toute emulation : prouve que le PowerVR fonctionne (barre verte demi-largeur) */
    present_frame();

    if (has_opt('b')) {
        /* micro-banc : boucle MIPS triviale (4 instructions par bloc), mesure du cout pur d'un tour de dispatcher */
        static const uint32_t prog[4] = { 0x25080001u, 0x01284821u, 0x1000fffdu, 0u };
        static const uint32_t prog2[5] = { 0x8d0a0000u, 0x25080004u, 0xad6a0100u, 0x1500fffcu, 0x256b0004u };
        if (has_opt('l')) memcpy(ram + 0x1000, prog2, sizeof prog2); else memcpy(ram + 0x1000, prog, sizeof prog);
        machine.cpu.pc = 0x80001000u; machine.cpu.next_pc = 0x80001004u;
        for (int rep = 0; ; rep++) {
            machine.cpu.pc = 0x80001000u; machine.cpu.next_pc = 0x80001004u;
            machine.cpu.gpr[8] = 0x80002000u; machine.cpu.gpr[11] = 0x80080000u;
            PsxJitStats a, b; psx_jit_get_stats(&a);
            const uint64_t t0 = timer_us_gettime64();
            for (int i = 0; i < 20; i++) psx_jit_run(&machine, 20000u);
            const uint64_t t1 = timer_us_gettime64();
            psx_jit_get_stats(&b);
            const uint32_t runs = b.block_runs - a.block_runs;
            snprintf(g_prof2, sizeof g_prof2, "mb %u runs %u ms", runs, (unsigned)((t1 - t0) / 1000u));
            snprintf(g_prof3, sizeof g_prof3, "ns/run %u ins %u", runs ? (unsigned)((t1 - t0) * 1000u / runs) : 0u, b.insns_in_blocks - a.insns_in_blocks);
            snprintf(g_prof4, sizeof g_prof4, "rep %d bl+%u", rep, b.blocks_compiled - a.blocks_compiled);
            present_frame();
            thd_sleep(200);
        }
    }
    uint64_t pc_cpu = 0, pc_vid = 0, pc_aud = 0, pc_t0 = timer_us_gettime64();
    unsigned pc_n = 0, pc_tick = 0, since_shown = 0;
    uint32_t last_serial = 0u;
    PsxJitStats st0; psx_jit_get_stats(&st0);
    unsigned speed_pct = 0u;
    int64_t ahead_us = 0;
    uint64_t due_us = 0u;                /* heure a laquelle le pas suivant devrait commencer */
    bool audio_failed = false, priming = false;
    audio_stream.target_frames = 3584u;          /* une demande de l AICA (2048) + 35 ms de marge */
    for (;;) {
        poll_pad();
        machine.audio_muted = !priming && (!audio_backend.initialized || audio_backend.paused);   /* pas de son a fabriquer si rien n'est joue */
        uint64_t ta = timer_us_gettime64();
        /* mode rapide : instructions simples en ligne, cas rares via le coeur precis */
        if (!psx_jit_run(&machine, (uint32_t)TICK_CYCLES)) {
            psx_kos_audio_backend_stop(&audio_backend);
            fail_screen(17, "emulation CPU");
        }
        uint64_t tb = timer_us_gettime64();
        /* Son : seulement si l'emulation tient la cadence en moyenne (un seul pas rapide ne suffit pas), sinon il hacherait et ferait lire la
         * musique du disque pour rien. speed_pct = vitesse moyenne en %, mise a jour toutes les 20 mesures. */
        if (!audio_backend.initialized || audio_backend.paused) {
            if (!priming) {
                if (!has_opt('n') && !audio_failed && speed_pct >= 90u) { psx_audio_buffer_reset(&machine.audio_output); priming = true; }
            } else if (speed_pct < 70u) priming = false;
            else if (atomic_load(&machine.audio_output.frame_count) >= AUDIO_START_FRAMES) {      /* reserve faite : on lance la lecture */
                priming = false;
                if (audio_backend.initialized) psx_kos_audio_backend_resume(&audio_backend);
                else if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) audio_failed = true;
            }
        } else if (speed_pct < 70u) psx_kos_audio_backend_pause(&audio_backend);
        /* une image nouvelle est montree au plus vite (jusqu'a 50 par seconde si l'emulation est en avance), sinon toutes les 40 ms */
        ++pc_tick;
        ++since_shown;
        bool show = since_shown >= 4u;
#ifdef DREAMPSX_HWGPU
        if (!show && hwpvr_serial() != last_serial && since_shown >= (ahead_us > 0 ? 2u : 3u)) show = true;
        if (show) last_serial = hwpvr_serial();
#endif
        if (show) since_shown = 0u;
        if (show && !present_frame()) {
            psx_kos_audio_backend_stop(&audio_backend);
            fail_screen(18, "affichage");
        }
        uint64_t tc = timer_us_gettime64();
        if (audio_backend.initialized && !psx_kos_audio_backend_poll(&audio_backend)) {
            psx_kos_audio_backend_stop(&audio_backend);         /* sans son plutot que sans jeu */
            audio_failed = true;
        }
        uint64_t td = timer_us_gettime64();
        pc_cpu += tb - ta; pc_vid += tc - tb; pc_aud += td - tc;
        if (++pc_n >= 20u) {
            const uint64_t tot = td - pc_t0 ? td - pc_t0 : 1u;
            speed_pct = (unsigned)(20u * 10000u * 100ull / tot);
            PsxJitStats st; psx_jit_get_stats(&st);
            static unsigned shows;                         /* redessiner le texte coute cher : une mesure sur trois une fois lance */
            if (shows < 12u || shows % 3u == 0u) {
            /* son : reserve en ms / echantillons manquants (ms) depuis le debut */
            snprintf(g_prof2, sizeof g_prof2, "cpu %u%% vid %u%% dsk %u%% son %u/%u", (unsigned)(pc_cpu * 100u / tot), (unsigned)(pc_vid * 100u / tot),
                     (unsigned)(g_rc_us * 100u / tot), (unsigned)atomic_load(&machine.audio_output.frame_count) * 10u / 441u,
                     (unsigned)(audio_stream.silence_frames * 10u / 441u)); g_rc_us = 0;
            snprintf(g_prof3, sizeof g_prof3, "ins %uk lents %uk runs %uk", (st.insns_in_blocks - st0.insns_in_blocks) / 1000u,
                     (st.fallback_steps - st0.fallback_steps) / 1000u, (st.block_runs - st0.block_runs) / 1000u);
            /* t = temps PS1 ecoule, att = part du temps passee a attendre, mm = acces aux registres, vid = vidages du code traduit */
            snprintf(g_prof4, sizeof g_prof4, "t%us att%u%% mm%uk bl%u vid%u", (unsigned)(machine.elapsed_system_cycles / 33868800u),
                     (st.idle_cycles - st0.idle_cycles) / (20u * TICK_CYCLES / 100u), (st.mmio_fast - st0.mmio_fast) / 1000u,
                     st.blocks_compiled - st0.blocks_compiled, st.flushes - st0.flushes);
            }
            shows++;
            st0 = st; pc_cpu = pc_vid = pc_aud = 0; pc_n = 0; pc_t0 = td;
        }
        /* cadence : dormir seulement si l'emulation est en avance sur le temps reel (et non des qu'un pas isole a ete rapide) */
        {
            const uint64_t now = timer_us_gettime64();
            if (!due_us) due_us = now;
            due_us += 10000u;
            if (now > due_us + 60000u) due_us = now - 60000u;   /* retard ancien oublie : pas de rattrapage en accelere */
            ahead_us = (int64_t)(due_us - now);
        }
        if (ahead_us > 1500) {
            thd_sleep((unsigned)(ahead_us / 1000));
        } else thd_pass();
    }
}

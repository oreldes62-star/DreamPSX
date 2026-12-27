/* DreamPSX sur Dreamcast : menu, puis boucle d'emulation d'un jeu, puis retour au menu. */
#include "dreampsx/fast_cpu.h"
#include "dreampsx/jit.h"
#include "dreampsx/tweaks.h"
#include <kos.h>
#include <dc/cdrom.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hw_pvr.h"
#include "covers.h"
#include "menu.h"
#include "storage.h"
#include "dreampsx/audio_buffer.h"
#include "dreampsx/disc_image.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include "dreampsx/game_image.h"
#include "dreampsx/kos_audio_backend.h"
#include "dreampsx/machine.h"

#define TICK_CYCLES 338688u
#define AUDIO_START_FRAMES 7680u         /* de quoi remplir le tampon de l'AICA et garder 70 ms d'avance */
#define AUDIO_PREFILL_FRAMES PSX_AUDIO_BUFFER_CAPACITY_FRAMES
#define MENU_HOLD_US 1200000u            /* START garde enfonce : menu */

static uint8_t ram[PSX_RAM_SIZE + PSX_RAM_MARGIN] __attribute__((aligned(32)));
static uint8_t bios[PSX_BIOS_SIZE] __attribute__((aligned(32)));
static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT] __attribute__((aligned(32)));
static uint32_t jit_buf[(17u * 256u * 1024u) / 4u] __attribute__((aligned(4096)));
static PsxMachine machine;
static PsxGameImage image;
static PsxDiscImage disc;
static PsxTweaks tweaks;
static PsxDreamcastAudioStream audio_stream;
static PsxKosAudioBackend audio_backend;
static char g_line_speed[40], g_prof2[64], g_prof3[64], g_prof4[80];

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

static void fail_screen(const char *m)          /* avant que le menu existe */
{
    vid_set_mode(DM_640x480, PM_RGB565);
    dbgio_dev_select("fb");
    dbgio_printf("\nDreamPSX : %s\n", m);
    for (;;) thd_sleep(1000);
}

/* Cache de lecture : blocs de 64 Ko (16 blocs, remplacement tournant). Le BIOS PS1 relit les memes secteurs et les jeux lisent
 * surtout a la suite : un fil d'execution lit (et decompresse, pour un CHD) les blocs suivants en avance pendant que l'emulation tourne. */
#define RC_BLK 65536u
#define RC_N 8u
#define RC_AHEAD 2u
static uint8_t g_rc_data[RC_N][RC_BLK] __attribute__((aligned(32)));
static uint32_t g_rc_idx[RC_N];
static uint32_t g_rc_len[RC_N];
static volatile bool g_rc_ok[RC_N];
static unsigned g_rc_next;
static volatile unsigned g_rc_pin = RC_N;         /* bloc en cours de copie par l'emulation : ne pas le remplacer */
static bool g_rc_log;
static uint64_t g_rc_us;            /* temps passe a attendre le disque (affiche : "dsk") */
static uint32_t g_rc_last = 0xfffffffeu;
static volatile uint32_t g_rc_want = 0xffffffffu; /* premier bloc a lire en avance */
static mutex_t g_rc_lock = MUTEX_INITIALIZER;     /* tenu pendant toute lecture du disque */
static semaphore_t g_rc_sem = SEM_INITIALIZER(0);
static kthread_t *g_rc_thread;

static bool rc_find(uint32_t blk, unsigned *slot)
{
    for (unsigned i = 0; i < RC_N; i++) if (g_rc_ok[i] && g_rc_idx[i] == blk) { *slot = i; return true; }
    return false;
}

static bool rc_load(uint32_t blk, unsigned *slot)      /* g_rc_lock tenu */
{
    const size_t off = (size_t)blk * RC_BLK;
    if (rc_find(blk, slot)) return true;
    if (off >= image.size) return false;
    size_t len = image.size - off; if (len > RC_BLK) len = RC_BLK;
    unsigned s = g_rc_next;
    if (s == g_rc_pin) s = (s + 1u) % RC_N;
    g_rc_next = (s + 1u) % RC_N;
    g_rc_ok[s] = false;
    if (!psx_game_image_read(&image, off, g_rc_data[s], len)) return false;
    g_rc_idx[s] = blk; g_rc_len[s] = (uint32_t)len; g_rc_ok[s] = true;
    *slot = s;
    return true;
}

static void *rc_thread(void *arg)
{
    (void)arg;
    for (;;) {
        sem_wait(&g_rc_sem);
        for (uint32_t k = 0u; k < RC_AHEAD; k++) {
            unsigned s;
            mutex_lock(&g_rc_lock);
            const uint32_t w = g_rc_want;                    /* relu sous le verrou : le jeu a pu etre ferme */
            if (w != 0xffffffffu) (void)rc_load(w + k, &s);
            mutex_unlock(&g_rc_lock);
        }
    }
    return NULL;
}

static bool rc_fetch(uint32_t blk, unsigned *slot)
{
    g_rc_pin = RC_N;
    if (!rc_find(blk, slot)) {
        const uint64_t t0 = timer_us_gettime64();
        mutex_lock(&g_rc_lock);
        const bool ok = rc_load(blk, slot);
        if (ok) g_rc_pin = *slot;
        mutex_unlock(&g_rc_lock);
        { const uint32_t us = (uint32_t)(timer_us_gettime64() - t0); g_rc_us += us; if (g_rc_log) dbgio_printf("L %u %u %u\n", (unsigned)(machine.elapsed_system_cycles / 33869u), (unsigned)blk, (unsigned)us); }      /* t : attente du disque */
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
    (void)context;
    if (offset > 0x7fffffffu || length > 0x7fffffffu - offset) return false;
    uint8_t *out = (uint8_t *)dst;
    while (length) {
        unsigned slot;
        const uint32_t blk = (uint32_t)(offset / RC_BLK), in = (uint32_t)(offset % RC_BLK);
        if (!rc_fetch(blk, &slot) || in >= g_rc_len[slot]) return false;
        size_t n = g_rc_len[slot] - in; if (n > length) n = length;
        memcpy(out, g_rc_data[slot] + in, n);
        out += n; offset += n; length -= n;
    }
    g_rc_pin = RC_N;
    return true;
}

static void close_game(void)
{
    mutex_lock(&g_rc_lock);
    g_rc_want = 0xffffffffu;
    psx_game_image_close(&image);
    for (unsigned i = 0; i < RC_N; i++) g_rc_ok[i] = false;
    g_rc_pin = RC_N; g_rc_last = 0xfffffffeu; g_rc_next = 0u;
    mutex_unlock(&g_rc_lock);
}

static bool open_game(const char *path)
{
    close_game();
    if (!psx_game_image_open(&image, &storage_io, path)) return false;
    if (!psx_disc_mount_cue_reader(&disc, image.cue, image.cue_size, image.size, read_at, NULL)) {
        close_game();
        image.error = "La feuille CUE décrit un disque impossible";
        return false;
    }
    if (!g_rc_thread) g_rc_thread = thd_create(true, rc_thread, NULL);
    /* Lecture brute : le fil passe devant l'emulation, mais dort pendant que le lecteur travaille. CHD : il calcule vraiment, il partage donc le temps. */
    if (g_rc_thread) thd_set_prio(g_rc_thread, image.format == PSX_GAME_CHD ? PRIO_DEFAULT : PRIO_DEFAULT - 1);
    return true;
}

/* Options d'experimentation : fichier /cd/OPT.TXT facultatif (lettres). n = sans son, x = coeur exact, g = lance le premier jeu sans passer par le menu,
 * r = sans les reglages propres au jeu, t = temps PS1 et temps reel sur le port serie (comparer deux versions sur la meme scene). */
static char g_opt[16];
static bool has_opt(char c) { for (const char *p = g_opt; *p; ++p) if (*p == c) return true; return false; }

/* Mesures reproductibles : /cd/PLAY.TXT facultatif, « instant:boutons:duree » separes par des virgules (centiemes de seconde PS1, boutons en
 * hexadecimal, 1 = appuye), comme la variable PLAY des outils de bureau. */
static char g_play[1600];
static uint16_t script_buttons(void)
{
    const uint32_t now = (uint32_t)(machine.elapsed_system_cycles / 338688u);
    uint32_t b = 0u;
    for (const char *p = g_play; *p; ) {
        char *e;
        const uint32_t at = strtoul(p, &e, 10), mask = *e == ':' ? strtoul(e + 1, &e, 16) : 0u, len = *e == ':' ? strtoul(e + 1, &e, 10) : 0u;
        if (now >= at && now < at + len) b |= mask;
        if (*e != ',') break;
        p = e + 1;
    }
    return (uint16_t)~b;
}

static bool g_speed_reset;          /* apres une pause : recommencer la mesure de vitesse */
static bool present_frame(void)
{
    static uint64_t t0, c0; static unsigned n, lines;
    const uint64_t c1 = machine.elapsed_system_cycles;
    if (!t0 || c1 < c0 || g_speed_reset) { g_speed_reset = false; t0 = timer_ms_gettime64(); c0 = c1; n = lines = 0; snprintf(g_line_speed, sizeof g_line_speed, "vitesse: ..."); }
    if (++n >= (lines < 12u ? 20u : 60u)) {
        lines++;
        const uint64_t t1 = timer_ms_gettime64();
        const unsigned ms = (unsigned)(t1 - t0);
        const unsigned ps = (unsigned)((c1 - c0) / 33869u); c0 = c1;       /* temps PS1 reellement emule */
        snprintf(g_line_speed, sizeof g_line_speed, "vitesse: %u%% (%u ms/%u ms)", ms ? ps * 100u / ms : 0u, ms, ps);
        t0 = t1; n = 0;
        if (has_opt('t')) dbgio_printf("T %u %u\n", (unsigned)(c1 / 33869u), (unsigned)t1);
    }
    if (g_settings.speed == 1u) {                                          /* seulement le pourcentage */
        static char s[24]; const char *const end = strchr(g_line_speed, '(');
        snprintf(s, sizeof s, "%.*s", end ? (int)(end - g_line_speed) : 12, g_line_speed);
        return hwpvr_present(&machine, s, "", "", "");
    }
    if (g_settings.speed == 0u) return hwpvr_present(&machine, "", "", "", "");
    return hwpvr_present(&machine, g_line_speed, g_prof2, g_prof3, g_prof4);
}

/* Manette Dreamcast -> manette PS1 numerique (boutons actifs a l'etat bas) :
 * A=croix B=rond X=carre Y=triangle, croix ou stick, gachettes = L1/R1 ou L2/R2, START = START. Y+START = SELECT.
 * Renvoie vrai si START est garde seul assez longtemps : ouverture du menu. */
static bool poll_pad(void)
{
    static uint64_t since;
    maple_device_t *dev = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    cont_state_t *st = dev ? (cont_state_t *)maple_dev_status(dev) : NULL;
    uint16_t b = 0xffffu;
    bool menu = false;
    if (st) {
        const uint32_t k = g_settings.stick ? menu_pad() : st->buttons;
        const unsigned l = g_settings.triggers ? 8u : 10u, r = g_settings.triggers ? 9u : 11u;
        const uint32_t others = CONT_A | CONT_B | CONT_X | CONT_Y | CONT_DPAD_UP | CONT_DPAD_DOWN | CONT_DPAD_LEFT | CONT_DPAD_RIGHT;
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
        if (st->ltrig > 128) b &= (uint16_t)~(1u << l);
        if (st->rtrig > 128) b &= (uint16_t)~(1u << r);
        if ((k & CONT_START) && !(k & others)) {
            const uint64_t now = timer_us_gettime64();
            if (!since) since = now;
            else if (now - since >= MENU_HOLD_US) { menu = true; since = 0u; b = 0xffffu; }
        } else since = 0u;
    }
    b &= script_buttons();
    psx_sio0_set_buttons(&machine.sio, b);
    return menu;
}

/* Remet la console PS1 a zero avec le disque deja ouvert. */
static const char *start_machine(const char *title)
{
    static uint32_t jit_pad_a[4096 / 4] __attribute__((aligned(4096), used));
    static uint32_t jit_pad_b[4096 / 4] __attribute__((aligned(4096), used));
    (void)jit_pad_a; (void)jit_pad_b;
    memset(&machine, 0, sizeof machine);
    memset(ram, 0, sizeof ram);
    memset(vram, 0, sizeof vram);
    if (!psx_machine_init(&machine, ram, PSX_RAM_SIZE, bios, sizeof(bios), vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT)) return "La console n'a pas pu être préparée";
    psx_machine_reset(&machine);
    hwpvr_attach(&machine);
    /* Latences materielles realistes, indispensables aux vrais BIOS/jeux (voir tools/boot_bios) */
    psx_cdrom_set_command_latency(&machine.cdrom, 50000u);
    psx_sio0_set_ack_delay(&machine.sio, 300u);
    if (!psx_cdrom_mount_disc(&machine.cdrom, &disc)) return "Le disque n'a pas pu être inséré";
    psx_tweaks_init(&tweaks, &disc);
    psx_sio0_insert_card(&machine.sio, saves_open(tweaks.id, title));
    if (has_opt('r')) tweaks.id[0] = 0;
    psx_irq_set_line(&machine.irq, 2u, psx_cdrom_irq_output(&machine.cdrom));
    psx_machine_refresh_interrupts(&machine);
    if (!psx_dreamcast_audio_stream_init(&audio_stream, &machine.audio_output)) return "Le son n'a pas pu être préparé";
    for (size_t remaining = AUDIO_PREFILL_FRAMES; remaining; ) {
        const size_t frames = remaining > 441u ? 441u : remaining;
        if (!psx_machine_advance_system_cycles(&machine, (uint32_t)(frames * 768u))) return "Le son n'a pas pu être préparé";
        remaining -= frames;
    }
    (void)psx_jit_init(&machine, jit_buf, sizeof(jit_buf));
    machine.debug_spu_skip = has_opt('s');
    machine.debug_noadv = has_opt('a');
    machine.lite = !has_opt('x');
    return NULL;
}

/* Dit au joueur ce que devient sa sauvegarde. */
static void show_saves_news(void)
{
    char s[96];
    unsigned blocks;
    switch (saves_news(&blocks)) {
    case SAVES_WRITING: menu_notice("Sauvegarde sur la VMU… N'éteignez pas la console.", false, 60000u); break;
    case SAVES_DONE: snprintf(s, sizeof s, "Sauvegardé sur la VMU (%u blocs)", blocks); menu_notice(s, false, 2500u); break;
    case SAVES_LOADED: menu_notice("Sauvegardes chargées depuis la VMU", false, 2500u); break;
    case SAVES_NO_VMU: menu_notice("Pas de VMU : la sauvegarde sera perdue", true, 6000u); break;
    case SAVES_FULL: snprintf(s, sizeof s, "VMU pleine : il faut %u blocs libres", blocks); menu_notice(s, true, 6000u); break;
    case SAVES_ERROR: menu_notice("La sauvegarde sur la VMU a échoué", true, 6000u); break;
    case SAVES_DAMAGED: menu_notice("Fichier de sauvegarde abîmé sur la VMU", true, 6000u); break;
    default: break;
    }
}

/* Fait tourner le jeu jusqu'a ce que le joueur le quitte. */
static PauseChoice run_game(const char *title, const char **error)
{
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
        if (poll_pad()) {
            psx_kos_audio_backend_pause(&audio_backend);
            const PauseChoice c = menu_pause(&machine, title);
            menu_notice(NULL, false, 0u);
            if (c != PAUSE_RESUME) return c;
            g_speed_reset = true;
            due_us = 0u; ahead_us = 0; speed_pct = 0u; priming = false;             /* la pause ne compte pas comme un retard */
            pc_cpu = pc_vid = pc_aud = 0; pc_n = 0; pc_t0 = timer_us_gettime64();
        }
        machine.audio_muted = !priming && (!audio_backend.initialized || audio_backend.paused);   /* pas de son a fabriquer si rien n'est joue */
        uint64_t ta = timer_us_gettime64();
        const uint64_t rc_before = g_rc_us;
        PsxJitStats before; if (g_rc_log) psx_jit_get_stats(&before);
        /* mode rapide : instructions simples en ligne, cas rares via le coeur precis */
        if (!psx_jit_run(&machine, (uint32_t)TICK_CYCLES)) {
            psx_kos_audio_backend_pause(&audio_backend);
            *error = "Le jeu a fait quelque chose que DreamPSX ne sait pas encore émuler.";
            return PAUSE_QUIT;
        }
        psx_tweaks_run(&tweaks, &machine);
        saves_poll(machine.sio.card_writes);
        show_saves_news();
        menu_notice_poll();
        uint64_t tb = timer_us_gettime64();
        if (g_rc_log && tb - ta > 40000u) {                     /* t : un pas de 10 ms qui en prend plus de 40 */
            PsxJitStats is; psx_jit_get_stats(&is);
            dbgio_printf("G %u pas %u ms, disque %u ms, blocs +%u, vidages +%u, segments +%u, code reecrit %u fois, tours +%u\n", (unsigned)(machine.elapsed_system_cycles / 33869u),
                         (unsigned)((tb - ta) / 1000u), (unsigned)((g_rc_us - rc_before) / 1000u), (unsigned)(is.blocks_compiled - before.blocks_compiled),
                         (unsigned)(is.flushes - before.flushes), (unsigned)(is.evictions - before.evictions), (unsigned)(is.invalidations - before.invalidations), (unsigned)(is.block_runs - before.block_runs));
        }
        /* Son : seulement si l'emulation tient la cadence en moyenne (un seul pas rapide ne suffit pas), sinon il hacherait et ferait lire la
         * musique du disque pour rien. speed_pct = vitesse moyenne en %, mise a jour toutes les 20 mesures. */
        if (!audio_backend.initialized || audio_backend.paused) {
            if (!priming) {
                if (g_settings.sound && !has_opt('n') && !audio_failed && speed_pct >= 90u) { psx_audio_buffer_reset(&machine.audio_output); priming = true; }
            } else if (speed_pct < 70u) priming = false;
            else if (atomic_load(&machine.audio_output.frame_count) >= AUDIO_START_FRAMES) {      /* reserve faite : on lance la lecture */
                priming = false;
                if (audio_backend.initialized) psx_kos_audio_backend_resume(&audio_backend);
                else if (!psx_kos_audio_backend_start(&audio_backend, &audio_stream)) audio_failed = true;
            }
        } else if (speed_pct < 70u || !g_settings.sound) psx_kos_audio_backend_pause(&audio_backend);
        /* une image nouvelle est montree au plus vite (jusqu'a 50 par seconde si l'emulation est en avance), sinon toutes les 40 ms */
        ++pc_tick;
        ++since_shown;
        bool show = since_shown >= 4u;
        if (!show && hwpvr_serial() != last_serial && since_shown >= (ahead_us > 0 ? 2u : 3u)) show = true;
        if (show) last_serial = hwpvr_serial();
        if (show) since_shown = 0u;
        if (show && !present_frame()) {
            psx_kos_audio_backend_pause(&audio_backend);
            *error = "L'affichage a échoué.";
            return PAUSE_QUIT;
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
            hwpvr_allow_skip(speed_pct < 92u);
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

int main(int argc, char **argv)
{
    const GameEntry *next = NULL;
    (void)argc; (void)argv;
    vid_set_mode(DM_640x480, PM_RGB565);
    if (!hwpvr_init() || !menu_init()) fail_screen("affichage PowerVR indisponible");
    covers_add_memory(jit_buf, sizeof jit_buf); covers_add_memory(ram, PSX_RAM_SIZE);
    covers_add_memory(vram, sizeof vram); covers_add_memory(g_rc_data, sizeof g_rc_data);
    storage_init();
    settings_load();
    (void)storage_read_small("/cd/OPT.TXT", g_opt, sizeof g_opt);
    g_rc_log = has_opt('t');
    (void)storage_read_small("/cd/PLAY.TXT", g_play, sizeof g_play);
    if (has_opt('g')) { storage_scan(); if (g_game_count) next = &g_games[0]; }
    bool have_bios = storage_load_bios(bios);
    for (;;) {
        const GameEntry game = next ? *next : *menu_choose_game();
        const char *error = NULL;
        PauseChoice c = PAUSE_RESTART;
        next = NULL;
        if (!have_bios && !(have_bios = storage_load_bios(bios))) {
            menu_message("BIOS PlayStation absent", "Ajoutez votre fichier PSXBIOS.BIN ou SCPH….BIN (512 Ko) à la racine du disque ou de la carte SD.");
            continue;
        }
        menu_loading(game.title); menu_loading(game.title);
        if (!open_game(game.path)) { menu_message("Ouverture impossible", image.error ? image.error : "Fichier illisible"); continue; }
        if (strcmp(g_settings.last, game.path) != 0) { snprintf(g_settings.last, sizeof g_settings.last, "%s", game.path); (void)settings_save(); }
        while (c == PAUSE_RESTART && !(error = start_machine(game.title))) {
            c = run_game(game.title, &error);
            menu_notice(NULL, false, 0u);
            if (!saves_close(machine.sio.card_writes))
                menu_message("Sauvegarde non enregistrée", "Branchez une VMU avec de la place, puis appuyez sur A pour réessayer.");
            if (!saves_close(machine.sio.card_writes)) menu_message("Sauvegarde perdue", "Toujours pas de VMU utilisable : la dernière sauvegarde n'a pas pu être gardée.");
        }
        close_game();
        if (error) menu_message("Le jeu s'est arrêté", error);
    }
}

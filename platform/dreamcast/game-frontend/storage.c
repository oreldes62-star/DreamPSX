#include <kos.h>
#include <dc/sd.h>
#include <dc/vmu_pkg.h>
#include <dc/vmufs.h>
#include <fat/fs_fat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "storage.h"
#include "dreampsx/memory.h"
#include "dreampsx/memcard.h"

GameEntry g_games[GAMES_MAX];
unsigned g_game_count;
Settings g_settings = { 1u, 1u, 1u, 0u, 1u, "" };

/* ------------------------------------------------------------------ lecture
 * Un tampon aligne sur 32 octets est lu par DMA, en flux continu, sans occuper le SH4. Si cette voie echoue, on passe pour de bon par un
 * tampon non aligne : KallistiOS lit alors secteur par secteur (plus lent). */
#define BOUNCE_SIZE 32768u
typedef struct { file_t file; uint32_t position; } OpenFile;
static uint8_t g_bounce_raw[BOUNCE_SIZE + 64u] __attribute__((aligned(32)));
static bool g_dma_bad;

/* KallistiOS relit mal les lettres accentuees (UTF-8 sur deux octets) des noms Joliet, mais bien leur ecriture sur trois octets. */
static file_t open_accented(const char *path)
{
    char p[PSX_GAME_PATH_MAX * 2u];
    size_t n = 0u;
    bool changed = false;
    while (*path && n + 4u < sizeof p) {
        const uint8_t c = (uint8_t)*path;
        if (c >= 0xc2u && c < 0xe0u && ((uint8_t)path[1] & 0xc0u) == 0x80u) {
            p[n++] = (char)0xe0; p[n++] = (char)(0x80u | (c & 0x1fu)); p[n++] = path[1];
            path += 2; changed = true;
        } else p[n++] = *path++;
    }
    p[n] = 0;
    return changed ? fs_open(p, O_RDONLY) : FILEHND_INVALID;
}

static void *io_open(void *user, const char *path, uint32_t *size)
{
    file_t f = fs_open(path, O_RDONLY);
    if (f == FILEHND_INVALID) f = open_accented(path);
    (void)user;
    if (f == FILEHND_INVALID) return NULL;
    const ssize_t n = fs_total(f);
    OpenFile *const o = n > 0 ? malloc(sizeof *o) : NULL;
    if (!o) { fs_close(f); return NULL; }
    o->file = f; o->position = 0xffffffffu;
    *size = (uint32_t)n;
    return o;
}

static bool io_read(void *user, void *handle, uint32_t offset, void *destination, uint32_t length)
{
    OpenFile *const o = handle;
    uint8_t *const dst = destination;
    uint32_t done = 0u;
    (void)user;
    if (!g_dma_bad && ((uintptr_t)dst & 31u) == 0u) {
        if (o->position == offset || fs_seek(o->file, (off_t)offset, SEEK_SET) == (off_t)offset) {      /* un fs_seek inutile couperait le flux */
            /* Avec le vrai BIOS de la Dreamcast, KallistiOS attend sans fin une lecture en flux de moins de 32 octets. La fin d'une lecture passe donc
             * par le cache de secteurs : deplacer le curseur coupe le flux. */
            const uint32_t whole = length & ~31u;
            while (done < length) {
                ssize_t n;
                if (done >= whole) {
                    const off_t at = (off_t)(offset + done);
                    if (fs_seek(o->file, at ? 0 : 1, SEEK_SET) < 0 || fs_seek(o->file, at, SEEK_SET) != at) break;
                }
                n = fs_read(o->file, dst + done, done < whole ? whole - done : length - done);
                if (n <= 0) break;
                done += (uint32_t)n;
            }
        }
        if (done == length) { o->position = offset + length; return true; }
        g_dma_bad = true; done = 0u;
    }
    o->position = 0xffffffffu;
    if (fs_seek(o->file, (off_t)offset, SEEK_SET) != (off_t)offset) return false;
    while (done < length) {
        const uint32_t want = length - done < BOUNCE_SIZE ? length - done : BOUNCE_SIZE;
        const ssize_t n = fs_read(o->file, g_bounce_raw + 4, want);
        if (n <= 0) return false;
        memcpy(dst + done, g_bounce_raw + 4, (size_t)n);
        done += (uint32_t)n;
    }
    return true;
}

static void io_close(void *user, void *handle)
{
    OpenFile *const o = handle;
    (void)user;
    fs_close(o->file);
    free(o);
}

const PsxGameIo storage_io = { NULL, io_open, io_read, io_close };

bool storage_read_small(const char *path, char *text, unsigned size)
{
    uint32_t n = 0u;
    void *const h = io_open(NULL, path, &n);
    bool ok;
    if (!h) return false;
    if (n > size - 1u) n = size - 1u;
    ok = io_read(NULL, h, 0u, text, n);
    text[ok ? n : 0u] = 0;
    io_close(NULL, h);
    return ok;
}

/* ------------------------------------------------------------------ supports */
static bool g_sd;

void storage_init(void)
{
    static kos_blockdev_t dev;
    uint8_t type;
    if (sd_init() != 0) return;                         /* pas de lecteur SD sur le port serie */
    if (sd_blockdev_for_partition(0, &dev, &type) == 0 && fs_fat_init() == 0 && fs_fat_mount("/sd", &dev, FS_FAT_MOUNT_READONLY) == 0) g_sd = true;
    else sd_shutdown();
}

/* ------------------------------------------------------------------ recherche des jeux */
#define DIR_MAX 256u
typedef struct { char name[128]; uint32_t size; bool dir, taken; } Item;

static void make_title(char *out, size_t cap, const char *dir, const char *name)
{
    char base[128];
    snprintf(base, sizeof base, "%s", name);
    char *const dot = strrchr(base, '.');
    if (dot) *dot = 0;
    if (!strcasecmp(base, "game") || !strcasecmp(base, "disc") || !strcasecmp(base, "image") || !strcasecmp(base, "track01")) {   /* nom passe-partout : celui du dossier est plus parlant */
        const char *const slash = strrchr(dir, '/');
        if (slash && slash != dir) snprintf(base, sizeof base, "%s", slash + 1);
    }
    for (char *p = base; *p; ++p) if (*p == '_') *p = ' ';
    if (base[0] >= 'a' && base[0] <= 'z') base[0] = (char)(base[0] - 32);
    snprintf(out, cap, "%.*s", (int)cap - 1, base);
}

static bool contains_ci(const char *text, const char *word)
{
    const size_t n = strlen(word);
    for (; *text; ++text) if (strncasecmp(text, word, n) == 0) return true;
    return false;
}

/* Ce nom de fichier est-il cite tel quel dans la feuille CUE ? (« a.bin » ne doit pas correspondre a « aa.bin ») */
static bool cue_names(const char *text, const char *name)
{
    const size_t n = strlen(name);
    for (const char *p = text; *p; ++p)
        if ((*p == '"' || *p == '/' || *p == '\\' || *p == ' ') && strncasecmp(p + 1, name, n) == 0) return true;
    return false;
}

static void add_game(const char *dir, const Item *it, uint32_t size)
{
    if (g_game_count >= GAMES_MAX) return;
    GameEntry *const e = &g_games[g_game_count];
    if (snprintf(e->path, sizeof e->path, "%s/%s", dir, it->name) >= (int)sizeof e->path) return;
    e->format = psx_game_format(it->name);
    e->size = size;
    make_title(e->title, sizeof e->title, dir, it->name);
    ++g_game_count;
}

static void scan_dir(const char *dir, unsigned depth)
{
    const file_t d = fs_open(dir, O_RDONLY | O_DIR);
    Item *items;
    unsigned n = 0u;
    if (d == FILEHND_INVALID) return;
    items = malloc(DIR_MAX * sizeof *items);
    if (items) {
        const dirent_t *e;
        while (n < DIR_MAX && (e = fs_readdir(d)) != NULL) {
            if (e->name[0] == '.' || strlen(e->name) >= sizeof items[0].name) continue;
            snprintf(items[n].name, sizeof items[n].name, "%s", e->name);
            items[n].size = (uint32_t)e->size;
            items[n].dir = e->attr & O_DIR;
            items[n].taken = false;
            ++n;
        }
    }
    fs_close(d);
    if (!items) return;
    char *const text = malloc(16384u);
    for (unsigned i = 0; i < n && text; ++i) {                 /* les CUE d'abord : leurs BIN ne sont pas des jeux a part */
        char path[PSX_GAME_PATH_MAX];
        uint32_t total = 0u;
        if (items[i].dir || psx_game_format(items[i].name) != PSX_GAME_CUE) continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, items[i].name) >= (int)sizeof path || !storage_read_small(path, text, 16384u)) continue;
        for (unsigned k = 0; k < n; ++k)
            if (!items[k].dir && psx_game_format(items[k].name) != PSX_GAME_CUE && cue_names(text, items[k].name)) { items[k].taken = true; total += items[k].size; }
        if (total == 0u) {                                     /* BIN renomme : meme nom que le CUE */
            const size_t b = strlen(items[i].name) - 3u;
            for (unsigned k = 0; k < n; ++k)
                if (psx_game_format(items[k].name) == PSX_GAME_BIN && strncasecmp(items[k].name, items[i].name, b) == 0) { items[k].taken = true; total += items[k].size; }
        }
        add_game(dir, &items[i], total);
    }
    free(text);
    for (unsigned i = 0; i < n; ++i) {
        const PsxGameFormat f = items[i].dir ? PSX_GAME_UNKNOWN : psx_game_format(items[i].name);
        if (f == PSX_GAME_UNKNOWN || f == PSX_GAME_CUE || items[i].taken) continue;
        if (f != PSX_GAME_CHD) {                               /* ni le BIOS, ni le programme de demarrage de la Dreamcast */
            if (items[i].size == PSX_BIOS_SIZE || !strcasecmp(items[i].name, "1ST_READ.BIN") || !strcasecmp(items[i].name, "IP.BIN")) continue;
            if (items[i].size == 0u || (items[i].size % 2352u != 0u && items[i].size % 2048u != 0u)) continue;
        }
        add_game(dir, &items[i], items[i].size);
    }
    for (unsigned i = 0; i < n; ++i) {
        char path[PSX_GAME_PATH_MAX];
        if (items[i].dir && depth < 2u && snprintf(path, sizeof path, "%s/%s", dir, items[i].name) < (int)sizeof path) scan_dir(path, depth + 1u);
    }
    free(items);
}

static int by_title(const void *a, const void *b)
{
    const int c = strcasecmp(((const GameEntry *)a)->title, ((const GameEntry *)b)->title);
    return c ? c : strcmp(((const GameEntry *)a)->path, ((const GameEntry *)b)->path);
}

void storage_scan(void)
{
    g_game_count = 0u;
    scan_dir("/cd", 0u);
    if (g_sd) scan_dir("/sd", 0u);
    qsort(g_games, g_game_count, sizeof g_games[0], by_title);
}

/* PSXBIOS.BIN de preference, sinon tout fichier .bin de 512 Kio dont le nom commence par SCPH ou PSX. */
bool storage_load_bios(uint8_t *bios)
{
    static const char *const roots[] = { "/cd", "/sd", "/cd/BIOS", "/sd/BIOS" };
    for (unsigned r = 0; r < 4u; ++r) {
        char path[PSX_GAME_PATH_MAX];
        for (unsigned pass = 0; pass < 2u; ++pass) {
            uint32_t size = 0u;
            void *h;
            path[0] = 0;
            if (pass == 0u) snprintf(path, sizeof path, "%s/PSXBIOS.BIN", roots[r]);
            else {
                const file_t d = fs_open(roots[r], O_RDONLY | O_DIR);
                const dirent_t *e;
                if (d == FILEHND_INVALID) continue;
                while ((e = fs_readdir(d)) != NULL)
                    if (e->size == (int)PSX_BIOS_SIZE && (contains_ci(e->name, "scph") || strncasecmp(e->name, "psx", 3) == 0)) { snprintf(path, sizeof path, "%s/%s", roots[r], e->name); break; }
                fs_close(d);
                if (!path[0]) continue;
            }
            h = io_open(NULL, path, &size);
            if (!h) continue;
            const bool ok = size == PSX_BIOS_SIZE && io_read(NULL, h, 0u, bios, PSX_BIOS_SIZE);
            io_close(NULL, h);
            if (ok) return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ reglages sur VMU */
static bool vmu_path(char *path, size_t cap)
{
    maple_device_t *const d = maple_enum_type(0, MAPLE_FUNC_MEMCARD);
    if (!d) return false;
    snprintf(path, cap, "/vmu/%c%d/DREAMPSX.CFG", 'a' + d->port, d->unit);
    return true;
}

void settings_load(void)
{
    char path[48];
    uint8_t *data;
    vmu_pkg_t pkg;
    if (!vmu_path(path, sizeof path)) return;
    const file_t f = fs_open(path, O_RDONLY | O_META);       /* O_META : en-tete VMU compris */
    if (f == FILEHND_INVALID) return;
    const ssize_t n = fs_total(f);
    data = n > 0 && n < 65536 ? malloc((size_t)n) : NULL;
    if (data && fs_read(f, data, (size_t)n) == n && vmu_pkg_parse(data, (size_t)n, &pkg) == 0 && pkg.data_len >= (int)sizeof g_settings) {
        Settings s;
        memcpy(&s, pkg.data, sizeof s);
        if (s.version == 1u && s.speed <= 2u && s.sound <= 1u && s.triggers <= 1u && s.stick <= 1u) { s.last[sizeof s.last - 1u] = 0; g_settings = s; }
    }
    free(data);
    fs_close(f);
}

bool settings_save(void)
{
    char path[48];
    static uint8_t icon[512];
    uint8_t *out = NULL;
    int size = 0;
    vmu_pkg_t pkg;
    bool ok;
    if (!vmu_path(path, sizeof path)) return false;
    memset(&pkg, 0, sizeof pkg);
    snprintf(pkg.desc_short, sizeof pkg.desc_short, "DreamPSX");
    snprintf(pkg.desc_long, sizeof pkg.desc_long, "Reglages de DreamPSX");
    snprintf(pkg.app_id, sizeof pkg.app_id, "DreamPSX");
    pkg.icon_pal[0] = 0x0000u; pkg.icon_pal[1] = 0xff72u; pkg.icon_pal[2] = 0xffffu;
    for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) {             /* disque orange a trou clair */
        const int d = (2 * x - 31) * (2 * x - 31) + (2 * y - 31) * (2 * y - 31);
        const uint8_t c = d < 81 ? 2u : d < 900 ? 1u : 0u;
        if (x & 1) icon[y * 16 + x / 2] |= c; else icon[y * 16 + x / 2] = (uint8_t)(c << 4);
    }
    pkg.icon_cnt = 1;
    pkg.icon_data = icon;
    pkg.data = (const uint8_t *)&g_settings;
    pkg.data_len = (int)sizeof g_settings;
    if (vmu_pkg_build(&pkg, &out, &size) != 0 || !out) return false;
    fs_unlink(path);
    const file_t f = fs_open(path, O_WRONLY | O_CREAT | O_TRUNC | O_META);
    ok = f != FILEHND_INVALID && fs_write(f, out, (size_t)size) == size;
    if (f != FILEHND_INVALID && fs_close(f) != 0) ok = false;
    free(out);
    return ok;
}

/* ------------------------------------------------------------------ sauvegardes PS1 sur VMU
 * La carte memoire PS1 (128 Kio) ne tient pas sur une VMU (100 Kio) : seuls les blocs occupes sont gardes, compresses. L'ecriture, lente, se
 * fait dans un fil a part pendant que le jeu continue. */
static uint8_t g_card[PSX_MEMCARD_SIZE] __attribute__((aligned(32)));
static char g_save_name[13], g_save_title[33];
static uint32_t g_seen_writes, g_saved_sig, g_wanted_sig;
static uint64_t g_write_at;                     /* derniere ecriture du jeu, 0 : rien a enregistrer */
static kthread_t *g_save_thread;
static uint8_t *g_save_file;                    /* fichier VMU complet, donne au fil */
static int g_save_size;
static volatile bool g_save_busy;
static volatile int g_save_result;              /* celui de vmufs_write */
static bool g_save_failed;
static SavesNews g_news;
static unsigned g_news_blocks;

static void say(SavesNews n) { g_news = n; }
SavesNews saves_news(unsigned *blocks) { const SavesNews n = g_news; g_news = SAVES_NONE; *blocks = g_news_blocks; return n; }

/* VMU qui contient deja le fichier, sinon la premiere qui a « need » blocs libres, sinon celle qui en a le plus. */
static maple_device_t *vmu_for(const char *name, int need, bool *found)
{
    maple_device_t *best = NULL;
    int most = -1;
    *found = false;
    for (int i = 0; ; ++i) {
        maple_device_t *const d = maple_enum_type(i, MAPLE_FUNC_MEMCARD);
        vmu_dir_t *dir = NULL;
        int n = 0, room;
        if (!d) break;
        if (vmufs_readdir(d, &dir, &n) != 0) continue;              /* carte non formatee ou retiree */
        for (int k = 0; k < n; ++k) if (strncmp(dir[k].filename, name, sizeof dir[k].filename) == 0) *found = true;
        free(dir);
        if (*found) return d;
        room = vmufs_free_blocks(d);
        if (room > most && most < need) { most = room; best = d; }
    }
    return best;
}

uint8_t *saves_open(const char *id, const char *title)
{
    bool found;
    maple_device_t *dev;
    unsigned n = 0u;
    if (g_save_thread) { thd_join(g_save_thread, NULL); g_save_thread = NULL; g_save_busy = false; free(g_save_file); g_save_file = NULL; }
    psx_memcard_format(g_card);
    for (const char *p = id; *p && n < 9u; ++p) if (*p != '-' && *p != '.' && *p != '_') g_save_name[n++] = *p;
    g_save_name[n] = 0;
    if (n == 0u) {                                                   /* disque sans numero */
        uint32_t h = 2166136261u;
        for (const char *p = title; *p; ++p) h = (h ^ (uint8_t)*p) * 16777619u;
        snprintf(g_save_name, sizeof g_save_name, "P%08lX", (unsigned long)h);
    }
    strcat(g_save_name, ".PS");
    n = 0u;
    for (const char *p = title; *p && n < 32u; ++p) if ((uint8_t)*p >= 32u && (uint8_t)*p < 127u) g_save_title[n++] = *p;
    g_save_title[n] = 0;
    g_seen_writes = 0u; g_write_at = 0u; g_saved_sig = 0u; g_save_failed = false; g_news = SAVES_NONE;
    dev = vmu_for(g_save_name, 0, &found);
    if (found) {
        void *data = NULL;
        int size = 0;
        vmu_pkg_t pkg;
        if (vmufs_read(dev, g_save_name, &data, &size) == 0 && vmu_pkg_parse(data, (size_t)size, &pkg) == 0 && pkg.data_len > 0 &&
            psx_memcard_unpack(pkg.data, (size_t)pkg.data_len, g_card)) {
            g_saved_sig = psx_memcard_signature(g_card);
            g_news_blocks = (unsigned)size / 512u;
            say(SAVES_LOADED);
        } else say(SAVES_DAMAGED);
        free(data);
    }
    return g_card;
}

static void *save_thread(void *arg)
{
    bool found;
    maple_device_t *const dev = vmu_for(g_save_name, (g_save_size + 511) / 512, &found);
    (void)arg;
    g_save_result = !dev ? -100 : vmufs_write(dev, g_save_name, g_save_file, g_save_size, VMUFS_OVERWRITE);
    g_save_busy = false;
    return NULL;
}

/* Fabrique le fichier VMU et lance son ecriture. L'icone est celle de la premiere sauvegarde du jeu, agrandie deux fois. */
static bool save_begin(void)
{
    static uint8_t icon[512];
    uint8_t small[256];
    uint16_t pal[16];
    char title[33];
    vmu_pkg_t pkg;
    const size_t cap = 24u + (psx_memcard_used(g_card) + 1u) * (PSX_MEMCARD_BLOCK + PSX_MEMCARD_BLOCK / 8u + 1u);
    uint8_t *const packed = malloc(cap);
    size_t n;
    int st;
    if (!packed) return false;
    n = psx_memcard_pack(g_card, packed, cap);
    memset(&pkg, 0, sizeof pkg);
    memset(icon, 0, sizeof icon);
    if (psx_memcard_first_save(g_card, title, small, pal)) {
        for (unsigned k = 0; k < 16u; ++k) {                         /* rouge et bleu echanges, 5 bits -> 4 ; 0 = transparent */
            const uint16_t c = pal[k];
            pkg.icon_pal[k] = (uint16_t)(c ? 0xf000u | (c & 31u) >> 1 << 8 | (c >> 5 & 31u) >> 1 << 4 | (c >> 10 & 31u) >> 1 : 0u);
        }
        for (unsigned y = 0; y < 32u; ++y) for (unsigned x = 0; x < 32u; x += 2u) icon[y * 16u + x / 2u] = (uint8_t)(small[y / 2u * 16u + x / 2u] * 17u);
    } else snprintf(title, sizeof title, "Sauvegardes PS1");
    snprintf(pkg.desc_short, sizeof pkg.desc_short, "%.16s", g_save_title);
    snprintf(pkg.desc_long, sizeof pkg.desc_long, "%.32s", title);
    snprintf(pkg.app_id, sizeof pkg.app_id, "DreamPSX");
    pkg.icon_cnt = 1; pkg.icon_data = icon;
    pkg.data = packed; pkg.data_len = (int)n;
    st = n ? vmu_pkg_build(&pkg, &g_save_file, &g_save_size) : -1;
    free(packed);
    if (st != 0 || !g_save_file) return false;
    g_news_blocks = ((unsigned)g_save_size + 511u) / 512u;
    g_save_busy = true;
    g_save_thread = thd_create(false, save_thread, NULL);
    if (!g_save_thread) { g_save_busy = false; free(g_save_file); g_save_file = NULL; return false; }
    return true;
}

static void save_end(void)
{
    thd_join(g_save_thread, NULL);
    g_save_thread = NULL;
    free(g_save_file); g_save_file = NULL;
    g_save_failed = g_save_result != 0;
    if (!g_save_failed) g_saved_sig = g_wanted_sig;
    say(!g_save_failed ? SAVES_DONE : g_save_result == -100 ? SAVES_NO_VMU : g_save_result == -7 ? SAVES_FULL : SAVES_ERROR);
}

static void save_now(void)
{
    g_write_at = 0u;
    g_wanted_sig = psx_memcard_signature(g_card);
    if (g_wanted_sig == g_saved_sig) { g_save_failed = false; return; }              /* simple essai de la carte par le jeu */
    if (save_begin()) say(SAVES_WRITING); else { g_save_failed = true; say(SAVES_ERROR); }
}

void saves_poll(uint32_t writes)
{
    if (g_save_thread) { if (!g_save_busy) save_end(); }
    if (writes != g_seen_writes) { g_seen_writes = writes; g_write_at = timer_ms_gettime64(); }
    else if (g_write_at && !g_save_thread && timer_ms_gettime64() - g_write_at > 1500u) save_now();
}

bool saves_close(uint32_t writes)
{
    if (g_save_thread) save_end();
    if (g_write_at || writes != g_seen_writes || g_save_failed) {
        g_seen_writes = writes;
        save_now();
        if (g_save_thread) save_end();
    }
    return !g_save_failed;
}

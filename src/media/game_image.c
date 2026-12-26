#include "dreampsx/game_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef DREAMPSX_CHD
#include <libchdr/chd.h>
#endif

#define CUE_CAP 12288u
#define GROUP 16u                    /* secteurs ISO lus ensemble */
#define CHD_UNIT 2448u               /* un secteur et ses sous-canaux dans un CHD de CD */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static bool starts_ci(const char *s, const char *word)
{
    while (*word) if (lower((unsigned char)*s++) != lower((unsigned char)*word++)) return false;
    return true;
}

static bool ends_ci(const char *s, const char *end)
{
    const size_t a = strlen(s), b = strlen(end);
    return a >= b && starts_ci(s + a - b, end);
}

PsxGameFormat psx_game_format(const char *path)
{
    if (!path) return PSX_GAME_UNKNOWN;
    if (ends_ci(path, ".cue")) return PSX_GAME_CUE;
    if (ends_ci(path, ".chd")) return PSX_GAME_CHD;
    if (ends_ci(path, ".iso")) return PSX_GAME_ISO;
    if (ends_ci(path, ".bin") || ends_ci(path, ".img")) return PSX_GAME_BIN;
    return PSX_GAME_UNKNOWN;
}

/* ------------------------------------------------------------------ construction de l'image virtuelle */

static bool add_segment(PsxGameImage *g, uint32_t count, int file, uint32_t source, bool swap)
{
    uint32_t start = 0u;
    if (count == 0u) return true;
    if (g->segment_count != 0u) {
        const PsxGameSegment *const l = &g->segment[g->segment_count - 1u];
        start = l->start + l->count;
    }
    if (g->segment_count >= PSX_GAME_MAX_SEGMENTS) return false;
    g->segment[g->segment_count++] = (PsxGameSegment){ start, count, (int16_t)file, swap, false, source };
    return true;
}

static uint32_t total_sectors(const PsxGameImage *g)
{
    const PsxGameSegment *const l = g->segment_count ? &g->segment[g->segment_count - 1u] : NULL;
    return l ? l->start + l->count : 0u;
}

static bool cue_line(PsxGameImage *g, const char *text)
{
    const size_t n = strlen(text);
    if (g->cue_size + n + 1u >= CUE_CAP) return false;
    memcpy(g->cue + g->cue_size, text, n + 1u);
    g->cue_size += n;
    return true;
}

static bool cue_track(PsxGameImage *g, unsigned number, const char *mode)
{
    char line[64];
    snprintf(line, sizeof line, "TRACK %02u %s\n", number, mode);
    return cue_line(g, line);
}

static bool cue_index(PsxGameImage *g, unsigned index, uint32_t sector)
{
    char line[64];
    if (sector / 4500u > 99u) return false;
    snprintf(line, sizeof line, "INDEX %02u %02u:%02u:%02u\n", index, (unsigned)(sector / 4500u), (unsigned)(sector / 75u % 60u), (unsigned)(sector % 75u));
    return cue_line(g, line);
}

/* Une seule piste de donnees : disque sans musique, ou copie dont on a retire la musique et les videos. Rien ne permet de les distinguer,
 * alors les pistes demandees existent mais sont muettes, et une lecture hors du disque avance au lieu de bloquer le jeu. */
static bool finish(PsxGameImage *g, bool declared)
{
    if (g->sector_size == 2048u) {                     /* presente comme un BIN complet : certains jeux relisent les en-tetes des secteurs */
        for (unsigned i = 0u; i < g->segment_count; ++i) if (g->segment[i].file >= 0) g->segment[i].cooked = true;
        for (char *p = g->cue; (p = strstr(p, "MODE1/2048")) != NULL; ) memcpy(p, "MODE2/2352", 10u);
        g->sector_size = 2352u;
        g->group_file = -1;
        g->group = malloc(GROUP * 2048u + 31u);
        if (!g->group) { g->error = "Mémoire insuffisante"; return false; }
    }
    if (!declared && g->track_count == 1u && g->sector_size == 2352u && !cue_line(g, "REM DREAMPSX ALLEGE 60 30\n")) { g->error = "Feuille CUE trop longue"; return false; }
    if (total_sectors(g) > 0x7fffffffu / g->sector_size) { g->error = "Image trop grande"; return false; }
    g->size = total_sectors(g) * g->sector_size;
    if (g->size == 0u) { g->error = "Image vide"; return false; }
    return true;
}

/* ------------------------------------------------------------------ BIN seul et ISO */

static bool select_file(PsxGameImage *g, int file, uint32_t *size)
{
    if (g->open_file == file) return true;
    if (g->handle) { g->io.close(g->io.user, g->handle); g->handle = NULL; }
    g->open_file = -1;
    uint32_t n = 0u;
    g->handle = g->io.open(g->io.user, g->path[file], &n);
    if (!g->handle) return false;
    g->open_file = file;
    if (size) *size = n;
    return true;
}

static bool open_raw(PsxGameImage *g, const char *path)
{
    static const uint8_t sync[12] = { 0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0 };
    uint8_t head[16];
    uint32_t size = 0u, first = 0u;
    const char *mode = "MODE1/2048";
    g->path = malloc(sizeof *g->path);
    if (!g->path) { g->error = "Mémoire insuffisante"; return false; }
    snprintf(g->path[0], sizeof g->path[0], "%s", path);
    g->file_count = 1u;
    if (!select_file(g, 0, &size)) { g->error = "Fichier introuvable"; return false; }
    if (size < 32u * 2048u || !g->io.read(g->io.user, g->handle, 0u, head, sizeof head)) { g->error = "Fichier illisible ou trop petit"; return false; }
    if (memcmp(head, sync, sizeof sync) == 0) {
        g->sector_size = 2352u;
        mode = head[15] == 1u ? "MODE1/2352" : "MODE2/2352";
        /* certaines copies commencent par les deux secondes de silence du disque */
        for (unsigned k = 0u; k < 2u; ++k) {
            uint8_t id[8];
            const uint32_t at = (k * 150u + 16u) * 2352u + (head[15] == 1u ? 16u : 24u);
            if (at + 8u <= size && g->io.read(g->io.user, g->handle, at, id, sizeof id) && memcmp(id + 1, "CD001", 5u) == 0) { first = k * 150u; break; }
        }
    } else {
        uint8_t id[8];
        if (!g->io.read(g->io.user, g->handle, 16u * 2048u, id, sizeof id) || memcmp(id + 1, "CD001", 5u) != 0) {
            g->error = "Ce fichier n'est pas une image de CD PlayStation"; return false;
        }
        g->sector_size = 2048u;
    }
    if (!add_segment(g, size / g->sector_size, 0, 0u, false)) return false;
    g->track_count = 1u;
    if (!cue_line(g, "FILE \"IMAGE\" BINARY\n") || !cue_track(g, 1u, mode) || !cue_index(g, 1u, first)) return false;
    return finish(g, false);
}

/* ------------------------------------------------------------------ CUE */

static char *word(char **cursor)
{
    char *p = *cursor, *start;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '"') {
        start = ++p;
        while (*p && *p != '"') ++p;
    } else {
        start = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
    }
    if (*p) *p++ = 0;
    *cursor = p;
    return start;
}

static bool parse_time(const char *s, uint32_t *sector)
{
    unsigned m, sec, f;
    if (sscanf(s, "%u:%u:%u", &m, &sec, &f) != 3 || sec > 59u || f > 74u || m > 999u) return false;
    *sector = (m * 60u + sec) * 75u + f;
    return true;
}

typedef struct { uint8_t file; bool has0; uint32_t pregap, postgap, index0, index1; char mode[12]; } CueTrack;

static bool open_cue(PsxGameImage *g, const char *path)
{
    CueTrack *t = NULL;
    uint32_t *sizes = NULL;
    char *text = NULL, *declared = NULL;
    uint32_t size = 0u;
    size_t dir = 0u;
    bool ok = false;
    void *h = g->io.open(g->io.user, path, &size);
    g->error = "Feuille CUE illisible";
    if (!h) { g->error = "Fichier introuvable"; return false; }
    if (size == 0u || size > 65536u || !(text = malloc(size + 1u)) || !g->io.read(g->io.user, h, 0u, text, size)) {
        g->io.close(g->io.user, h); free(text); return false;
    }
    g->io.close(g->io.user, h);
    text[size] = 0;
    for (size_t i = 0u; path[i]; ++i) if (path[i] == '/') dir = i + 1u;

    unsigned files = 0u, tracks = 0u;
    for (const char *p = text; *p; ) {             /* combien de fichiers ? */
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (starts_ci(p, "FILE")) ++files;
        while (*p && *p != '\n') ++p;
    }
    if (files == 0u || files > PSX_DISC_MAX_TRACKS) goto out;
    g->path = calloc(files, sizeof *g->path);
    sizes = calloc(files, sizeof *sizes);
    t = calloc(PSX_DISC_MAX_TRACKS, sizeof *t);
    if (!g->path || !sizes || !t) { g->error = "Mémoire insuffisante"; goto out; }

    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line[strcspn(line, "\r")] = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (starts_ci(p, "REM DREAMPSX ")) { declared = p; continue; }
        char *const command = word(&p);
        if (starts_ci(command, "FILE")) {
            char *name = word(&p);
            for (char *q = name; *q; ++q) if (*q == '/' || *q == '\\') name = q + 1;        /* seul le nom compte : les chemins viennent d'un autre appareil */
            char *const out = g->path[g->file_count];
            snprintf(out, PSX_GAME_PATH_MAX, "%.*s%s", (int)dir, path, name);
            if (!select_file(g, (int)g->file_count, &sizes[g->file_count])) {
                /* fichier renomme : un BIN qui porte le meme nom que le CUE convient s'il est seul */
                snprintf(out, PSX_GAME_PATH_MAX, "%s", path);
                const size_t n = strlen(out);
                if (files != 1u || n < 4u) { g->error = "Un fichier BIN cité par le CUE manque"; goto out; }
                memcpy(out + n - 3u, "bin", 3u);
                if (!select_file(g, 0, &sizes[0])) { g->error = "Le fichier BIN cité par le CUE manque"; goto out; }
            }
            ++g->file_count;
        } else if (starts_ci(command, "TRACK")) {
            if (g->file_count == 0u || tracks >= PSX_DISC_MAX_TRACKS) goto out;
            (void)word(&p);
            CueTrack *const n = &t[tracks++];
            n->file = (uint8_t)(g->file_count - 1u);
            snprintf(n->mode, sizeof n->mode, "%s", word(&p));
            n->index1 = 0xffffffffu;
            const uint16_t s = starts_ci(n->mode, "AUDIO") || ends_ci(n->mode, "2352") ? 2352u : ends_ci(n->mode, "2048") ? 2048u : 0u;
            if (s == 0u || (g->sector_size != 0u && g->sector_size != s)) { g->error = "Type de piste non pris en charge"; goto out; }
            g->sector_size = s;
        } else if (tracks != 0u && starts_ci(command, "INDEX")) {
            const unsigned n = (unsigned)atoi(word(&p));
            uint32_t at;
            if (!parse_time(word(&p), &at)) goto out;
            if (n == 0u) { t[tracks - 1u].index0 = at; t[tracks - 1u].has0 = true; }
            else if (n == 1u) t[tracks - 1u].index1 = at;
        } else if (tracks != 0u && starts_ci(command, "PREGAP")) {
            if (!parse_time(word(&p), &t[tracks - 1u].pregap)) goto out;
        } else if (tracks != 0u && starts_ci(command, "POSTGAP")) {
            if (!parse_time(word(&p), &t[tracks - 1u].postgap)) goto out;
        }
    }
    if (tracks == 0u) goto out;
    if (declared) { if (!cue_line(g, declared) || !cue_line(g, "\n")) goto out; }
    if (!cue_line(g, "FILE \"IMAGE\" BINARY\n")) goto out;
    for (unsigned i = 0u; i < tracks; ++i) {
        const CueTrack *const c = &t[i];
        const bool first_of_file = i == 0u || t[i - 1u].file != c->file;
        const uint32_t length = sizes[c->file] / g->sector_size;
        if (c->index1 == 0xffffffffu) goto out;
        const uint32_t from = first_of_file ? 0u : c->has0 ? c->index0 : c->index1;
        const uint32_t to = i + 1u < tracks && t[i + 1u].file == c->file ? (t[i + 1u].has0 ? t[i + 1u].index0 : t[i + 1u].index1) : length;
        if (from > c->index1 || c->index1 >= to || to > length) { g->error = "Le fichier BIN est incomplet"; goto out; }
        const uint32_t base = total_sectors(g);
        const uint32_t gap = i == 0u ? 0u : c->pregap;         /* deux secondes non copiees dans le BIN : la suite du disque est decalee d'autant */
        if (!add_segment(g, gap, -1, 0u, false) || !add_segment(g, to - from, c->file, from, false) || !add_segment(g, c->postgap, -1, 0u, false)) goto out;
        if (!cue_track(g, i + 1u, c->mode)) goto out;
        if (i != 0u && gap + (c->index1 - from) != 0u && !cue_index(g, 0u, base)) goto out;
        if (!cue_index(g, 1u, base + gap + (c->index1 - from))) goto out;
    }
    g->track_count = tracks;
    g->error = NULL;
    ok = finish(g, declared != NULL);
out:
    free(t); free(sizes); free(text);
    return ok;
}

/* ------------------------------------------------------------------ CHD */
#ifdef DREAMPSX_CHD
#define RAW_BLOCK 32768u             /* le CHD est lu par blocs alignes : beaucoup plus rapide sur CD que de petites lectures */
#define RAW_BLOCKS 4u
#define HUNKS 2u

struct PsxGameChd {
    core_file file;
    PsxGameImage *g;
    void *handle;
    uint32_t size, position;
    chd_file *chd;
    uint32_t frames_per_hunk, hunk_bytes;
    uint8_t *raw_memory, *raw[RAW_BLOCKS];
    uint32_t raw_index[RAW_BLOCKS];
    unsigned raw_next;
    uint8_t *hunk[HUNKS];
    uint32_t hunk_index[HUNKS];
    unsigned hunk_next;
};

static uint64_t cf_size(core_file *f) { return ((struct PsxGameChd *)f->argp)->size; }
static int cf_close(core_file *f) { (void)f; return 0; }
static int cf_seek(core_file *f, int64_t offset, int whence)
{
    struct PsxGameChd *const c = f->argp;
    const int64_t at = whence == SEEK_SET ? offset : whence == SEEK_CUR ? (int64_t)c->position + offset : (int64_t)c->size + offset;
    if (at < 0 || at > (int64_t)c->size) return -1;
    c->position = (uint32_t)at;
    return 0;
}
static size_t cf_read(void *destination, size_t size, size_t count, core_file *f)
{
    struct PsxGameChd *const c = f->argp;
    uint8_t *out = destination;
    size_t left = size * count, done = 0u;
    if (size == 0u) return 0u;
    if (left > c->size - c->position) left = c->size - c->position;
    while (left != 0u) {
        const uint32_t block = c->position / RAW_BLOCK, in = c->position % RAW_BLOCK;
        unsigned s = 0u;
        while (s < RAW_BLOCKS && c->raw_index[s] != block) ++s;
        if (s == RAW_BLOCKS) {
            uint32_t n = c->size - block * RAW_BLOCK;
            if (n > RAW_BLOCK) n = RAW_BLOCK;
            s = c->raw_next;
            c->raw_next = (s + 1u) % RAW_BLOCKS;
            c->raw_index[s] = 0xffffffffu;
            if (!c->g->io.read(c->g->io.user, c->handle, block * RAW_BLOCK, c->raw[s], n)) break;
            c->raw_index[s] = block;
        }
        size_t n = RAW_BLOCK - in;
        if (n > left) n = left;
        memcpy(out, c->raw[s] + in, n);
        out += n; done += n; left -= n; c->position += (uint32_t)n;
    }
    return done / size;
}

static void close_chd(PsxGameImage *g)
{
    struct PsxGameChd *const c = g->chd;
    if (!c) return;
    if (c->chd) chd_close(c->chd);
    if (c->handle) g->io.close(g->io.user, c->handle);
    for (unsigned i = 0u; i < HUNKS; ++i) free(c->hunk[i]);
    free(c->raw_memory);
    free(c);
    g->chd = NULL;
}

static bool open_chd(PsxGameImage *g, const char *path)
{
    struct PsxGameChd *const c = calloc(1u, sizeof *c);
    if (!c) { g->error = "Mémoire insuffisante"; return false; }
    g->chd = c;
    c->g = g;
    c->handle = g->io.open(g->io.user, path, &c->size);
    if (!c->handle) { g->error = "Fichier introuvable"; return false; }
    c->raw_memory = malloc(RAW_BLOCK * RAW_BLOCKS + 31u);
    if (!c->raw_memory) { g->error = "Mémoire insuffisante"; return false; }
    for (unsigned i = 0u; i < RAW_BLOCKS; ++i) {
        c->raw[i] = (uint8_t *)(((uintptr_t)c->raw_memory + 31u) & ~(uintptr_t)31u) + i * RAW_BLOCK;
        c->raw_index[i] = 0xffffffffu;
    }
    c->file = (core_file){ c, cf_size, cf_read, cf_close, cf_seek };
    const chd_error e = chd_open_core_file(&c->file, CHD_OPEN_READ, NULL, &c->chd);
    if (e != CHDERR_NONE) {
        c->chd = NULL;
        g->error = e == CHDERR_REQUIRES_PARENT ? "Ce CHD dépend d'un autre CHD" :
                   e == CHDERR_OUT_OF_MEMORY ? "Mémoire insuffisante, ou CHD compressé en Zstandard" :
                   e == CHDERR_UNSUPPORTED_FORMAT || e == CHDERR_UNSUPPORTED_VERSION ? "Compression CHD non prise en charge" : "Fichier CHD abîmé ou illisible";
        return false;
    }
    const chd_header *const h = chd_get_header(c->chd);
    if (h->hunkbytes == 0u || h->hunkbytes % CHD_UNIT != 0u || h->hunkbytes > 256u * 1024u) { g->error = "Ce CHD n'est pas une image de CD"; return false; }
    c->hunk_bytes = h->hunkbytes;
    c->frames_per_hunk = h->hunkbytes / CHD_UNIT;
    for (unsigned i = 0u; i < HUNKS; ++i) {
        c->hunk[i] = malloc(h->hunkbytes);
        c->hunk_index[i] = 0xffffffffu;
        if (!c->hunk[i]) { g->error = "Mémoire insuffisante"; return false; }
    }
    uint32_t frame = 0u;
    if (!cue_line(g, "FILE \"IMAGE\" BINARY\n")) return false;
    for (unsigned i = 0u; i < PSX_DISC_MAX_TRACKS; ++i) {
        char meta[256], type[32] = "", sub[32] = "", pgtype[32] = "", pgsub[32] = "";
        int number = 0, frames = 0, pregap = 0, postgap = 0;
        uint32_t length = 0u;
        memset(meta, 0, sizeof meta);
        if (chd_get_metadata(c->chd, CDROM_TRACK_METADATA2_TAG, i, meta, sizeof meta - 1u, &length, NULL, NULL) == CHDERR_NONE) {
            if (sscanf(meta, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d PREGAP:%d PGTYPE:%31s PGSUB:%31s POSTGAP:%d", &number, type, sub, &frames, &pregap, pgtype, pgsub, &postgap) < 5) break;
        } else if (chd_get_metadata(c->chd, CDROM_TRACK_METADATA_TAG, i, meta, sizeof meta - 1u, &length, NULL, NULL) == CHDERR_NONE) {
            if (sscanf(meta, "TRACK:%d TYPE:%31s SUBTYPE:%31s FRAMES:%d", &number, type, sub, &frames) != 4) break;
        } else break;
        const bool audio = strcmp(type, "AUDIO") == 0;
        const char *const mode = audio ? "AUDIO" : strcmp(type, "MODE2_RAW") == 0 ? "MODE2/2352" : strcmp(type, "MODE1_RAW") == 0 ? "MODE1/2352" :
                                 strcmp(type, "MODE1") == 0 || strcmp(type, "MODE2_FORM1") == 0 ? "MODE1/2048" : NULL;
        const uint16_t size = mode && ends_ci(mode, "2048") ? 2048u : 2352u;
        if (!mode || frames <= 0 || pregap < 0 || postgap < 0 || (g->sector_size != 0u && g->sector_size != size)) { g->error = "Type de piste non pris en charge"; return false; }
        g->sector_size = size;
        const bool stored = pgtype[0] == 'V';             /* silence de debut de piste present dans le CHD */
        const uint32_t base = total_sectors(g), gap = i == 0u && !stored ? 0u : (uint32_t)pregap;
        if (stored && pregap >= frames) { g->error = "Fichier CHD abîmé ou illisible"; return false; }
        if ((!stored && !add_segment(g, gap, -1, 0u, false)) || !add_segment(g, (uint32_t)frames, 0, frame, audio) || !add_segment(g, (uint32_t)postgap, -1, 0u, false)) return false;
        if (!cue_track(g, i + 1u, mode) || (gap != 0u && i != 0u && !cue_index(g, 0u, base)) || !cue_index(g, 1u, base + gap)) return false;
        frame += ((uint32_t)frames + 3u) & ~3u;           /* chaque piste est completee a un multiple de quatre secteurs */
        ++g->track_count;
    }
    if (g->track_count == 0u) { g->error = "Ce CHD n'est pas une image de CD"; return false; }
    if ((uint64_t)frame * CHD_UNIT > h->logicalbytes + 4u * CHD_UNIT) { g->error = "Fichier CHD abîmé ou illisible"; return false; }
    return finish(g, false);
}

static const uint8_t *chd_frame(struct PsxGameChd *c, uint32_t frame)
{
    const uint32_t index = frame / c->frames_per_hunk;
    unsigned s = 0u;
    while (s < HUNKS && c->hunk_index[s] != index) ++s;
    if (s == HUNKS) {
        s = c->hunk_next;
        c->hunk_next = (s + 1u) % HUNKS;
        c->hunk_index[s] = 0xffffffffu;
        if (chd_read(c->chd, index, c->hunk[s]) != CHDERR_NONE) return NULL;
        c->hunk_index[s] = index;
    }
    return c->hunk[s] + (frame % c->frames_per_hunk) * CHD_UNIT;
}
#else
struct PsxGameChd { int unused; };
static void close_chd(PsxGameImage *g) { (void)g; }
static bool open_chd(PsxGameImage *g, const char *path) { (void)path; g->error = "Lecture des CHD absente de cette version"; return false; }
static const uint8_t *chd_frame(struct PsxGameChd *c, uint32_t frame) { (void)c; (void)frame; return NULL; }
#endif

/* ------------------------------------------------------------------ interface */

void psx_game_image_close(PsxGameImage *g)
{
    if (!g) return;
    const char *const error = g->error;
    close_chd(g);
    if (g->handle) g->io.close(g->io.user, g->handle);
    free(g->path);
    free(g->cue);
    free(g->group);
    memset(g, 0, sizeof *g);
    g->open_file = -1;
    g->error = error;
}

bool psx_game_image_open(PsxGameImage *g, const PsxGameIo *io, const char *path)
{
    bool ok = false;
    if (!g || !io || !path) return false;
    memset(g, 0, sizeof *g);
    g->open_file = -1;
    g->io = *io;
    g->format = psx_game_format(path);
    g->cue = malloc(CUE_CAP);
    if (!g->cue) { g->error = "Mémoire insuffisante"; return false; }
    g->cue[0] = 0;
    switch (g->format) {
    case PSX_GAME_CUE: ok = open_cue(g, path); break;
    case PSX_GAME_CHD: ok = open_chd(g, path); break;
    case PSX_GAME_BIN:
    case PSX_GAME_ISO: ok = open_raw(g, path); break;
    default: g->error = "Format de fichier inconnu"; break;
    }
    if (!ok) { if (!g->error) g->error = "Image de disque non prise en charge"; psx_game_image_close(g); }
    return ok;
}

static uint8_t bcd(uint32_t v) { return (uint8_t)(v / 10u << 4 | v % 10u); }

/* Secteur complet de 2352 octets a partir des 2048 octets utiles : synchronisation, adresse, mode 2 forme 1 ; les codes de controle restent a zero. */
static bool cooked_sector(PsxGameImage *g, const PsxGameSegment *s, uint32_t sector, uint8_t out[2352])
{
    const uint32_t from = s->source + sector, address = s->start + sector + 150u;
    const uint8_t *data;
    if (g->chd) data = chd_frame(g->chd, from);
    else {
        uint8_t *const group = (uint8_t *)(((uintptr_t)g->group + 31u) & ~(uintptr_t)31u);
        const uint32_t first = from - from % GROUP;
        if (g->group_file != s->file || g->group_first != first) {
            uint32_t n = s->source + s->count - first;
            if (n > GROUP) n = GROUP;
            g->group_file = -1;
            if (!select_file(g, s->file, NULL) || !g->io.read(g->io.user, g->handle, first * 2048u, group, n * 2048u)) return false;
            g->group_file = s->file; g->group_first = first;
        }
        data = group + (from - first) * 2048u;
    }
    if (!data) return false;
    memset(out, 0, 2352u);
    memset(out + 1, 255, 10u);
    out[12] = bcd(address / 4500u); out[13] = bcd(address / 75u % 60u); out[14] = bcd(address % 75u); out[15] = 2u;
    out[18] = out[22] = 8u;
    memcpy(out + 24, data, 2048u);
    return true;
}

bool psx_game_image_read(void *context, size_t offset, void *destination, size_t length)
{
    PsxGameImage *const g = context;
    uint8_t *out = destination;
    if (!g || g->sector_size == 0u || offset > g->size || length > g->size - offset) return false;
    unsigned lo = 0u, hi = g->segment_count;
    const uint32_t first = (uint32_t)(offset / g->sector_size);
    while (hi - lo > 1u) { const unsigned m = (lo + hi) / 2u; if (g->segment[m].start <= first) lo = m; else hi = m; }
    while (length != 0u) {
        const PsxGameSegment *const s = &g->segment[lo];
        const uint32_t in = (uint32_t)offset - s->start * g->sector_size, room = s->count * g->sector_size - in;
        size_t n = length < room ? length : room;
        if (s->file < 0) memset(out, 0, n);
        else if (s->cooked) {
            uint8_t raw[2352];
            const uint32_t at = in % 2352u;
            if (!cooked_sector(g, s, in / 2352u, raw)) return false;
            if (n > 2352u - at) n = 2352u - at;
            memcpy(out, raw + at, n);
        }
        else if (g->chd) {
            const uint32_t sector = in / g->sector_size, at = in % g->sector_size;
            const uint8_t *const p = chd_frame(g->chd, s->source + sector);
            if (!p) return false;
            if (n > g->sector_size - at) n = g->sector_size - at;
            if (s->swap) for (size_t i = 0u; i < n; ++i) out[i] = p[(at + i) ^ 1u];
            else memcpy(out, p + at, n);
        } else {
            if (!select_file(g, s->file, NULL) || !g->io.read(g->io.user, g->handle, s->source * g->sector_size + in, out, (uint32_t)n)) return false;
        }
        out += n; offset += n; length -= n;
        if (n == room && lo + 1u < g->segment_count) ++lo;
    }
    return true;
}

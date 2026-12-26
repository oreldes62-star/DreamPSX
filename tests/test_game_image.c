/* Le meme petit disque (donnees + deux pistes audio) ouvert comme CUE/BIN, CUE a plusieurs BIN et CHD doit donner la meme image. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "../tools/stdio_game_io.h"

#define S 2352u
static uint8_t disc[116u * S];
static char dir[200];

static void put(const char *name, const void *data, size_t n)
{
    char p[256]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "wb"); assert(f); assert(fwrite(data, 1, n, f) == n); fclose(f);
}
static void puts_file(const char *name, const char *text) { put(name, text, strlen(text)); }

static void make_disc(void)
{
    for (unsigned l = 0; l < 61u; ++l) {
        uint8_t *b = disc + l * S; const unsigned a = l + 150u, m = a / 4500u, s = a / 75u % 60u, f = a % 75u;
        memset(b + 1, 255, 10);
        b[12] = (uint8_t)(m / 10u << 4 | m % 10u); b[13] = (uint8_t)(s / 10u << 4 | s % 10u); b[14] = (uint8_t)(f / 10u << 4 | f % 10u); b[15] = 2u;
        b[18] = b[22] = 8u;
        for (unsigned i = 0; i < 2048u; ++i) b[24u + i] = (uint8_t)(l * 7u + i / 64u);
        if (l == 16u) { memset(b + 24, 0, 2048); b[24] = 1u; memcpy(b + 25, "CD001\1", 6); }
    }
    for (unsigned k = 0; k < 55u * 588u; ++k) {
        const unsigned i = k < 30u * 588u ? k : k - 30u * 588u, seed = k < 30u * 588u ? 1000u : 5000u;
        const int16_t l = (int16_t)((seed + i / 588u) & 0x7fffu), r = (int16_t)-(int)((seed * 3u + i / 588u) & 0x7fffu);
        uint8_t *b = disc + 61u * S + k * 4u;
        b[0] = (uint8_t)l; b[1] = (uint8_t)((uint16_t)l >> 8); b[2] = (uint8_t)r; b[3] = (uint8_t)((uint16_t)r >> 8);
    }
}

/* La piste 2 est precedee de deux secondes de silence absentes du fichier. */
static void check(const char *path, unsigned silence)
{
    static PsxGameImage g; static PsxDiscImage d; static uint8_t got[40000]; static uint8_t want[(116u + 150u) * S];
    if (!psx_game_image_open(&g, &stdio_io, path)) { fprintf(stderr, "%s : %s\n", path, g.error); abort(); }
    memset(want, 0, sizeof want);
    memcpy(want, disc, 61u * S); memcpy(want + (61u + silence) * S, disc + 61u * S, 55u * S);
    assert(g.track_count == 3u && g.size == (116u + silence) * S);
    assert(psx_disc_mount_cue_reader(&d, g.cue, g.cue_size, g.size, psx_game_image_read, &g));
    assert(d.track_count == 3u && !d.stripped);
    assert(d.tracks[1].index01_lba == 61u + silence && d.tracks[2].start_lba == 91u + silence && d.tracks[2].index01_lba == 96u + silence);
    srand(1);
    for (unsigned k = 0; k < 400u; ++k) {               /* morceaux quelconques, a cheval sur les pistes et les blocs compresses */
        const size_t at = (size_t)rand() % g.size; size_t n = 1u + (size_t)rand() % sizeof got;
        if (n > g.size - at) n = g.size - at;
        assert(psx_game_image_read(&g, at, got, n) && memcmp(got, want + at, n) == 0);
    }
    assert(!psx_game_image_read(&g, g.size - 1u, got, 2u));
    psx_game_image_close(&g);
}

static void refused(const char *name)
{
    static PsxGameImage g; char p[256]; snprintf(p, sizeof p, "%s/%s", dir, name);
    assert(!psx_game_image_open(&g, &stdio_io, p) && g.error);
}

int main(int argc, char **argv)
{
    char p[300]; static uint8_t iso[40u * 2048u]; static PsxGameImage g; static PsxDiscImage d; uint8_t s[2048];
    assert(argc == 3);
    snprintf(dir, sizeof dir, "%s", argv[2]);
    make_disc();
    put("gi_one.bin", disc, sizeof disc);
    puts_file("gi_one.cue", "FILE \"C:\\jeux\\gi_one.bin\" BINARY\r\n TRACK 01 MODE2/2352\r\n  INDEX 01 00:00:00\r\n TRACK 02 AUDIO\r\n  PREGAP 00:02:00\r\n  INDEX 01 00:00:61\r\n"
              " TRACK 03 AUDIO\r\n  INDEX 00 00:01:16\r\n  INDEX 01 00:01:21\r\n");
    put("gi_a.bin", disc, 61u * S); put("gi_b.bin", disc + 61u * S, 30u * S); put("gi_c.bin", disc + 91u * S, 25u * S);
    puts_file("gi_multi.cue", "FILE \"gi_a.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\nFILE \"gi_b.bin\" BINARY\n TRACK 02 AUDIO\n PREGAP 00:02:00\n INDEX 01 00:00:00\n"
              "FILE \"gi_c.bin\" BINARY\n TRACK 03 AUDIO\n INDEX 00 00:00:00\n INDEX 01 00:00:05");
    snprintf(p, sizeof p, "%s/gi_one.cue", dir); check(p, 150u);
    snprintf(p, sizeof p, "%s/gi_multi.cue", dir); check(p, 150u);
    snprintf(p, sizeof p, "%s/mini.chd", argv[1]); check(p, 150u);

    /* BIN seul : donnees montees, pistes muettes ajoutees */
    put("gi_solo.bin", disc, 61u * S);
    snprintf(p, sizeof p, "%s/gi_solo.bin", dir);
    assert(psx_game_image_open(&g, &stdio_io, p));
    assert(psx_disc_mount_cue_reader(&d, g.cue, g.cue_size, g.size, psx_game_image_read, &g) && d.stripped && d.track_count == 61u);
    assert(psx_disc_read_sector(&d, 20u, s) && s[0] == 140u);
    psx_game_image_close(&g);
    /* ISO */
    for (unsigned i = 0; i < 40u; ++i) memcpy(iso + i * 2048u, disc + i * S + 24u, 2048u);
    put("gi_x.iso", iso, sizeof iso);
    snprintf(p, sizeof p, "%s/gi_x.iso", dir);
    assert(psx_game_image_open(&g, &stdio_io, p));
    assert(psx_disc_mount_cue_reader(&d, g.cue, g.cue_size, g.size, psx_game_image_read, &g) && d.sector_count == 40u);
    assert(psx_disc_read_sector(&d, 20u, s) && memcmp(s, iso + 20u * 2048u, 2048u) == 0);
    {   /* en-tetes reconstruits : memes que sur le vrai disque */
        uint8_t raw[2352];
        for (unsigned l = 0; l < 40u; ++l) { assert(psx_game_image_read(&g, l * S, raw, S)); assert(memcmp(raw, disc + l * S, S) == 0); }
    }
    psx_game_image_close(&g);
    /* fichiers refuses avec une raison */
    puts_file("gi_bad.cue", "FILE \"absent.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n"); refused("gi_bad.cue");
    puts_file("gi_bad.chd", "pas un chd"); refused("gi_bad.chd");
    puts_file("gi_empty.cue", ""); refused("gi_empty.cue");
    memset(iso, 7, sizeof iso); put("gi_bad.iso", iso, sizeof iso); refused("gi_bad.iso");
    refused("gi_absent.bin"); refused("gi_absent.zip");
    puts("ok");
    return 0;
}

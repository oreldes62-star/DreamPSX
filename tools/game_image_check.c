/* game_image_check jeu.{cue,bin,iso,chd} [sortie.bin] : ouvre un jeu, montre la feuille CUE reconstruite et une empreinte par piste ; peut extraire l'image. */
#include <stdlib.h>
#include <string.h>
#include "stdio_game_io.h"
int main(int argc, char **argv)
{
    static PsxGameImage g; static PsxDiscImage d; static uint8_t b[65536];
    FILE *o = argc > 2 ? fopen(argv[2], "wb") : NULL;
    if (argc < 2) return 2;
    if (!psx_game_image_open(&g, &stdio_io, argv[1])) { printf("echec : %s\n", g.error); return 1; }
    printf("%u octets, %u pistes, %u segments\n%s", g.size, g.track_count, g.segment_count, g.cue);
    if (!psx_disc_mount_cue_reader(&d, g.cue, g.cue_size, g.size, psx_game_image_read, &g)) { puts("montage refuse"); return 1; }
    for (unsigned t = 0; t < g.track_count; ++t) {
        uint64_t h = 1469598103934665603ull;
        size_t at = (d.first_sector + d.tracks[t].start_lba) * (size_t)g.sector_size;
        const size_t end = (d.first_sector + d.tracks[t].end_lba) * (size_t)g.sector_size;
        while (at < end) {
            const size_t n = end - at < sizeof b ? end - at : sizeof b;
            if (!psx_game_image_read(&g, at, b, n)) { printf("lecture impossible a %zu\n", at); return 1; }
            for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
            if (o) fwrite(b, 1, n, o);
            at += n;
        }
        printf("piste %02u lba %zu-%zu empreinte %016llx\n", t + 1, d.tracks[t].start_lba, d.tracks[t].end_lba, (unsigned long long)h);
    }
    if (o) fclose(o);
    psx_game_image_close(&g);
    return 0;
}

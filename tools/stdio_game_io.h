/* PsxGameIo au-dessus de stdio, pour les outils et les tests sur ordinateur. */
#include <stdio.h>
#include "dreampsx/game_image.h"
static void *stdio_open(void *user, const char *path, uint32_t *size)
{
    FILE *const f = fopen(path, "rb");
    long n;
    (void)user;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f);
    if (n < 0 || n > 0x7fffffffL) { fclose(f); return NULL; }
    *size = (uint32_t)n;
    return f;
}
static bool stdio_read(void *user, void *h, uint32_t offset, void *dst, uint32_t length)
{
    (void)user;
    return fseek(h, (long)offset, SEEK_SET) == 0 && fread(dst, 1, length, h) == length;
}
static void stdio_close(void *user, void *h) { (void)user; fclose(h); }
static const PsxGameIo stdio_io = { NULL, stdio_open, stdio_read, stdio_close };

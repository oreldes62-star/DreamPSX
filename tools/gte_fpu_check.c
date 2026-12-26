/* Compare RTPS/RTPT par le FPU du SH4 a la version entiere exacte (qemu-sh4). Voir tools/gte_fpu_check.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dreampsx/gte.h"
static PsxGte a, b;
unsigned long gte_fpu_hits;
static unsigned fpscr_get(void) { unsigned v; __asm__("sts fpscr,%0" : "=r"(v)); return v; }
static void fpscr_set(unsigned v) { __asm__ __volatile__("lds %0,fpscr" : : "r"(v)); }
static int rnd(int lo, int hi) { return lo + (int)((unsigned)(rand() ^ (rand() << 15)) % (unsigned)(hi - lo + 1)); }
int main(void)
{
    static const int reg[] = { 8, 9, 10, 11, 12, 13, 14, 16, 17, 18, 19, 24, 25, 26, 27 };
    unsigned long n = 0, diff[15] = { 0 }, big[15] = { 0 }, flag = 0;
    const unsigned dbl = fpscr_get(), sgl = dbl & ~0x00080000u;
    for (int round = 0; round < 200000; ++round) {
        const int wild = round % 10 == 0;
        for (int i = 0; i < 5; ++i) {
            const unsigned v = i == 4 ? (unsigned)rnd(-4096, 4096) : (unsigned)(rnd(-4096, 4096) & 0xffff) | (unsigned)rnd(-4096, 4096) << 16;
            psx_gte_write_control(&a, i, v); psx_gte_write_control(&b, i, v);
        }
        for (int i = 5; i < 8; ++i) { const unsigned v = (unsigned)(i == 7 ? rnd(wild ? -2000 : 600, wild ? 40000 : 12000) : rnd(-3000, 3000)); psx_gte_write_control(&a, i, v); psx_gte_write_control(&b, i, v); }
        const unsigned k[5] = { 160u << 16, 120u << 16, (unsigned)rnd(200, 1000), (unsigned)rnd(-500, 500), (unsigned)rnd(0, 1 << 24) };
        for (int i = 0; i < 5; ++i) { psx_gte_write_control(&a, 24 + i, k[i]); psx_gte_write_control(&b, 24 + i, k[i]); }
        for (int i = 0; i < 6; ++i) { const unsigned v = i & 1 ? (unsigned)rnd(-600, 600) & 0xffffu : (unsigned)(rnd(-600, 600) & 0xffff) | (unsigned)rnd(-600, 600) << 16; psx_gte_write_data(&a, i, v); psx_gte_write_data(&b, i, v); }
        const unsigned op = round & 1 ? 0x4a180001u : 0x4a280030u;
        a.immediate = true; b.immediate = false;
        fpscr_set(sgl); psx_gte_operation(op)(&a, op); psx_gte_operation(op)(&b, op); fpscr_set(dbl);
        n++;
        for (int i = 0; i < 15; ++i) {
            const int r = reg[i]; int e;
            if (a.data[r] == b.data[r]) continue;
            diff[i]++;
            if (r >= 12 && r <= 14) { const int ex = (short)a.data[r] - (short)b.data[r], ey = ((int)a.data[r] >> 16) - ((int)b.data[r] >> 16); e = abs(ex) > abs(ey) ? abs(ex) : abs(ey); }
            else e = abs((int)(a.data[r] - b.data[r]));
            if (e > 1) big[i]++;
        }
        if (a.control[31] != b.control[31]) flag++;
        memcpy(a.data, b.data, sizeof a.data);
        memcpy(a.data, b.data, sizeof a.data);
    }
    printf("par le FPU : %lu\n", gte_fpu_hits);
    printf("%lu calculs, drapeaux differents %lu\n", n, flag);
    for (int i = 0; i < 15; ++i) if (diff[i]) printf("registre %d : %lu ecarts, dont %lu de plus d'une unite\n", reg[i], diff[i], big[i]);
    return 0;
}

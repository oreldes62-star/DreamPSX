/* Les versions 32 bits du GTE doivent donner exactement les memes registres et drapeaux que les versions completes. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define PSX_GTE_NO_FAST g_complete
static int g_complete;
#include "../src/gte/gte.c"

static uint32_t g_seed = 1u;
static uint32_t rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static uint32_t value(void)
{
    static const uint32_t edge[] = { 0u, 1u, 0x7fffu, 0x8000u, 0xffffu, 0x7fff7fffu, 0x80008000u, 0xffffffffu, 0x80000000u, 0x7fffffffu, 0x3fffffffu, 0x40000000u, 0xc0000000u };
    const unsigned k = rnd() % 8u;
    if (k == 0u) return edge[rnd() % (sizeof edge / sizeof edge[0])];
    if (k < 4u) return (((rnd() % 8192u) - 4096u) & 0xffffu) | ((rnd() % 8192u) - 4096u) << 16u;
    if (k < 6u) return (uint32_t)((int32_t)rnd() >> 12);
    return rnd();
}

int main(void)
{
    static const uint8_t commands[] = { 0x01, 0x30, 0x12, 0x12, 0x12, 0x1b, 0x3f, 0x06 };
    for (unsigned n = 0u; n < 2000000u; ++n) {
        PsxGte a, b;
        const uint32_t ins = 0x4a000000u | commands[rnd() % sizeof commands] | (rnd() & 0x1fe000u) | ((rnd() & 7u) ? 1u << 19u : 0u) | (rnd() & 1u) << 10u;
        memset(&a, 0, sizeof a);
        for (unsigned i = 0u; i < 32u; ++i) { a.control[i] = value(); assert(psx_gte_write_data(&a, (uint8_t)i, value())); }
        b = a;
        g_complete = 0; assert(psx_gte_execute(&a, ins));
        g_complete = 1; assert(psx_gte_execute(&b, ins));
        if (memcmp(&a, &b, sizeof a) != 0) {
            printf("ecart : commande %08x\n", ins);
            for (unsigned i = 0u; i < 32u; ++i) if (a.data[i] != b.data[i] || a.control[i] != b.control[i]) printf(" %u : %08x/%08x  %08x/%08x\n", i, a.data[i], b.data[i], a.control[i], b.control[i]);
            return 1;
        }
    }
    puts("GTE rapide : identique");
    return 0;
}

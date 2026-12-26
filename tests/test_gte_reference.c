/* Toutes les commandes du GTE sur 3000 tirages chacune, drapeaux et cas de debordement compris. Les empreintes viennent d'un emulateur de reference
 * (Beetle PSX, 26 decembre 2026) execute sur les memes tirages. Un ecart ici se voit dans les jeux : la camera de Tomb Raider traversait les murs. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "dreampsx/gte.h"

static uint32_t r32(void) { static uint64_t s = 88172645463325252ull; s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)(s >> 16); }
static uint32_t pick(int m)
{
    const uint32_t v = r32();
    if (m == 0) return v;
    if (m == 1) return ((uint32_t)((int32_t)v >> 20) & 0xffffu) | (uint32_t)((int32_t)r32() >> 20) << 16;
    if (m == 2) return (uint32_t)((int32_t)v >> 16);
    return (uint32_t)((int32_t)v >> (r32() & 31u));
}

int main(void)
{
    static const struct { uint32_t op, hash; } gold[] = { {0x01u, 0x18ca9cd9u}, {0x06u, 0x9634b39bu}, {0x0cu, 0xa4a0533du}, {0x10u, 0x0cdd2475u}, {0x11u, 0x815a28c7u}, {0x12u, 0xc89f67d8u}, {0x13u, 0x72a332f0u}, {0x14u, 0xea0e7101u}, {0x16u, 0x26120416u}, {0x1bu, 0xdb3de120u}, {0x1cu, 0x0ce075b5u}, {0x1eu, 0x7733a239u}, {0x20u, 0xb0074846u}, {0x28u, 0x5db0edd5u}, {0x29u, 0x751c22beu}, {0x2au, 0xc1eafdc3u}, {0x2du, 0x7f9798bfu}, {0x2eu, 0xd9d4e5f6u}, {0x30u, 0x4dc6bf09u}, {0x3du, 0xe0c4ad25u}, {0x3eu, 0x88a6349fu}, {0x3fu, 0xeb634c56u}, };
    static PsxGte g;
    int bad = 0;
    psx_gte_reset(&g);
    for (unsigned o = 0; o < sizeof gold / sizeof gold[0]; ++o) {
        uint32_t h = 2166136261u, in;
        for (int k = 0; k < 3000; ++k) {
            const int m = (int)(r32() & 3u);
            for (uint8_t i = 0; i < 31u; ++i) {
                (void)psx_gte_write_control(&g, i, pick(m));
                if (i < 28u || i == 30u) (void)psx_gte_write_data(&g, i, pick(m));
            }
            in = 0x4a000000u | gold[o].op;
            if (r32() & 3u) in |= 1u << 19;
            if (r32() & 1u) in |= 1u << 10;
            if (gold[o].op == 0x12u) in |= (r32() & 0x7fu) << 13;
            (void)psx_gte_execute(&g, in);
            for (uint8_t i = 0; i < 33u; ++i) {
                uint32_t y = 0u;
                if (i < 32u) (void)psx_gte_read_data(&g, i, &y); else (void)psx_gte_read_control(&g, 31u, &y);
                h = (h ^ y) * 16777619u;
            }
        }
        if (h != gold[o].hash) { printf("commande %02x : %08x au lieu de %08x\n", (unsigned)gold[o].op, (unsigned)h, (unsigned)gold[o].hash); bad = 1; }
    }
    return bad;
}

#include "dreampsx/native.h"
#include <stddef.h>
#include "dreampsx/gte.h"
#include "native_routines.h"

/* ------------------------------------------------------------------------------------------------ Tekken 3 : dessin d'un maillage
 * Appelee pour chaque partie de personnage et de decor : melange de tables de sommets, projection, eclairage, puis polygones dans la chaine de dessin.
 *   a0 = description, a1 = tampon des polygones, a2 = table de profondeur, a3 = eclairage (0 : sans)
 * Les noms des variables sont ceux des registres du code d'origine, dont les bizarreries sont gardees. Les nombres de T() sont les durees de ses suites
 * d'instructions, comptees comme par l'interpreteur. */
#define T(n) (time += (n))
#define SC(a) (scratch + (((a) - PSX_SCRATCH_BASE) & 0x3ffu))           /* memoire rapide */
#define RM(a) (ram + ((a) & (PSX_RAM_SIZE - 1u)))
#define U32(p) (*(uint32_t *)(void *)(p))
#define S16(p) (*(int16_t *)(void *)(p))
#define U16(p) (*(uint16_t *)(void *)(p))
#define VERTEX(n, p) (d[n] = (p)[0], d[(n) + 1] = (uint32_t)(int32_t)(int16_t)(p)[1])      /* registres VXY et VZ du GTE */
#define IN_RAM(a, room) ((((a) & 0x7fffffffu) + (room)) <= PSX_RAM_SIZE)

static inline uint32_t half(uint32_t t3) { return (uint32_t)((int32_t)t3 >> 1) & 0xffff7fffu; }

/* Surface signee du triangle, comme NCLIP. */
static inline int32_t area(uint32_t p0, uint32_t p1, uint32_t p2)
{
    const int32_t ax = (int16_t)p0, ay = (int32_t)p0 >> 16;
    return (int32_t)((uint32_t)(((int16_t)p1 - ax) * (((int32_t)p2 >> 16) - ay)) - (uint32_t)(((int16_t)p2 - ax) * (((int32_t)p1 >> 16) - ay)));
}

static void project3(PsxGte *gte) { psx_gte_operation(0x4a280030u)(gte, 0x4a280030u); }
static void light3(PsxGte *gte, uint32_t op) { psx_gte_operation(op)(gte, op); }
#define light1 light3

static bool tekken_mesh(PsxMachine *m, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high)
{
    uint32_t *const r = m->cpu.gpr;
    uint8_t *const ram = m->memory.ram;
    uint8_t *const scratch = m->memory.scratchpad;
    PsxGte *const gte = &m->gte;
    uint32_t *const d = gte->data;
    const uint32_t sp = r[29] - 16u, a2 = r[6], a3 = r[7];
    uint32_t a0 = r[4], a1 = r[5], s0 = 0x1f8001b6u, s1 = 0x1f7ffffcu, s2 = 0x8009cd4eu;
    const uint32_t s3 = 0x8009bd4cu;
    uint32_t t0 = r[8], t1 = r[9], t2 = r[10], t3 = r[11], t4 = r[12], t5 = r[13], t6 = r[14], t7 = r[15], t8, t9, v0 = r[2], v1 = r[3];
    uint32_t time = 0u;
    bool halved = false, clipped = false;                       /* NCLIP a servi : ses registres sont ranges a la fin */
    uint32_t p0 = 0u, p1 = 0u, p2 = 0u;
    int32_t mac = 0;
    if (!IN_RAM(sp, 64u) || (sp & 3u) || !IN_RAM(a0, 32u) || !IN_RAM(a1, 65536u) || !IN_RAM(a2, 4096u) || ((a0 | a1 | a2) & 3u)) return false;
    t8 = U32(RM(a0));
    if (t8 != 0u && (!IN_RAM(t8, 32768u) || (t8 & 3u))) return false;
    if (a3 != 0u && t8 != 0u && !IN_RAM(U32(RM(a0 + 8u)), 32768u)) return false;
    if (t8 != 0u && !IN_RAM(U32(RM(a0 + 12u)), 32768u)) return false;
    U32(RM(sp)) = r[16]; U32(RM(sp + 4u)) = r[17]; U32(RM(sp + 8u)) = r[18]; U32(RM(sp + 12u)) = r[19];
    *low = *high = a1 & (PSX_RAM_SIZE - 1u);

    T(23u);
    t6 = s0 + 2u; t7 = s1 + 4u;
    if (t8 == 0u) goto done;
    /* sommets deja projetes, repris de la memoire rapide (v0 = 0) ou des tables (1) */
    t0 = U32(RM(t8)); t8 += 4u;
    T(7u);
    for (v0 = 0u; v0 < 2u; ++v0) {
        t9 = U32(RM(t8)); t8 += 4u; v1 = 0u;
        T(10u);
        for (; t9; --t9) {
            if (!v1) { v1 = U32(RM(t8)); t8 += 4u; T(6u); }
            t0 = v1 & 0xffu; v1 >>= 8;
            if (!v0) { t1 = U32(SC(t0 * 2u + s1)); t0 = (uint32_t)(int32_t)S16(SC(t0 + s0)); T(5u); }
            else { t1 = U32(RM(t0 * 2u + s3)); t0 = (uint32_t)(int32_t)S16(RM(t0 + s2)); T(3u); }
            U16(SC(t6)) = (uint16_t)t0; U32(SC(t7)) = t1;
            t6 += 2u; t7 += 4u;
            T(20u);
        }
    }
    /* projection des nouveaux sommets */
    v0 = 0xfffc0000u;
    t9 = U32(RM(t8)); t8 += 4u;
    T(9u);
    if (t9 == 0u) goto done;
    {
        const unsigned n = t9 < 4096u ? t9 : 4096u;
        const uint32_t *in = (const uint32_t *)(const void *)RM(t8);
        unsigned left;
        T(6u);
        if (n >= 3u) T(53u + (n / 3u - 1u) * (77u));
        for (unsigned g = n / 3u; g; --g, in += 6) {
            uint32_t *const out = (uint32_t *)(void *)SC(t7);
            uint16_t *const depth = (uint16_t *)(void *)SC(t6);
            if (g != n / 3u) { t3 = in[3]; t4 = in[4]; t5 = in[5]; }
            VERTEX(0, in); VERTEX(2, in + 2); VERTEX(4, in + 4);
            project3(gte);
            out[0] = d[12]; out[1] = d[13]; out[2] = d[14];
            t0 = d[17] >> 5; t1 = d[18] >> 5; t2 = d[19] >> 5;
            depth[0] = (uint16_t)t0; depth[1] = (uint16_t)t1; depth[2] = (uint16_t)t2;
            t6 += 6u; t7 += 12u; t8 += 24u;
        }
        left = n % 3u;
        t9 = left - 1u;
        if (left) {
            VERTEX(0, in);
            T(6u);
            if (left == 2u) {                                   /* le troisieme sommet est celui d'avant : son resultat est ignore */
                VERTEX(2, in + 2);
                project3(gte);
                U32(SC(t7)) = d[12]; U32(SC(t7 + 4u)) = d[13];
                t0 = d[17] >> 5; t1 = d[18] >> 5;
                U16(SC(t6)) = (uint16_t)t0; U16(SC(t6 + 2u)) = (uint16_t)t1;
                t8 += 16u; t7 += 8u; t6 += 4u;
                T(40u);
            } else {
                psx_gte_operation(0x4a180001u)(gte, 0x4a180001u);
                U32(SC(t7)) = d[14]; t0 = d[19] >> 5; U16(SC(t6)) = (uint16_t)t0;
                t8 += 8u; t7 += 4u; t6 += 2u;
                T(23u);
            }
        }
    }
    /* ajout (ou moyenne) avec des sommets des tables */
    t0 = U32(RM(U32(RM(a0)))); t1 = t0 << 1;
    t6 = s0 + t0; t7 = s1 + t1;
    v0 = 256u;
    t9 = U32(RM(t8)); t8 += 4u; v1 = 0u;
    T(26u);
    for (; t9; --t9) {
        uint8_t *z, *xy;
        if (!v1) { v1 = U32(RM(t8)); t8 += 4u; T(6u); }
        t0 = v1 & 0xffu; t4 = v1 & 0x100u;
        t1 = (t0 << 1) + s3; t0 += s2;
        z = RM(t0); xy = RM(t1);
        t2 = (uint32_t)(int32_t)S16(SC(t6)); t3 = U32(SC(t7));
        halved = t4 != 0u;
        if (t4) { t2 = (uint32_t)((int32_t)t2 >> 1); t3 = half(t3); T(26u); } else T(21u);
        t4 = (uint32_t)(int32_t)S16(z); t5 = U32(xy);
        t2 += t4; t3 += t5;
        U16(z) = (uint16_t)t2; U16(SC(t6)) = (uint16_t)t2; U32(xy) = t3; U32(SC(t7)) = t3;
        t6 += 2u; t7 += 4u; v1 >>= 9;
        T(18u);
        if (t9 == 1u && halved) T(2u);
    }
    for (v0 = 0u; v0 < 2u; ++v0) {
        t9 = U32(RM(t8)); t8 += 4u; v1 = 0u;
        T(10u);
        for (; t9; --t9) {
            if (!v1) { v1 = U32(RM(t8)); t8 += 4u; T(6u); }
            t0 = v1 & 0xffu; t4 = v1 & 0x100u;
            t2 = (uint32_t)(int32_t)S16(SC(t6)); t3 = U32(SC(t7));
            if (!v0) { t1 = U32(RM(t0 * 2u + s3)); t0 = (uint32_t)(int32_t)S16(RM(t0 + s2)); T(9u); }
            else { t1 = U32(SC(t0 * 2u + s1)); t0 = (uint32_t)(int32_t)S16(SC(t0 + s0)); T(8u); }
            if (t4) { t4 = 0xffff7fffu; t2 = (uint32_t)((int32_t)t2 >> 1); t3 = half(t3); T(5u); }
            t0 += t2; t1 += t3;
            U16(SC(t6)) = (uint16_t)t0; U32(SC(t7)) = t1;
            t6 += 2u; t7 += 4u; v1 >>= 9;
            T(29u);
        }
    }
    T(2u);
    /* rangement dans les tables ou ailleurs dans la memoire rapide */
    for (v0 = 0u; v0 < 2u; ++v0) {
        t9 = U32(RM(t8)); t8 += 4u; v1 = 0u;
        T(10u);
        for (; t9; --t9) {
            if (!v1) { v1 = U32(RM(t8)); t8 += 4u; T(6u); }
            t0 = v1 & 0xffu; t4 = v1 & 0x100u;
            t1 = t0 << 1;
            t2 = (uint32_t)(int32_t)S16(SC(t6)); t3 = U32(SC(t7));
            if (t4) { t4 = 0xffff7fffu; t2 = (uint32_t)((int32_t)t2 >> 1); t3 = half(t3); U16(SC(t6)) = (uint16_t)t2; U32(SC(t7)) = t3; T(7u); }
            if (!v0) { t0 += s2; t1 += s3; U16(RM(t0)) = (uint16_t)t2; U32(RM(t1)) = t3; T(9u); }
            else { t0 += s0; t1 += s1; U16(SC(t0)) = (uint16_t)t2; U32(SC(t1)) = t3; T(8u); }
            t6 += 2u; t7 += 4u; v1 >>= 9;
            T(17u);
        }
    }
    t9 = U32(RM(t8)); t8 += 4u; v1 = 0u;
    T(10u);
    for (; t9; --t9) {
        if (!v1) { v1 = U32(RM(t8)); t8 += 4u; T(6u); }
        t4 = (v1 & 3u) - 1u;
        if (t4) {
            t4 = 0xffff7fffu;
            t2 = (uint32_t)(S16(SC(t6)) >> 1); t3 = half(U32(SC(t7)));
            U16(SC(t6)) = (uint16_t)t2; U32(SC(t7)) = t3;
            T(17u);
        }
        t6 += 2u; t7 += 4u; v1 >>= 2;
        T(10u);
    }
    if (a3) {                                               /* couleurs, meme organisation */
        const uint32_t ncct = 0x4b18043fu, nccs = 0x4b08041bu;
        s0 = 0x1f800290u; s2 = 0x8009d550u;
        t8 = U32(RM(a0 + 8u)) + 4u;
        t7 = s0 + 4u;
        T(13u);
        for (v0 = 0u; v0 < 2u; ++v0) {
            t9 = U32(RM(t8)); t8 += 4u;
            T(10u);
            if (!t9) continue;
            v1 = 0u; T(1u);
            for (; t9; --t9) {
                if (!v1) { v1 = U32(RM(t8)); t8 += 4u; T(6u); }
                t0 = ((v1 & 0xffu) << 1);
                if (!v0) { t0 += s0; t1 = U32(SC(t0)); T(3u); } else { t0 += s2; t1 = U32(RM(t0)); T(1u); }
                U32(SC(t7)) = t1; t7 += 4u; v1 >>= 8;
                T(15u);
            }
        }
        {
            const unsigned n = U32(RM(t8)) < 4096u ? U32(RM(t8)) : 4096u;
            const uint32_t *in = (const uint32_t *)(const void *)RM(t8 + 4u);
            unsigned left;
            t8 += 4u;
            t6 = U32(RM(0x800ade1cu));
            T(18u);
            if (n >= 3u) T(61u + (n / 3u - 1u) * (83u));
            for (unsigned g = n / 3u; g; --g, in += 6) {
                uint32_t *const out = (uint32_t *)(void *)SC(t7);
                if (g != n / 3u) { t0 = in[0]; t1 = in[1]; t2 = in[2]; t3 = in[3]; t4 = in[4]; t5 = in[5]; }
                VERTEX(0, in); VERTEX(2, in + 2); VERTEX(4, in + 4);
                d[6] = t6;
                light3(gte, ncct);
                out[0] = d[20]; out[1] = d[21]; out[2] = d[22];
                t7 += 12u; t8 += 24u;
            }
            left = n % 3u;
            t9 = left - 1u;
            if (left) {
                VERTEX(0, in); d[6] = t6;
                light1(gte, nccs);
                T(7u);
                if (left == 2u) {
                    t0 = in[2]; t1 = in[3];
                    VERTEX(0, in + 2); d[6] = t6;
                    t2 = d[22];
                    light1(gte, nccs);
                    U32(SC(t7)) = t2; U32(SC(t7 + 4u)) = d[22];
                    t8 += 16u; t7 += 8u;
                    T(53u);
                } else { U32(SC(t7)) = d[22]; t8 += 8u; t7 += 4u; T(20u); }
            }
        }
        t7 = U32(RM(U32(RM(a0 + 8u)))) + s0;
        T(14u);
        for (v0 = 0u; v0 < 2u; ++v0) {
            t9 = U32(RM(t8)); t8 += 4u;
            T(10u);
            if (!t9) continue;
            v1 = 0u; T(1u);
            for (; t9; --t9) {
                if (!v1) { v1 = U32(RM(t8)); t8 += 4u; T(6u); }
                t0 = (v1 & 0xffu) << 1; v1 >>= 8;
                t1 = U32(SC(t7));
                if (!v0) { t0 += s2; U32(RM(t0)) = t1; T(3u); } else { t0 += s0; U32(SC(t0)) = t1; T(1u); }
                t7 += 4u;
                T(15u);
            }
        }
    }

    /* polygones : quatre listes, triangles puis quadrilateres, une couleur puis une par sommet */
    s1 = 0x1f8001b8u; s2 = PSX_SCRATCH_BASE;
    t8 = 0x01000000u;                                           /* bit 24 : visible des deux cotes */
    a0 = U32(RM(a0 + 12u));
    {
        const uint32_t *in = (const uint32_t *)(const void *)RM(a0), *const from = in;
        uint32_t *out = (uint32_t *)(void *)RM(a1);
        const uint32_t out_ps1 = a1 - (uint32_t)((uint8_t *)out - ram);
        const uint8_t *const xy = scratch, *const zz = SC(s1), *const col = SC(s0);
        uint8_t *const order = RM(a2);
#define HERE ((uint32_t)((uint8_t *)out - ram) + out_ps1)
#define XY(o) (*(const uint32_t *)(const void *)(xy + (o)))
#define ZZ(o) (*(const uint16_t *)(const void *)(zz + (o)))
#define COL(o) (*(const uint32_t *)(const void *)(scratch + (((uint32_t)(col - scratch) + (o)) & 0x3ffu)))
        t9 = *in++; T(19u);
        if (t9) {
            v1 = 0x07000000u; v0 = 0x24000000u; clipped = true; T(2u);
            for (; t9; --t9, in += 2, out += 8) {
                t3 = in[0];
                t0 = t3 & 0x1fcu; t1 = (t3 >> 7) & 0x1fcu; t2 = (t3 >> 14) & 0x1fcu;
                p0 = XY(t0); p1 = XY(t1); p2 = XY(t2);
                mac = area(p0, p1, p2);
                t4 = (uint32_t)ZZ(t0 >> 1) + ZZ(t2 >> 1); t5 = ZZ(t2 >> 1);
                T(51u);
                t0 = (uint32_t)mac;
                t2 = t3 & t8; t3 = (uint32_t)((int32_t)t3 >> 25);
                t1 = HERE & 0xffffffu;
                if (t2) { if (mac <= 0) { t3 = 0u - t3; T(5u); } else T(3u); }
                else { T(3u); if (mac <= 0) { t4 -= t3; T(1u); continue; } }
                t4 = (((t4 - t3) << 1) & 0xffcu) + a2;
                T(18u);
                {
                    uint32_t *const link = (uint32_t *)(void *)(order + (t4 - a2));
                    t0 = *link;
                    if (a3) { t5 = COL(in[1]) | v0; out[1] = t5; T(15u); }
                    t0 = (t0 & 0xffffffu) | v1;
                    out[2] = p0; out[4] = p1; out[6] = p2; out[0] = t0; *link = t1;
                }
            }
        }
        t9 = *in++; T(8u);
        if (t9) {
            v1 = 0x09000000u; v0 = 0x2c000000u; clipped = true; T(2u);
            for (; t9; --t9, in += 2, out += 10) {
                uint32_t o0, o3;
                t0 = in[0];
                o0 = t0 & 0x1fcu; o3 = t0 >> 23; t1 = (t0 >> 7) & 0x1fcu; t2 = t0 >> 14;
                p0 = XY(o0); p1 = XY(t1); p2 = XY(o3 & ~3u);
                mac = area(p0, p1, p2);
                t3 = in[1];
                t4 = ZZ(o0 >> 1); t5 = ZZ((o3 >> 1) & ~1u);
                T(50u);
                t0 = (uint32_t)mac;
                t1 = (uint32_t)((int32_t)t3 >> 25);
                if (t3 & t8) T(7u);      /* MFC2 dans la case de delai : la branche lit encore l'ancien t0, jamais negatif */
                else { T(7u); if (mac <= 0) continue; }
                t4 = (((t4 - t1 + t5) << 1) & 0xffcu) + a2;
                t1 = HERE & 0xffffffu;
                t2 = XY(t2 & 0x1fcu);
                T(28u);
                {
                    uint32_t *const link = (uint32_t *)(void *)(order + (t4 - a2));
                    t0 = *link;
                    if (a3) { t3 = COL(t3 & 0x1fcu) + v0; out[1] = t3; T(10u); }
                    t0 = (t0 & 0xffffffu) | v1;
                    out[2] = p0; out[4] = p1; out[6] = t2; out[8] = p2; out[0] = t0; *link = t1;
                }
            }
        }
        t9 = *in++; T(8u);
        if (t9) {
            v1 = 0x09000000u; v0 = 0x34000000u; clipped = true; T(2u);
            for (; t9; --t9, in += 2, out += 10) {
                t3 = in[0];
                t0 = t3 & 0x1fcu; t1 = (t3 >> 7) & 0x1fcu; t2 = (t3 >> 14) & 0x1fcu;
                p0 = XY(t0); p1 = XY(t1); p2 = XY(t2);
                mac = area(p0, p1, p2);
                t4 = (uint32_t)ZZ(t0 >> 1) + ZZ(t2 >> 1);
                t0 += PSX_SCRATCH_BASE; t1 += PSX_SCRATCH_BASE;
                T(51u);
                t2 = t3 & t8; t3 = (uint32_t)((int32_t)t3 >> 25);
                t5 = HERE & 0xffffffu;
                if (t2) { if (mac <= 0) { t3 = 0u - t3; T(5u); } else T(3u); }
                else { T(3u); if (mac <= 0) { t4 -= t3; t2 = (uint32_t)mac; T(1u); continue; } }
                t2 = (uint32_t)mac;
                t4 = (((t4 - t3) << 1) & 0xffcu) + a2;
                T(18u);
                {
                    uint32_t *const link = (uint32_t *)(void *)(order + (t4 - a2));
                    t3 = *link;
                    if (a3) {
                        t0 = in[1];
                        t1 = COL((t0 >> 7) & 0x1fcu); t2 = COL(t0 >> 16); t0 = COL(t0 & 0x1fcu) + v0;
                        out[1] = t0; out[4] = t1; out[7] = t2;
                        T(32u);
                    }
                    t3 = (t3 & 0xffffffu) | v1;
                    out[2] = p0; out[5] = p1; out[8] = p2; out[0] = t3; *link = t5;
                }
            }
        }
        t9 = *in++; T(8u);
        if (t9) {
            v1 = 0x0c000000u; v0 = 0x3c000000u; clipped = true; T(2u);
            for (; t9; --t9, in += 3, out += 13) {
                uint32_t o0, o3;
                t0 = in[0];
                o0 = t0 & 0x1fcu; o3 = t0 >> 23; t1 = (t0 >> 7) & 0x1fcu; t2 = (t0 >> 14);
                p0 = XY(o0); p1 = XY(t1); p2 = XY(o3 & ~3u);
                mac = area(p0, p1, p2);
                t7 = in[1];
                T(45u);
                t0 = (uint32_t)mac; t1 += PSX_SCRATCH_BASE;
                t3 = (uint32_t)((int32_t)t7 >> 25);
                t4 = s1 + (o0 >> 1); t5 = s1 + (o3 >> 1);
                t2 &= 0x1fcu;
                if (t7 & t8) T(3u);
                else { T(3u); if (mac <= 0) continue; }
                t4 = ((((uint32_t)ZZ(o0 >> 1) + ZZ((o3 >> 1) & ~1u) - t3) << 1) & 0xffcu) + a2;
                t6 = XY(t2);
                T(38u);
                {
                    uint32_t *const link = (uint32_t *)(void *)(order + (t4 - a2));
                    t5 = *link;
                    if (a3) {
                        t1 = in[2];
                        t0 = COL(t7 & 0x1fcu) + v0; t2 = COL((t1 >> 7) & 0x1fcu); t3 = COL(t1 >> 16); t1 = COL(t1 & 0x1fcu);
                        out[1] = t0; out[4] = t1; out[7] = t2; out[10] = t3;
                        T(39u);
                    }
                    t1 = HERE & 0xffffffu;
                    t5 = (t5 & 0xffffffu) | v1;
                    out[2] = p0; out[5] = p1; out[8] = t6; out[11] = p2; out[0] = t5; *link = t1;
                }
            }
        }
        a0 += (uint32_t)((const uint8_t *)in - (const uint8_t *)from);
        a1 = HERE;
        *high = (uint32_t)((uint8_t *)out - ram);
    }
    if (clipped) { d[12] = p0; d[13] = p1; d[14] = p2; d[24] = (uint32_t)mac; gte->control[31] = 0u; }
done:
    r[2] = v0; r[3] = v1; r[4] = a0; r[5] = a1; r[8] = t0; r[9] = t1; r[10] = t2; r[11] = t3; r[12] = t4; r[13] = t5; r[14] = t6; r[15] = t7;
    r[24] = t8; r[25] = t9;
    T(23u);
    *pc = r[31];
    *cycles = time;
    return true;
}

/* Le code d'origine, y compris les fonctions que la routine appelle : tout doit avoir l'empreinte attendue. */
static const struct { PsxNativeSpan span[PSX_NATIVE_SPANS]; uint32_t hash, first; bool (*run)(PsxMachine *, uint32_t *, uint32_t *, uint32_t *, uint32_t *); } routines[] = {
    { { { 0x80036cacu, 0x80037814u } }, 0x9520abdcu, 0x27bdfff0u, tekken_mesh },                                                      /* Tekken 3 (SLUS-00402) */
    { { { 0x8003e3dcu, 0x8003e4ecu }, { 0x8003dd14u, 0x8003ded8u }, { 0x8003ebc4u, 0x8003ed14u }, { 0x80041b80u, 0x80041d14u } },
      0xf739b5cfu, 0x000825c0u, psx_native_crash2_strip },                                                                           /* Crash Bandicoot 2 (SCUS-94154) */
    { { { 0x8004204cu, 0x8004299cu }, { 0x800429d0u, 0x80042c70u } }, 0x6cbf964cu, 0x8e9f0280u, psx_native_crash2_scenery },
    { { { 0x80045060u, 0x800451b0u } }, 0x3451882fu, 0x0016ce00u, psx_native_crash2_rain },
};

bool psx_native_find(const PsxMachine *m, uint32_t pc, PsxNative *found)
{
    if (pc & 3u) return false;
    for (unsigned k = 0u; k < sizeof routines / sizeof routines[0]; ++k) {
        const PsxNativeSpan *const span = routines[k].span;
        uint32_t h = 2166136261u;
        if (pc != span[0].from || *(const uint32_t *)(const void *)(m->memory.ram + (pc & (PSX_RAM_SIZE - 1u))) != routines[k].first) continue;
        for (unsigned n = 0u; n < PSX_NATIVE_SPANS && span[n].from != 0u; ++n)
            for (uint32_t a = span[n].from; a < span[n].to; a += 4u) h = (h ^ *(const uint32_t *)(const void *)(m->memory.ram + (a & (PSX_RAM_SIZE - 1u)))) * 16777619u;
        if (h != routines[k].hash) continue;
        found->pc = pc; found->span = span; found->kind = k;
        return true;
    }
    return false;
}

bool psx_native_run(PsxMachine *m, const PsxNative *n, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high)
{
    if (m->gte.busy_cycles != 0u) psx_gte_advance_cycles(&m->gte, m->gte.busy_cycles);          /* commande lancee par l'interpreteur : la terminer */
    return routines[n->kind].run(m, pc, cycles, low, high);
}

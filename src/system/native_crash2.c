#include "dreampsx/native.h"
#include "dreampsx/gte.h"
#include "native_routines.h"

/* Crash Bandicoot 2 (SCUS-94154) : les boucles qui dessinent un niveau. Les noms sont ceux des registres du code d'origine ; T() compte la duree de
 * ses suites d'instructions, comme l'interpreteur. Une boucle rend la main au bout de SLICE cycles, a son propre debut : les interruptions passent. */
#ifndef SLICE
#define SLICE 4096u
#endif
#define T(n) (time += (n))
#define SC(o) (*(uint32_t *)(void *)(scratch + (o)))
#define RM(a) (ram + ((a) & (PSX_RAM_SIZE - 1u)))
#define L(a) (*(const uint32_t *)(const void *)RM(a))
#define H(a) (*(const uint16_t *)(const void *)RM(a))
#define SW(a, v) (*(uint32_t *)(void *)RM(a) = (v))
#define PTR(a) (((a) & 3u) == 0u && ((a) & 0x1fffffffu) < PSX_RAM_SIZE)
#define SX16(v) ((uint32_t)(int32_t)(int16_t)(v))
#define SRA(v, n) ((uint32_t)((int32_t)(v) >> ((n) & 31u)))

/* Surface signee du triangle, comme NCLIP. */
static inline uint32_t area(const uint32_t *d)
{
    const int32_t ax = (int16_t)d[12], ay = (int32_t)d[12] >> 16;
    return (uint32_t)(((int16_t)d[13] - ax) * (((int32_t)d[14] >> 16) - ay)) - (uint32_t)(((int16_t)d[14] - ax) * (((int32_t)d[13] >> 16) - ay));
}

/* ------------------------------------------------------------------------------------------------ personnages et objets
 * Bande de triangles compressee : sommets en differences a longueur variable (t3, t4 : reserve de bits), couleurs, animations de textures. */
bool psx_native_crash2_strip(PsxMachine *m, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high)
{
    uint32_t *const r = m->cpu.gpr;
    uint8_t *const ram = m->memory.ram;
    uint8_t *const scratch = m->memory.scratchpad;
    PsxGte *const gte = &m->gte;
    uint32_t *const d = gte->data;
    const PsxGteOperation rtps = psx_gte_operation(0x4a180001u), dpct = psx_gte_operation(0x4af8002au);
    const uint32_t v1 = r[3], s0 = r[16], s1 = r[17], s3 = r[19], s6 = r[22], s8 = r[30], t1 = r[9], t2 = r[10];
    uint32_t at = r[1], v0 = r[2], a0 = r[4], a1 = r[5], a2 = r[6], a3 = r[7], t0 = r[8], t3 = r[11], t4 = r[12], t5 = r[13], t6 = r[14], t7 = r[15];
    uint32_t t8 = r[24], t9 = r[25], s2 = r[18], s4 = r[20], s7 = r[23], gp = r[28], ra = r[31];
    uint32_t time = 0u, clip = 0u, mac = 0u;
    const bool strict = s3 == 0x80041b80u;                      /* cette variante ecarte aussi les triangles hors de l'ecran */
    if (v1 != PSX_SCRATCH_BASE || (s3 != 0x8003ebc4u && !strict) || !PTR(s0) || !PTR(s1) || !PTR(s2) || !PTR(s6) || !PTR(s7) || !PTR(s8)) return false;
    if (gp ? !PTR(gp) || !PTR(s4) : (s4 & 0x1fffffffu) >= PSX_RAM_SIZE) return false;
    *low = s7 & (PSX_RAM_SIZE - 1u);
    for (;;) {
        /* --- e3dc : texture du triangle */
        T(3u);
        a0 = t0 << 23; a2 = t0 & 0xffu;
        if (a0 != 0u) {
            T(2u);
            if ((int32_t)a0 <= 0) {
                do {
                    a0 = (a2 << 2) + s0;
                    a2 = L(a0);
                    a0 = SC(28u) >> ((a2 >> 26) & 31u);
                    a0 = (a0 + (a2 >> 19)) & ((a2 >> 12) & 0x7fu);
                    a1 = a2 << 20;
                    a2 = (a2 + a0) & 0x7ffu;
                    T(24u);
                } while ((int32_t)a1 < 0);
                time -= 1u;
            }
            a0 = a2 << 1; a2 = (a2 + a0) << 2;
            T(3u);
        }
        t8 = a2 + s1; SC(112u) = t8; ra = 0x8003e444u;
        T(3u);
        /* --- ebc4 ou 1b80 : visibilite, brouillard, polygone */
        v0 = d[17]; t8 = d[18]; t9 = d[19];
        T(5u);
        if ((int32_t)v0 <= 0) { v0 += t8; goto drawn; }
        v0 += t8; T(2u);
        if ((int32_t)t8 <= 0) { v0 += t9; goto drawn; }
        v0 += t9;
        mac = area(d); clip = 1u;
        if (!strict) {
            v0 >>= 5; T(10u);
            if ((int32_t)t9 <= 0) goto drawn;
            a3 = SC(236u); t8 = SC(240u); a1 = a3 & 0xffffu; v0 = t8 - v0;
            t9 = a3 ^ (t0 << 2); t8 = mac;
            T(17u);
            t9 ^= t8;
            if (t8 == 0u) goto drawn;
            t8 = t0 << 3; T(3u);
            if ((int32_t)t8 < 0) { T(2u); if ((int32_t)t9 <= 0) goto drawn; }
        } else {
            a3 = SC(236u); T(14u);
            if ((int32_t)t9 <= 0) goto drawn;
            t8 = SC(240u); v0 = t8 - (v0 >> 5);
            t9 = a3 ^ (t0 << 2); t8 = mac;
            T(12u);
            t9 ^= t8;
            if (t8 == 0u) goto drawn;
            t8 = t0 << 3; T(3u);
            if ((int32_t)t8 < 0) { T(1u); if ((int32_t)t9 <= 0) { SC(268u) = a2; T(1u); goto drawn; } }
            SC(268u) = a2; T(16u);
            t9 = d[12]; a0 = d[13]; a1 = d[14];
            a2 = t9 & a0 & a1;
            t9 -= 0x00d90200u; a0 -= 0x00d90200u; a1 -= 0x00d90200u;
            t8 = ~((t9 | a0) | a1) | a2;
            if ((int32_t)t8 < 0) { t8 <<= 16; goto drawn; }
            t8 <<= 16; a2 = SC(268u); T(6u);
            if ((int32_t)t8 < 0) goto drawn;
            a1 = a3 & 0xffffu; T(1u);
        }
        d[20] = t5; d[21] = t6; d[22] = t7; d[8] = SX16(a1);
        t9 = t0 << 7; a0 = SC(112u);
        T(11u);
        if ((int32_t)t9 >= 0) {
            T(2u);
            if (a1 != 0u) { dpct(gte, 0x4af8002au); clip = 2u; T(17u); }
        }
        T(7u);
        if ((int32_t)v0 < 0) { v0 = 0u; T(1u); } else v0 <<= 2;
        t8 = v0 - 8188u;
        v0 += s8;
        if ((int32_t)t8 > 0) { v0 = s8 + 8188u; T(1u); }
        {
            uint32_t *const out = (uint32_t *)(void *)RM(s7), *const link = (uint32_t *)(void *)RM(v0 + 24u);
            if (a2 == 0u) {
                t8 = 0x30000000u | d[20]; t9 = 0x06000000u; a0 = 28u;
                out[1] = t8; out[2] = d[12]; out[3] = d[21]; out[4] = d[13]; out[5] = d[22]; out[6] = d[14];
                T(11u);
            } else {
                const uint32_t *const tex = (const uint32_t *)(const void *)RM(a0 - 12u);
                t8 = tex[0]; t9 = tex[1]; a0 = tex[2];
                out[2] = d[12]; out[3] = t8; out[5] = d[13]; out[6] = t9; out[8] = d[14]; out[9] = a0;
                T(26u);
                t8 = 0x34000000u;
                if ((t9 & 0x00600000u) != 0x00600000u) { t8 = 0x36000000u; T(1u); }
                t8 |= d[20]; t9 = 0x09000000u; a0 = 40u;
                out[1] = t8; out[4] = d[21]; out[7] = d[22];
                T(6u);
            }
            t8 = *link | t9;
            out[0] = t8;
            a1 = (s7 << 8) >> 8;
            *link = a1;
            s7 += a0;
            T(11u);
        }
    drawn:
        T(2u);
        /* --- e444 : commande suivante */
        for (;;) {
            t0 = L(s2); s2 += 4u;
            T(8u);
            if ((int32_t)t0 < 0) { t9 = t0 + 1u; *pc = 0x8003e38cu; goto leave; }
            t9 = t0 >> 16; a0 = t0 << 1;
            T(3u);
            if (t9 != 0u) break;
            t8 = (t0 >> 7) & 0x1fcu; T(4u);
            if (t0 & 1u) { t8 += PSX_SCRATCH_BASE; t6 = SC((t8 + 320u) & 0x3ffu); T(6u); } else { t8 += s6; t6 = L(t8); T(7u); }
            t9 = t0 << 30; t8 = t0 & 0x1fcu; T(3u);
            if (t0 & 2u) { t8 += PSX_SCRATCH_BASE; t7 = SC((t8 + 320u) & 0x3ffu); T(6u); } else { t8 += s6; t7 = L(t8); T(7u); }
            t5 = t6; T(2u);
        }
        T(2u);
        if ((int32_t)a0 < 0) { a0 = d[12]; a1 = d[17]; d[13] = a0; d[18] = a1; t6 = t5; T(5u); }
        t5 = t6; ra = 0x8003e4d0u;
        T(2u);
        /* --- dd14 : sommet deja vu, brut ou compresse */
        v0 = (t0 >> 13) & 0x7f8u;
        T(5u);
        t8 = t0 << 5;
        if ((int32_t)t8 < 0) {
            t9 = SC((v0 + 320u) & 0x3ffu); t8 = SC((v0 + 324u) & 0x3ffu);
            v0 += PSX_SCRATCH_BASE;
            T(11u);
        } else {
            v0 += PSX_SCRATCH_BASE;
            T(2u);
            if (gp == 0u) {
                const unsigned k = s4 & 3u;
                uint32_t w = L(s4 & ~3u);
                t8 = k ? (t8 & ~(0xffffffffu >> (k * 8u))) | (w >> (k * 8u)) : w;
                t9 = s4 & 2u;
                s4 += 3u;
                T(3u);
                if (t9 != 0u) {
                    const unsigned q = s4 & 3u;
                    w = L(s4 & ~3u);
                    t8 = q == 3u ? w : (t8 & (0x00ffffffu >> (q * 8u))) | (w << (24u - q * 8u));
                    T(2u);
                }
            } else {
                uint8_t *const last = scratch + 272u;
                at = L(gp); gp += 4u;
#define COMPONENT(shift, where, delta) do { \
                    t8 = (at >> (shift)) & 7u; t9 = t8 ^ 31u; t8 += 1u; a3 = t8 - 8u; t4 += t8; \
                    a0 = SRA(t3, t9); \
                    if ((int32_t)t4 > 0) { \
                        a0 = t3; t3 = L(s4); s4 += 4u; t8 -= t4; a0 = SRA(a0 | (t3 >> (t8 & 31u)), t9); t8 = t4; t4 -= 32u; \
                        T(13u); \
                    } \
                    t3 <<= t8 & 31u; \
                    if (a3 != 0u) { t9 = (delta); t8 = (uint32_t)(int32_t)(int8_t)last[where]; a0 += t9 + t8; } \
                    last[where] = (uint8_t)a0; \
                } while (0)
                T(16u);
                COMPONENT(6u, 0u, SRA(at, 25u) << 1);
                if (a3 != 0u) T(9u);
                T(11u);
                COMPONENT(3u, 2u, SRA(at << 7, 24u));
                if (a3 != 0u) T(9u);
                T(10u);
                COMPONENT(0u, 1u, SRA(at << 15, 24u));
                if (a3 != 0u) T(9u);
                T(6u);
#undef COMPONENT
                t8 = SC(272u);
            }
            at = SC(280u);
            t8 <<= 2;
            t9 = (t8 & t1) + at;
            at = SC(284u);
            t9 &= t2;
            t8 = ((t8 >> 8) & 0x3fcu) + at;
            SC((v0 + 320u) & 0x3ffu) = t9; SC((v0 + 324u) & 0x3ffu) = t8;
            T(19u);
        }
        a1 = t0 << 4;
        a0 = (t0 >> 7) & 0x1fcu;
        T(4u);
        if ((int32_t)a1 < 0) { a0 = SC((a0 + 320u) & 0x3ffu); T(7u); } else { a0 = L(a0 + s6); T(7u); }
        /* --- e4d0 : projection */
        d[0] = t9; d[1] = SX16(t8);
        t6 = t7; t7 = a0;
        rtps(gte, 0x4a180001u); clip = 0u;
        T(21u);
        if (time >= SLICE) { *pc = 0x8003e3dcu; break; }
    }
leave:
    if (clip != 0u) { d[24] = mac; if (clip == 1u) gte->control[31] = 0u; }
    r[1] = at; r[2] = v0; r[4] = a0; r[5] = a1; r[6] = a2; r[7] = a3; r[8] = t0; r[11] = t3; r[12] = t4; r[13] = t5; r[14] = t6; r[15] = t7;
    r[24] = t8; r[25] = t9; r[18] = s2; r[20] = s4; r[23] = s7; r[28] = gp; r[31] = ra;
    *high = (s7 & (PSX_RAM_SIZE - 1u)) + 52u;
    if (*high < *low) *high = *low;
    *cycles = time;
    return true;
}

/* ------------------------------------------------------------------------------------------------ decor
 * Liste de polygones (indices de 16 bits, lus a reculons depuis sp) d'un ou plusieurs morceaux de niveau : trois ou quatre sommets partages, une couleur par
 * sommet, texture animee ou non. La chaine de dessin est remplie au fur et a mesure. Registres temporaires non rendus : le code d'origine les recalcule tous. */

/* Ondulation (eau, vase...) d'un sommet : 429d0. */
static inline uint32_t wave(const uint8_t *ram, uint32_t *xy, uint32_t *z, uint32_t phase, uint32_t middle, uint32_t shrink)
{
    uint32_t time = 5u, t8 = SRA(*z + middle + *xy, 4u);
    const bool back = (t8 & 0x20u) != 0u;
    uint32_t q, first, second;
    t8 += phase;
    if (back) { t8 = 0u - t8; time += 1u; }
    q = (t8 & 31u) << 7;
    if (!(t8 & 0x10u)) { first = SX16(H(0x8005bcb0u - q + 2048u)); second = SX16(H(0x8005bcb0u + q)); }
    else { second = SX16(H(0x8005bcb0u - q + 4096u)); first = SX16(H(0x8005bcb0u + q - 2048u)); }
    first = SRA(first << 16, shrink); second = SRA(second << 16, shrink);
    if (!(t8 & 0x10u)) {
        if (!(t8 & 0x20u)) { *z += first; *xy += second; } else { *z -= first; *xy -= second; ++time; }
        return time + 26u;
    }
    if (!(t8 & 0x20u)) { *xy += second; *z -= first; } else { *xy -= second; *z += first; }
    return time + 26u;
}

bool psx_native_crash2_scenery(PsxMachine *m, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high)
{
    uint32_t *const r = m->cpu.gpr;
    uint8_t *const ram = m->memory.ram;
    uint8_t *const scratch = m->memory.scratchpad;
    PsxGte *const gte = &m->gte;
    uint32_t *const d = gte->data;
    const PsxGteOperation rtpt = psx_gte_operation(0x4a280030u), rtps = psx_gte_operation(0x4a180001u);
    const uint32_t s8 = r[30], end = SC(156u), s6 = 0xfff0fff0u, t2 = 0xfffeffffu, corner = SC(540u);
    const uint32_t mode3 = SC(168u), mode4 = SC(172u), tint3 = SC(100u), tint4 = SC(104u);
    const bool wave3 = mode3 == 0x80042ab8u, wave4 = mode4 == 0x80042b7cu, glow3 = tint3 == 0x80042b44u, glow4 = tint4 == 0x80042c2cu;
    uint32_t sp = r[29], s2 = r[18], s3 = r[19], s4 = r[20], s7 = r[23], gp = r[28], t1 = r[9], t3 = r[11], t4 = r[12];
    uint32_t checked = 0u, time = 0u;
    if (r[3] != PSX_SCRATCH_BASE || r[22] != s6 || r[10] != t2 || SC(472u) != s6 || SC(476u) != t2) return false;
    if ((!wave3 && mode3 != 0x80042420u) || (!wave4 && mode4 != 0x80042698u) || (!glow3 && tint3 != 0x80042548u) || (!glow4 && tint4 != 0x80042818u)) return false;
    if (!PTR(sp & ~2u) || (sp & 1u) || !PTR(s2) || !PTR(s7) || !PTR(s8) || !PTR(t4) || (t3 & ~0x1800u)) return false;
    *low = s7 & (PSX_RAM_SIZE - 1u);
    for (;;) {
        const uint32_t set = s4 - PSX_SCRATCH_BASE;
        uint32_t at, a0 = 0u, a1 = 0u, a2, a3, v0, t0, t5, t6, t7, t8, t9, ra, s0, s1, s5, h0, h1, h2, h3 = 0u, i0, i1, i2;
        bool quad = false, turned = false;
        if (set > 0xe0u) break;
        ra = SC(set + 640u); t8 = SC(set + 644u); t9 = SC(set + 656u); s1 = SC(set + 668u); s0 = SC(set + 664u);
        if (checked != s4) { if (!PTR(t9) || !PTR(s0) || !PTR(s1) || !PTR(SC(set + 660u))) break; checked = s4; }
        T(26u);
        /* sommets : 421a4 (deux facons de les ranger), 422b4 */
        s5 = (s3 << 4) | (gp & 15u);
        if (t3 == 0u) { i0 = s3 >> 18; i1 = s3 >> 6; i2 = gp >> 2; T(90u); SC(388u) = 0u; }
        else if (t3 & 0x800u) {
            i0 = s3 >> 18; i1 = s3 >> 6; i2 = gp >> 18; T(73u);
            quad = t3 == 0x1800u;
            if (!quad) { T(25u); SC(388u) = 0u; }
        } else { i0 = s3 >> 6; i1 = gp >> 18; i2 = gp >> 6; turned = true; T(92u); SC(388u) = s6; }
#define XY(w) ((((w) & s6) + ra) & t2)
#define Z(h) (((h) & 0xfff0u) + t8)
#define COLOR(h, w) ((((h) & 15u) << 2 | (((w) >> 6) & 0xc00u) | (((w) & 15u) << 6)) + s2)
        i0 &= 0x3ffcu; i1 &= 0x3ffcu; i2 &= 0x3ffcu;
        at = L(t9 - i0 - 4u); h0 = H(t9 + (i0 >> 1));
        a3 = L(t9 - i1 - 4u); h1 = H(t9 + (i1 >> 1));
        t0 = L(t9 - i2 - 4u); h2 = H(t9 + (i2 >> 1));
        d[0] = XY(at); d[1] = SX16(Z(h0)); d[2] = XY(a3); d[3] = SX16(Z(h1)); d[4] = XY(t0); d[5] = SX16(Z(h2));
        v0 = d[4]; a2 = Z(h2);
        if (quad) {
            const uint32_t i3 = (gp >> 6) & 0x3ffcu;
            a0 = L(t9 - i3 - 4u); h3 = H(t9 + (i3 >> 1));
            v0 = XY(a0); a2 = Z(h3);
            T(40u);
        }
        t5 = COLOR(h0, at);
        t3 = H(sp);
        if (quad ? wave4 : wave3) {
            const uint32_t phase = SRA(SC(28u), SC(240u)), shrink = SC(96u), middle = SC(204u);
            uint32_t x, z;
            SC(120u) = t3;
            T(27u);
            if (at & 0x40000u) { x = d[0]; z = d[1]; T(6u + wave(ram, &x, &z, phase, middle, shrink)); d[0] = x; d[1] = SX16(z); }
            if (a3 & 0x40000u) { x = d[2]; z = d[3]; T(6u + wave(ram, &x, &z, phase, middle, shrink)); d[2] = x; d[3] = SX16(z); }
            T(3u);
            if (!quad) {
                if (t0 & 0x40000u) { x = v0; z = a2; T(5u + wave(ram, &x, &z, phase, middle, shrink)); d[4] = x; d[5] = SX16(z); }
            } else {
                if (t0 & 0x40000u) { x = d[4]; z = d[5]; T(6u + wave(ram, &x, &z, phase, middle, shrink)); d[4] = x; d[5] = SX16(z); }
                T(3u);
                if (a0 & 0x40000u) { T(5u + wave(ram, &v0, &a2, phase, middle, shrink)); }
            }
            T(16u);
        } else if (quad) { SC(436u) = d[0]; SC(440u) = d[1]; T(2u); }
        rtpt(gte, 0x4a280030u);
        T(34u);
        t5 = L(t5);
        t6 = COLOR(h1, a3); t7 = COLOR(h2, t0);
        /* polygone suivant */
        s4 = PSX_SCRATCH_BASE + ((t3 & 0xe000u) >> 8);
        t9 = t3 & 0x7ffu;
        t3 &= 0x1800u;
        if (t3 != 0u) { const uint32_t p = SC(((s4 + 652u) & 0x3ffu)) + t9 * 8u; s3 = L(p); gp = L(p + 4u); T(22u); }
        else { const uint32_t p = SC(((s4 + 648u) & 0x3ffu)); gp = H(p + t9 * 2u); s3 = L(p - t9 * 4u - 4u); T(23u); }
        T(5u);
        if (!quad) {
            const uint32_t p0 = d[12], p1 = d[13], p2 = d[14];
            t8 = ~(((p0 - corner) | (p1 - corner)) | (p2 - corner)) | (p0 & p1 & p2);
            T(18u);
            if ((int32_t)t8 < 0) goto hidden;
            T(2u);
            if (t8 & 0x8000u) goto hidden;
            t6 = L(t6); t7 = L(t7);
            v0 = (d[17] + d[18] + d[19]);
            ra = v0 >> 5; v0 = 1904u - ra;
            T(35u);
        } else {
            const uint32_t p0 = d[12], p1 = d[13], p2 = d[14];
            uint32_t p3;
            SC(376u) = p0; SC(380u) = d[17];
            d[0] = v0; d[1] = SX16(a2);
            SW(s7 + 8u, p0);
            rtps(gte, 0x4a180001u);
            p3 = d[14];
            t8 = ~(((p0 - corner) | (p1 - corner) | (p2 - corner)) | (p3 - corner)) | (p0 & p1 & p2 & p3);
            T(52u);
            if ((int32_t)t8 < 0) goto hidden;
            T(2u);
            if (t8 & 0x8000u) goto hidden;
            t6 = L(t6); t7 = L(t7); a1 = L(COLOR(h3, a0));
            v0 = (d[17] + d[18] + d[19]);
            ra = v0 >> 5; v0 = 1904u - ra;
            T(39u);
        }
        if ((int32_t)v0 < 0) { v0 = 0u; T(1u); } else v0 <<= 2;
        v0 += s8;
        s2 = SC(((s4 + 660u) & 0x3ffu));
        /* couleur imposee a certains sommets : 42b44 */
        if (quad ? glow4 : glow3) {
            const uint32_t glow = SC(424u);
            T(8u);
            if (glow != 0u) {
                T(2u); if (at & 0x80000u) { t5 = glow; T(1u); }
                T(2u); if (a3 & 0x80000u) { t6 = glow; T(1u); }
                T(2u);
                if (!quad) { if (t0 & 0x80000u) { t7 = glow; T(2u); } }
                else {
                    if (t0 & 0x80000u) { t7 = glow; T(1u); }
                    T(2u);
                    if (a0 & 0x80000u) { a1 = glow; T(2u); }
                }
            }
        }
        {
            uint32_t *const out = (uint32_t *)(void *)RM(s7);
            t8 = s5 << 20;
            s5 &= 0x7ffu;
            T(quad ? 7u : 3u);
            if (t8 == 0u) {
                if (!quad) {
                    out[1] = t5 | 0x30000000u; out[2] = d[12]; out[3] = t6; out[4] = d[13]; out[5] = t7; out[6] = d[14];
                    a0 = 28u; t9 = 0x06000000u; T(16u);
                } else {
                    out[1] = t5 | 0x38000000u; out[3] = t6; out[4] = d[12]; out[5] = t7; out[6] = d[13]; out[7] = a1; out[8] = d[14];
                    a0 = 36u; t9 = 0x08000000u; T(12u);
                }
            } else {
                const uint32_t *tex;
                T(quad ? 7u : 6u);
                if ((int32_t)t8 > 0) T(4u);
                else {
                    const uint32_t blur = scratch[((ra >> 6) + 208u) & 0x3ffu];
                    bool sized = true;
                    s5 = L(s0 + s5 * 4u);
                    T(15u);
                    if ((int32_t)s5 >= 0) {
                        t8 = ((SC(28u) >> ((s5 >> 26) & 31u)) + (s5 >> 19)) & ((s5 >> 12) & 0x7fu);
                        sized = (s5 & 0x800u) != 0u;
                        s5 = (s5 + t8) & 0x7ffu;
                        T(16u);
                        if (sized) { s5 = L(s0 + s5 * 4u); T(8u); }
                    }
                    if (sized) { s5 = (s5 & 0x7ffu) + ((s5 >> (blur & 31u)) & 3u); T(4u); }
                    T(3u);
                }
                tex = (const uint32_t *)(const void *)RM(s5 * 12u + s1 - 12u);
                t8 = tex[0]; a0 = tex[1]; ra = tex[2];
                if (!quad) {
                    T(22u);
                    if (turned) {
                        t8 = (t8 & 0xffff0000u) | (a0 & 0xffffu); a0 = (a0 & 0xffff0000u) | (ra & 0xffffu); ra >>= 16;
                        T(9u);
                    }
                    T(17u);
                    out[2] = d[12]; out[3] = t8; out[4] = t6; out[5] = d[13]; out[6] = a0; out[7] = t7; out[8] = d[14]; out[9] = ra;
                    t8 = 0x34000000u; t9 = 0x09000000u;
                    if ((a0 & 0x00600000u) != 0x00600000u) { t8 = 0x36000000u; T(1u); }
                    out[1] = t5 | t8;
                    a0 = 40u;
                } else {
                    T(35u);
                    out[3] = t8; out[4] = t6; out[5] = d[12]; out[6] = a0; out[7] = t7; out[8] = d[13]; out[9] = ra; out[10] = a1; out[11] = d[14]; out[12] = ra >> 16;
                    t8 = 0x3c000000u; t9 = 0x0c000000u;
                    if ((a0 & 0x00600000u) != 0x00600000u) { t8 = 0x3e000000u; T(1u); }
                    out[1] = t5 | t8;
                    a0 = 52u;
                }
            }
            /* 42948 : la chaine est prolongee jusqu'a la profondeur voulue, puis le polygone y entre */
            T(3u);
            if ((int32_t)(v0 - t4) < 0) {
                t1 = (t4 << 8) >> 8; t4 -= 4u;
                T(4u);
                while (v0 != t4) { SW(t4, t1); t4 -= 4u; t1 -= 4u; T(4u); }
            }
            out[0] = t1 | t9;
            t1 = (s7 << 8) >> 8;
            SW(t4, t1);
            s7 += a0;
            T(12u);
        }
        t8 = sp; sp -= 2u;
        if (t8 == end) { T(2u); *pc = 0x800423a0u; goto leave; }
        if (time >= SLICE) break;
        continue;
    hidden:
        s2 = SC(((s4 + 660u) & 0x3ffu));
        T(12u);
        t8 = sp; sp -= 2u;
        if (t8 == end) { *pc = 0x800423a0u; goto leave; }
        if (time >= SLICE) break;
    }
    if (time == 0u) return false;
    *pc = 0x8004204cu;
leave:
    r[29] = sp; r[18] = s2; r[19] = s3; r[20] = s4; r[23] = s7; r[28] = gp; r[9] = t1; r[11] = t3; r[12] = t4;
    *high = (s7 & (PSX_RAM_SIZE - 1u)) + 52u;
    if (*high < *low) *high = *low;
    *cycles = time;
    return true;
}

/* ------------------------------------------------------------------------------------------------ pluie, etoiles
 * sp traits, places au hasard (generateur at, s6) dans un volume qui se repete autour de la camera. */
bool psx_native_crash2_rain(PsxMachine *m, uint32_t *pc, uint32_t *cycles, uint32_t *low, uint32_t *high)
{
    uint32_t *const r = m->cpu.gpr;
    uint8_t *const ram = m->memory.ram;
    PsxGte *const gte = &m->gte;
    uint32_t *const d = gte->data;
    const PsxGteOperation rtpt = psx_gte_operation(0x4a280030u);
    const uint32_t t0 = r[8], t1 = r[9], t2 = r[10], t3 = r[11], t4 = r[12], t5 = r[13], t7 = r[15], s0 = r[16], s1 = r[17], s2 = r[18], s3 = r[19], s4 = r[20];
    uint32_t at = r[1], v0 = r[2], a0 = r[4], a1 = r[5], a2 = r[6], a3 = r[7], t8 = r[24], t9 = r[25], s6 = r[22], s7 = r[23], sp = r[29], time = 0u;
    if (!PTR(s4) || !PTR(s7)) return false;
    *low = s7 & (PSX_RAM_SIZE - 1u);
#define NEXT(out) do { t9 = s6 << 24; s6 >>= 8; (out) = at + s6; at = (at >> 8) | t9; t9 = at >> 8; (out) = ((out) + t9) << 24; s6 |= (out); } while (0)
    for (;;) {
        NEXT(a3); NEXT(v0); NEXT(t8);
        a3 >>= 19; v0 >>= 4; a3 |= v0;
        a2 = (a3 + t0) & s2; a3 = (a3 + t2) & s2;
        t9 = a2 - a3; a2 -= s3;
        T(37u);
        if (t9 == t7) {
            a3 = (a3 - s3) & s1; a2 &= s1;
            d[0] = a2; d[2] = a3;
            t8 >>= 18;
            a0 = (t8 + t1) & 0x1fffu; a1 = (t8 + t3) & 0x1fffu;
            t8 = a0 - a1; a0 -= 7168u;
            T(13u);
            if (t8 == s0) {
                uint32_t *const out = (uint32_t *)(void *)RM(s7);
                a1 -= 7168u;
                d[1] = SX16(a0); d[3] = SX16(a1);
                a2 = (s7 << 8) >> 8;
                rtpt(gte, 0x4a280030u);
                out[1] = t4; out[0] = L(s4 + 24u) | 0x04000000u;
                a3 = 0x00d90200u;
                (void)psx_gte_read_control(gte, 31u, &t8);
                t9 = d[12]; a0 = d[13]; a1 = t9 & a0;
                t8 <<= 13;
                T(45u);
                if ((int32_t)t8 >= 0) {
                    t9 -= a3; a0 -= a3;
                    t8 = ~(t9 | a0) | a1;
                    T(6u);
                    a1 = t8; t8 <<= 16;
                    if ((int32_t)a1 >= 0) {
                        T(2u);
                        if ((int32_t)t8 >= 0) {
                            out[2] = d[12]; out[3] = t5; out[4] = d[13];
                            SW(s4 + 24u, a2);
                            s7 += 20u;
                            T(5u);
                        }
                    }
                    a1 = d[12] & d[13];
                }
            }
        }
        T(2u);
        --sp;
        if ((int32_t)(sp + 1u) < 0) { *pc = 0x800451b0u; break; }
        if (time >= SLICE) { *pc = 0x80045060u; break; }
    }
#undef NEXT
    r[1] = at; r[2] = v0; r[4] = a0; r[5] = a1; r[6] = a2; r[7] = a3; r[24] = t8; r[25] = t9; r[22] = s6; r[23] = s7; r[29] = sp;
    *high = (s7 & (PSX_RAM_SIZE - 1u)) + 20u;
    if (*high < *low) *high = *low;
    *cycles = time;
    return true;
}

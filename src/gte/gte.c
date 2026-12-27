#include "dreampsx/gte.h"

#include <stddef.h>
#include <string.h>

static uint32_t sign_extend_16(uint32_t value)
{
    uint32_t low = value & 0xffffu;
    return (low & 0x8000u) ? (low | 0xffff0000u) : low;
}

static uint32_t leading_sign_bits(uint32_t value)
{
    uint32_t count = 0u;
    bool sign = (value & 0x80000000u) != 0u;
    for (uint32_t bit = 0x80000000u; bit != 0u; bit >>= 1u) {
        if (((value & bit) != 0u) != sign) break;
        ++count;
    }
    return count;
}

static uint32_t clamp_irgb_channel(uint32_t value)
{
    const int32_t channel = (int32_t)value >> 7;            /* IR est signe : une valeur negative donne 0 */
    return channel < 0 ? 0u : channel > 31 ? 31u : (uint32_t)channel;
}

void psx_gte_reset(PsxGte *gte)
{
    if (!gte) return;
    memset(gte, 0, sizeof(*gte));
}

bool psx_gte_read_data(const PsxGte *gte, uint8_t index, uint32_t *value)
{
    uint32_t result;
    if (!gte || !value || index >= PSX_GTE_REGISTER_COUNT) return false;

    switch (index) {
    case 1u:
    case 3u:
    case 5u:
    case 8u:
    case 9u:
    case 10u:
    case 11u:
        result = sign_extend_16(gte->data[index]);
        break;
    case 7u:
    case 16u:
    case 17u:
    case 18u:
    case 19u:
        result = gte->data[index] & 0xffffu;
        break;
    case 15u:
        result = gte->data[14u];
        break;
    case 28u:
    case 29u: {
        uint32_t r = clamp_irgb_channel(gte->data[9u]);
        uint32_t g = clamp_irgb_channel(gte->data[10u]);
        uint32_t b = clamp_irgb_channel(gte->data[11u]);
        result = r | (g << 5u) | (b << 10u);
        break;
    }
    case 31u:
        result = gte->data[31u];
        break;
    default:
        result = gte->data[index];
        break;
    }

    *value = result;
    return true;
}

bool psx_gte_write_data(PsxGte *gte, uint8_t index, uint32_t value)
{
    if (!gte || index >= PSX_GTE_REGISTER_COUNT) return false;

    switch (index) {
    case 1u:
    case 3u:
    case 5u:
    case 8u:
    case 9u:
    case 10u:
    case 11u:
        gte->data[index] = sign_extend_16(value);
        break;
    case 7u:
    case 16u:
    case 17u:
    case 18u:
    case 19u:
        gte->data[index] = value & 0xffffu;
        break;
    case 15u:
        gte->data[12u] = gte->data[13u];
        gte->data[13u] = gte->data[14u];
        gte->data[14u] = value;
        break;
    case 28u:
        gte->data[9u] = ((value & 0x001fu) << 7u);
        gte->data[10u] = (((value >> 5u) & 0x001fu) << 7u);
        gte->data[11u] = (((value >> 10u) & 0x001fu) << 7u);
        gte->data[28u] = value & 0x7fffu;
        break;
    case 29u:
        /* ORGB is a read-only view of the packed IR channels. */
        break;
    case 30u:
        gte->data[30u] = value;
        gte->data[31u] = leading_sign_bits(value);
        break;
    case 31u:
        /* LZCR is read-only; it is computed from LZCS. */
        break;
    default:
        gte->data[index] = value;
        break;
    }
    return true;
}

bool psx_gte_read_control(const PsxGte *gte, uint8_t index, uint32_t *value)
{
    if (!gte || !value || index >= PSX_GTE_REGISTER_COUNT) return false;

    switch (index) {
    case 26u: /* H is an unsigned 16-bit projection parameter. */
        *value = gte->control[index] & 0xffffu;
        break;
    case 27u: /* DQA and the depth-cue scale factors are signed 16-bit. */
    case 29u:
    case 30u:
        *value = sign_extend_16(gte->control[index]);
        break;
    default:
        *value = gte->control[index];
        break;
    }
    return true;
}

bool psx_gte_write_control(PsxGte *gte, uint8_t index, uint32_t value)
{
    if (!gte || index >= PSX_GTE_REGISTER_COUNT) return false;
    if (index == 26u) value &= 0xffffu;
    if (index == 27u || index == 29u || index == 30u)
        value = sign_extend_16(value);
    if (index == 31u) value &= 0x7ffff000u;
    gte->control[index] = value;
    if (index < 8u || (index >= 24u && index < 29u)) gte->fp_state = 0u;
    if (index == 31u && (value & 0x7f87e000u) != 0u)
        gte->control[index] |= 0x80000000u;
    return true;
}

static inline int32_t gte_signed16(uint32_t value)
{
    return (int32_t)(int16_t)(uint16_t)value;
}

static int32_t gte_matrix_element(const PsxGte *gte, unsigned matrix,
                                    unsigned row, unsigned column)
{
    static const unsigned bases[3] = {0u, 8u, 16u};
    unsigned base = bases[matrix];
    unsigned pair = row * 3u + column;
    uint32_t packed = gte->control[base + pair / 2u];
    return gte_signed16((pair & 1u) ? (packed >> 16u) : packed);
}

static int64_t gte_shift_mac(int64_t value, unsigned shift)
{
    /* arrondi vers -infini ; >> est arithmetique avec gcc */
    return value >> shift;
}

/* MAC1-3 : 44 bits signes ; un debordement leve un drapeau et le calcul continue avec la valeur tronquee. */
static int64_t gte_wrap_mac(int64_t value, unsigned component, uint32_t *flags)
{
    if (value > INT64_C(0x7ffffffffff))
        *flags |= 1u << (30u - component);
    if (value < -INT64_C(0x80000000000))
        *flags |= 1u << (27u - component);
    return (int64_t)((uint64_t)value << 20) >> 20;
}

/* IR sature la partie basse (32 bits) de MAC : c'est elle que garde le registre. */
static int32_t gte_saturate_ir(int64_t mac, unsigned component, bool lm,
                               uint32_t *flags)
{
    const int32_t value = (int32_t)mac;
    int32_t minimum = lm ? 0 : -32768;
    if (value > 32767) {
        *flags |= 1u << (24u - component);
        return 32767;
    }
    if (value < minimum) {
        *flags |= 1u << (24u - component);
        return minimum;
    }
    return value;
}

static bool gte_mvmva_fast(PsxGte *gte, uint32_t instruction);
static bool gte_nccs_fast(PsxGte *gte, uint32_t instruction);
static void gte_execute_nccs(PsxGte *gte, uint32_t instruction);
#ifndef PSX_GTE_NO_FAST
#define PSX_GTE_NO_FAST 0      /* 1 : versions completes seulement (comparaison dans les tests) */
#endif

static void gte_execute_mvmva(PsxGte *gte, uint32_t instruction)
{
    if (!PSX_GTE_NO_FAST && gte_mvmva_fast(gte, instruction)) return;
    unsigned matrix = (instruction >> 17u) & 3u;
    unsigned vector = (instruction >> 15u) & 3u;
    unsigned translation = (instruction >> 13u) & 3u;
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t v[3], m[3][3], t[3];
    uint32_t flags = 0u;
    unsigned i, j;

    for (i = 0u; i < 3u; ++i) {
        if (vector == 3u)
            v[i] = gte_signed16(gte->data[9u + i]);
        else
            v[i] = gte_signed16(gte->data[vector * 2u + (i == 2u ? 1u : 0u)] >>
                                ((i == 1u) ? 16u : 0u));
    }

    for (i = 0u; i < 3u; ++i) {
        for (j = 0u; j < 3u; ++j) {
            if (matrix == 3u) {
                int32_t red = (int32_t)(gte->data[6u] & 0xffu) << 4u;
                if (i == 0u && j == 0u) m[i][j] = -red;
                else if (i == 0u && j == 1u) m[i][j] = red;
                else if (i == 0u && j == 2u) m[i][j] = gte_signed16(gte->data[8u]);
                else if (i == 1u) m[i][j] = gte_matrix_element(gte, 0u, 0u, 2u);
                else m[i][j] = gte_matrix_element(gte, 0u, 1u, 1u);
            } else {
                m[i][j] = gte_matrix_element(gte, matrix, i, j);
            }
        }
    }

    for (i = 0u; i < 3u; ++i) {
        if (translation == 0u) t[i] = (int32_t)gte->control[5u + i];
        else if (translation == 1u) t[i] = (int32_t)gte->control[13u + i];
        else if (translation == 2u) t[i] = (int32_t)gte->control[21u + i];
        else t[i] = 0;
    }

    for (i = 0u; i < 3u; ++i) {
        int64_t accumulator;
        int64_t shifted;
        if (translation == 2u) {
            /* The FC hardware quirk performs an extra first-stage clamp.
             * Its MAC is discarded, but its overflow and IR saturation flags
             * remain observable after the final result overwrites IR. */
            accumulator = (int64_t)t[i] * 4096;
            accumulator += (int64_t)m[i][0] * v[0];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
            (void)gte_saturate_ir(gte_shift_mac(accumulator, shift), i,
                                  false, &flags);

            accumulator = (int64_t)m[i][1] * v[1];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
            accumulator += (int64_t)m[i][2] * v[2];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
        } else {
            accumulator = (int64_t)t[i] * 4096;
            accumulator = gte_wrap_mac(accumulator, i, &flags);
            accumulator += (int64_t)m[i][0] * v[0];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
            accumulator += (int64_t)m[i][1] * v[1];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
            accumulator += (int64_t)m[i][2] * v[2];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
        }
        shifted = gte_shift_mac(accumulator, shift);
        gte->data[25u + i] = (uint32_t)shifted;
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            shifted, i, lm, &flags);
    }
    if (flags & 0x7f800000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}


static void gte_check_mac0_overflow(int64_t value, uint32_t *flags)
{
    if (value > INT32_MAX) *flags |= 1u << 16u;
    if (value < INT32_MIN) *flags |= 1u << 15u;
}

static int32_t gte_saturate_screen(int64_t value, unsigned flag_bit,
                                   uint32_t *flags)
{
    if (value > 1023) {
        *flags |= 1u << flag_bit;
        return 1023;
    }
    if (value < -1024) {
        *flags |= 1u << flag_bit;
        return -1024;
    }
    return (int32_t)value;
}

/* Table de Newton-Raphson de la PS1 : max(0x101, (0x40000 / (i + 0x100) + 1) / 2). */
static const uint16_t gte_reciprocal[258] = {
    0x200u, 0x1feu, 0x1fcu, 0x1fau, 0x1f8u, 0x1f6u, 0x1f4u, 0x1f2u, 0x1f0u, 0x1efu, 0x1edu, 0x1ebu, 0x1e9u, 0x1e7u, 0x1e5u, 0x1e4u,
    0x1e2u, 0x1e0u, 0x1deu, 0x1ddu, 0x1dbu, 0x1d9u, 0x1d7u, 0x1d6u, 0x1d4u, 0x1d2u, 0x1d1u, 0x1cfu, 0x1ceu, 0x1ccu, 0x1cau, 0x1c9u,
    0x1c7u, 0x1c6u, 0x1c4u, 0x1c2u, 0x1c1u, 0x1bfu, 0x1beu, 0x1bcu, 0x1bbu, 0x1b9u, 0x1b8u, 0x1b6u, 0x1b5u, 0x1b3u, 0x1b2u, 0x1b1u,
    0x1afu, 0x1aeu, 0x1acu, 0x1abu, 0x1aau, 0x1a8u, 0x1a7u, 0x1a5u, 0x1a4u, 0x1a3u, 0x1a1u, 0x1a0u, 0x19fu, 0x19du, 0x19cu, 0x19bu,
    0x19au, 0x198u, 0x197u, 0x196u, 0x195u, 0x193u, 0x192u, 0x191u, 0x190u, 0x18eu, 0x18du, 0x18cu, 0x18bu, 0x18au, 0x188u, 0x187u,
    0x186u, 0x185u, 0x184u, 0x183u, 0x182u, 0x180u, 0x17fu, 0x17eu, 0x17du, 0x17cu, 0x17bu, 0x17au, 0x179u, 0x178u, 0x176u, 0x175u,
    0x174u, 0x173u, 0x172u, 0x171u, 0x170u, 0x16fu, 0x16eu, 0x16du, 0x16cu, 0x16bu, 0x16au, 0x169u, 0x168u, 0x167u, 0x166u, 0x165u,
    0x164u, 0x163u, 0x162u, 0x161u, 0x160u, 0x15fu, 0x15eu, 0x15eu, 0x15du, 0x15cu, 0x15bu, 0x15au, 0x159u, 0x158u, 0x157u, 0x156u,
    0x155u, 0x154u, 0x154u, 0x153u, 0x152u, 0x151u, 0x150u, 0x14fu, 0x14eu, 0x14eu, 0x14du, 0x14cu, 0x14bu, 0x14au, 0x149u, 0x149u,
    0x148u, 0x147u, 0x146u, 0x145u, 0x144u, 0x144u, 0x143u, 0x142u, 0x141u, 0x140u, 0x140u, 0x13fu, 0x13eu, 0x13du, 0x13du, 0x13cu,
    0x13bu, 0x13au, 0x13au, 0x139u, 0x138u, 0x137u, 0x137u, 0x136u, 0x135u, 0x134u, 0x134u, 0x133u, 0x132u, 0x132u, 0x131u, 0x130u,
    0x12fu, 0x12fu, 0x12eu, 0x12du, 0x12du, 0x12cu, 0x12bu, 0x12bu, 0x12au, 0x129u, 0x129u, 0x128u, 0x127u, 0x127u, 0x126u, 0x125u,
    0x125u, 0x124u, 0x123u, 0x123u, 0x122u, 0x121u, 0x121u, 0x120u, 0x11fu, 0x11fu, 0x11eu, 0x11eu, 0x11du, 0x11cu, 0x11cu, 0x11bu,
    0x11au, 0x11au, 0x119u, 0x119u, 0x118u, 0x117u, 0x117u, 0x116u, 0x116u, 0x115u, 0x115u, 0x114u, 0x113u, 0x113u, 0x112u, 0x112u,
    0x111u, 0x110u, 0x110u, 0x10fu, 0x10fu, 0x10eu, 0x10eu, 0x10du, 0x10du, 0x10cu, 0x10bu, 0x10bu, 0x10au, 0x10au, 0x109u, 0x109u,
    0x108u, 0x108u, 0x107u, 0x107u, 0x106u, 0x106u, 0x105u, 0x105u, 0x104u, 0x104u, 0x103u, 0x103u, 0x102u, 0x102u, 0x101u, 0x101u,
    0x101u, 0x101u,
};
static const uint8_t gte_zeros8[256] = {              /* zeros en tete d'un octet */
    8, 7, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static inline uint32_t gte_unr_divide(uint32_t h, uint32_t sz, uint32_t *flags)
{
    uint32_t z, d, u;
    if (h >= sz * 2u) {
        *flags |= 1u << 17u;
        return 0x1ffffu;
    }
    z = sz > 0xffu ? gte_zeros8[sz >> 8u] : 8u + gte_zeros8[sz];
    d = sz << z;
    u = gte_reciprocal[(d - 0x7fc0u) >> 7u];
    d = (0x2000080u - d * u) >> 8u;
    d = (0x80u + d * u) >> 8u;
    d = (uint32_t)(((uint64_t)(h << z) * d + 0x8000u) >> 16u);
    return d > 0x1ffffu ? 0x1ffffu : d;
}

static void gte_push_sxy(PsxGte *gte, uint32_t value)
{
    gte->data[12] = gte->data[13];
    gte->data[13] = gte->data[14];
    gte->data[14] = value;
}

static void gte_push_sz(PsxGte *gte, uint32_t value)
{
    gte->data[16] = gte->data[17];
    gte->data[17] = gte->data[18];
    gte->data[18] = gte->data[19];
    gte->data[19] = value & 0xffffu;
}

static inline __attribute__((unused)) int32_t gte_row(int32_t a, int32_t b, int32_t c, int32_t x, int32_t y, int32_t z, int32_t tr)
{
    const int32_t p = a * x, q = b * y, s = c * z;
    return tr + (p >> 12) + (q >> 12) + (s >> 12) + (((p & 0xfff) + (q & 0xfff) + (s & 0xfff)) >> 12);
}

#if defined(DREAMPSX_KOS) && defined(__sh__)              /* qemu-sh4 8.2 execute mal MAC.W : la version ordinaire y sert */
#define GTE_MACW 1
/* Une ligne de matrice fois un vecteur, plus tr : trois multiplications-additions du SH4 sur 64 bits, donc exactes. m et v pointent des mots de 16 bits
 * ranges comme dans les registres du GTE (char : le compilateur doit admettre qu'ils viennent d'etre ecrits par mots de 32) ; *m avance a la ligne suivante, v revient au debut. raw : la somme telle quelle (sf = 0). */
static inline __attribute__((always_inline)) int32_t gte_row_macw(const int16_t **m, const int16_t *v, int32_t tr, bool raw)
{
    int32_t high;
    uint32_t low;
    __asm__("clrmac\n\tmac.w @%3+,@%2+\n\tmac.w @%3+,@%2+\n\tmac.w @%3+,@%2+\n\tsts mach,%0\n\tsts macl,%1\n\tadd #-6,%3"
            : "=&r"(high), "=&r"(low), "+r"(*m), "+r"(v)
            : "m"(*(const char (*)[6])*m), "m"(*(const char (*)[6])v) : "mach", "macl");
    return raw ? (int32_t)low : tr + (int32_t)((uint32_t)high << 20 | low >> 12);
}
#endif

/* RTPS en 32 bits (SH4) : resultat identique au bit pres a gte_execute_rtps quand sf=1 et que la translation reste sous 2^30, ce qui exclut
 * tout debordement de MAC1-3. (TR*4096 + somme) >> 12 = TR + (somme >> 12), et la somme de trois produits 16x16 est separee en deux. */
static void gte_execute_rtps_fast(PsxGte *gte, uint32_t instruction, unsigned vertex, bool last, uint32_t *accumulated_flags)
{
    uint32_t *const d = gte->data;
    const uint32_t *const c = gte->control;
    const uint32_t vxy = d[vertex * 2u];
    const int32_t vx = (int16_t)vxy, vy = (int32_t)vxy >> 16, vz = (int16_t)d[vertex * 2u + 1u];
    uint32_t flags = 0u, r, sz, quotient;
    int32_t m0, m1, m2, i0, i1, i2, sx, sy, p, q, s;
    int64_t mac0;
    r = c[0]; p = (int32_t)(int16_t)r * vx; q = ((int32_t)r >> 16) * vy;
    r = c[1]; s = (int32_t)(int16_t)r * vz;
    m0 = (int32_t)c[5] + (p >> 12) + (q >> 12) + (s >> 12) + (((p & 0xfff) + (q & 0xfff) + (s & 0xfff)) >> 12);
    p = ((int32_t)r >> 16) * vx;
    r = c[2]; q = (int32_t)(int16_t)r * vy; s = ((int32_t)r >> 16) * vz;
    m1 = (int32_t)c[6] + (p >> 12) + (q >> 12) + (s >> 12) + (((p & 0xfff) + (q & 0xfff) + (s & 0xfff)) >> 12);
    r = c[3]; p = (int32_t)(int16_t)r * vx; q = ((int32_t)r >> 16) * vy;
    s = (int32_t)(int16_t)c[4] * vz;
    m2 = (int32_t)c[7] + (p >> 12) + (q >> 12) + (s >> 12) + (((p & 0xfff) + (q & 0xfff) + (s & 0xfff)) >> 12);
    d[25] = (uint32_t)m0; d[26] = (uint32_t)m1; d[27] = (uint32_t)m2;
    i0 = m0; i1 = m1; i2 = m2; sz = (uint32_t)m2;
    /* cas courant : rien ne sature (0 <= profondeur <= 32767) */
    if (__builtin_expect((((uint32_t)(m0 + 32768) | (uint32_t)(m1 + 32768)) & 0xffff0000u) != 0u || (uint32_t)m2 > 32767u ||
                         ((instruction & (1u << 10u)) && (m0 | m1) < 0), 0)) {
        const int32_t low = (instruction & (1u << 10u)) ? 0 : -32768;
        if (i0 > 32767) { i0 = 32767; flags |= 1u << 24; } else if (i0 < low) { i0 = low; flags |= 1u << 24; }
        if (i1 > 32767) { i1 = 32767; flags |= 1u << 23; } else if (i1 < low) { i1 = low; flags |= 1u << 23; }
        if (m2 > 32767 || m2 < -32768) flags |= 1u << 22;
        if (i2 > 32767) i2 = 32767; else if (i2 < low) i2 = low;
        if (m2 < 0) { sz = 0u; flags |= 1u << 18; }
        else if (m2 > 0xffff) { sz = 0xffffu; flags |= 1u << 18; }
    }
    d[9] = (uint32_t)i0; d[10] = (uint32_t)i1; d[11] = (uint32_t)i2;
    { const uint32_t a = d[17], b = d[18], e = d[19]; d[16] = a; d[17] = b; d[18] = e; d[19] = sz; }
    quotient = gte_unr_divide((uint16_t)c[26], (uint16_t)sz, &flags);

    mac0 = (int64_t)(int32_t)quotient * i0 + (int32_t)c[24];
    if (mac0 != (int32_t)mac0) gte_check_mac0_overflow(mac0, &flags);
    sx = (int32_t)(mac0 >> 16);
    mac0 = (int64_t)(int32_t)quotient * i1 + (int32_t)c[25];
    if (mac0 != (int32_t)mac0) gte_check_mac0_overflow(mac0, &flags);
    sy = (int32_t)(mac0 >> 16);
    if (__builtin_expect((((uint32_t)(sx + 1024) | (uint32_t)(sy + 1024)) & ~2047u) != 0u, 0)) {
        if (sx > 1023) { sx = 1023; flags |= 1u << 14; } else if (sx < -1024) { sx = -1024; flags |= 1u << 14; }
        if (sy > 1023) { sy = 1023; flags |= 1u << 13; } else if (sy < -1024) { sy = -1024; flags |= 1u << 13; }
    }
    { const uint32_t a = d[13], b = d[14]; d[12] = a; d[13] = b; d[14] = (uint16_t)sx | ((uint32_t)(uint16_t)sy << 16); }

    if (last) {                                     /* RTPT : l'attenuation (MAC0, IR0) n'est calculee que pour le troisieme sommet */
        mac0 = (int64_t)(int32_t)quotient * (int16_t)c[27] + (int32_t)c[28];
        if (mac0 != (int32_t)mac0) gte_check_mac0_overflow(mac0, &flags);
        d[24] = (uint32_t)mac0;
        if (mac0 < 0) { flags |= 1u << 12; d[8] = 0u; }
        else if ((mac0 >> 12) > 0x1000) { flags |= 1u << 12; d[8] = 0x1000u; }
        else d[8] = (uint32_t)(mac0 >> 12);
    }

    flags |= *accumulated_flags;
    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    *accumulated_flags = flags;
    gte->control[31] = flags;
}

static bool gte_rtps_can_be_fast(const PsxGte *gte, uint32_t instruction)
{
    return !PSX_GTE_NO_FAST && (instruction & (1u << 19u)) != 0u && gte->control[5] + 0x40000000u < 0x80000000u &&
           gte->control[6] + 0x40000000u < 0x80000000u && gte->control[7] + 0x40000000u < 0x80000000u;
}

static void gte_execute_rtps(PsxGte *gte, uint32_t instruction,
                             unsigned vertex, bool last, uint32_t *accumulated_flags)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    int32_t v[3], ir[3];
    int64_t mac[3], shifted[3];
    uint32_t flags = 0u, h, sz, quotient, sxy;
    int64_t mac0;
    unsigned i, j;

    v[0] = gte_signed16(gte->data[vertex * 2u]);
    v[1] = gte_signed16(gte->data[vertex * 2u] >> 16u);
    v[2] = gte_signed16(gte->data[vertex * 2u + 1u]);

    for (i = 0u; i < 3u; ++i) {
        mac[i] = (int64_t)(int32_t)gte->control[5u + i] * 4096;
        mac[i] = gte_wrap_mac(mac[i], i, &flags);
        for (j = 0u; j < 3u; ++j) {
            mac[i] += (int64_t)gte_matrix_element(gte, 0u, i, j) * v[j];
            mac[i] = gte_wrap_mac(mac[i], i, &flags);
        }
        shifted[i] = gte_shift_mac(mac[i], shift);
        gte->data[25u + i] = (uint32_t)shifted[i];
        if (i == 2u) {
            bool lm = (instruction & (1u << 10u)) != 0u;
            int32_t stored = (int32_t)shifted[i];
            /* FLAG.22 checks MAC3>>12 as if lm=0, independently of sf. */
            (void)gte_saturate_ir(gte_shift_mac(mac[i], 12u), 2u,
                                  false, &flags);
            if (stored > 32767) stored = 32767;
            if (stored < (lm ? 0 : -32768)) stored = lm ? 0 : -32768;
            ir[i] = stored;
        } else {
            ir[i] = gte_saturate_ir(shifted[i], i,
                                    (instruction & (1u << 10u)) != 0u,
                                    &flags);
        }
        gte->data[9u + i] = (uint32_t)ir[i];
    }

    /* SZ3 uses MAC3>>12 when sf=0 and MAC3 directly when sf=1. */
    {
        int32_t depth = (int32_t)gte_shift_mac(mac[2], 12u);
        if (depth < 0) { depth = 0; flags |= 1u << 18u; }
        if (depth > 0xffff) {
            flags |= 1u << 18u;
            depth = 0xffff;
        }
        sz = (uint32_t)depth;
    }
    gte_push_sz(gte, sz);

    h = gte->control[26] & 0xffffu;
    quotient = gte_unr_divide((uint16_t)h, (uint16_t)sz, &flags);

    mac0 = (int64_t)quotient * ir[0] + (int32_t)gte->control[24];
    gte_check_mac0_overflow(mac0, &flags);
    gte->data[24] = (uint32_t)mac0;
    {
        int32_t sx = gte_saturate_screen(gte_shift_mac(mac0, 16u), 14u, &flags);
        mac0 = (int64_t)quotient * ir[1] + (int32_t)gte->control[25];
        gte_check_mac0_overflow(mac0, &flags);
        gte->data[24] = (uint32_t)mac0;
        {
            int32_t sy = gte_saturate_screen(gte_shift_mac(mac0, 16u), 13u, &flags);
            sxy = (uint16_t)sx | ((uint32_t)(uint16_t)sy << 16u);
        }
    }
    gte_push_sxy(gte, sxy);

    if (last) {
        mac0 = (int64_t)(int16_t)gte->control[27] * quotient +
               (int32_t)gte->control[28];
        gte_check_mac0_overflow(mac0, &flags);
        gte->data[24] = (uint32_t)mac0;
        {
            int64_t ir0 = gte_shift_mac(mac0, 12u);
            if (ir0 < 0) {
                flags |= 1u << 12u;
                ir0 = 0;
            } else if (ir0 > 0x1000) {
                flags |= 1u << 12u;
                ir0 = 0x1000;
            }
            gte->data[8] = (uint32_t)ir0;
        }
    }

    *accumulated_flags |= flags;
    if (*accumulated_flags & 0x7f87e000u) *accumulated_flags |= 0x80000000u;
    gte->control[31] = *accumulated_flags;
}

/* ------------------------------------------------------------------------------------------------------------------
 * RTPS par le FPU du SH4 : une seule instruction (FTRV) multiplie le sommet par la matrice, puis une vraie division. Le cas courant seulement :
 * tout ce qui sature ou deborde repasse par la version entiere. L'ecart avec la PS1 est au plus d'une unite dans de rares arrondis. */
#if defined(__SH4_SINGLE__) || defined(__SH4_SINGLE_ONLY__)
#define GTE_FPU 1
#define FP_BIAS 32768.0f
#define FP_EPS  (1.0f / 128.0f)

static float gte_fp_matrix[16] __attribute__((aligned(32)));
static __attribute__((noinline)) void gte_fp_load(PsxGte *gte)
{
    float *const m = gte_fp_matrix;
    const uint32_t *const c = gte->control;
    const float k = 1.0f / 4096.0f;
    gte->fp_state = 2u;
    for (unsigned i = 5u; i < 8u; ++i) if (c[i] + (1u << 21) >= (1u << 22)) return;       /* il ne resterait pas assez de bits pour les fractions */
    if (c[24] + (1u << 28) >= (1u << 29) || c[25] + (1u << 28) >= (1u << 29)) return;
    m[0] = (float)(int16_t)c[0] * k;  m[4] = (float)((int32_t)c[0] >> 16) * k; m[8] = (float)(int16_t)c[1] * k;  m[12] = (float)(int32_t)c[5] + FP_BIAS + FP_EPS;
    m[1] = (float)((int32_t)c[1] >> 16) * k; m[5] = (float)(int16_t)c[2] * k;  m[9] = (float)((int32_t)c[2] >> 16) * k; m[13] = (float)(int32_t)c[6] + FP_BIAS + FP_EPS;
    m[2] = (float)(int16_t)c[3] * k;  m[6] = (float)((int32_t)c[3] >> 16) * k; m[10] = (float)(int16_t)c[4] * k; m[14] = (float)(int32_t)c[7] + FP_EPS;
    m[3] = m[7] = m[11] = 0.0f; m[15] = 1.0f;
    {
        const float *p = m;
        __asm__ __volatile__("frchg\n\t"
            "fmov.s @%0+,fr0\n\tfmov.s @%0+,fr1\n\tfmov.s @%0+,fr2\n\tfmov.s @%0+,fr3\n\t"
            "fmov.s @%0+,fr4\n\tfmov.s @%0+,fr5\n\tfmov.s @%0+,fr6\n\tfmov.s @%0+,fr7\n\t"
            "fmov.s @%0+,fr8\n\tfmov.s @%0+,fr9\n\tfmov.s @%0+,fr10\n\tfmov.s @%0+,fr11\n\t"
            "fmov.s @%0+,fr12\n\tfmov.s @%0+,fr13\n\tfmov.s @%0+,fr14\n\tfmov.s @%0+,fr15\n\tfrchg" : "+r"(p) : : "memory");
    }
    gte->fp[0] = (float)(uint16_t)c[26];
    gte->fp[1] = (float)(int32_t)c[24] * (1.0f / 65536.0f) + 1024.0f + 1.0f / 2048.0f;
    gte->fp[2] = (float)(int32_t)c[25] * (1.0f / 65536.0f) + 1024.0f + 1.0f / 2048.0f;
    gte->fp[3] = (float)(int16_t)c[27] * 65536.0f;
    gte->fp[4] = (float)(int32_t)c[28];
    gte->fp_state = 1u;
}

/* Faux : rien n'a ete modifie, a refaire en entiers. */
static inline __attribute__((always_inline)) bool gte_rtps_fpu(PsxGte *gte, unsigned vertex, bool last, uint32_t *accumulated_flags)
{
    uint32_t *const d = gte->data;
    const uint32_t vxy = d[vertex * 2u];
    register float x __asm__("fr4") = (float)(int16_t)vxy;
    register float y __asm__("fr5") = (float)((int32_t)vxy >> 16);
    register float z __asm__("fr6") = (float)(int16_t)d[vertex * 2u + 1u];
    register float w __asm__("fr7") = 1.0f;
#ifdef GTE_FPU_CHECK      /* qemu-sh4 n'execute pas FTRV correctement : meme calcul en C */
    {
        const float *const m = gte_fp_matrix;
        const float a = m[0] * x + m[4] * y + m[8] * z + m[12], b = m[1] * x + m[5] * y + m[9] * z + m[13], c = m[2] * x + m[6] * y + m[10] * z + m[14];
        x = a; y = b; z = c; w = 1.0f;
    }
#else
    __asm__("ftrv xmtrx,fv4" : "+f"(x), "+f"(y), "+f"(z), "+f"(w));
#endif
    {
        /* La profondeur decide de l'ordre des polygones : elle doit etre exacte, sinon deux surfaces presque confondues s'echangent. */
        const uint32_t *const c = gte->control;
#ifdef GTE_MACW
        const int16_t *row = (const int16_t *)(const void *)&c[3];
        const int32_t i2 = gte_row_macw(&row, (const int16_t *)(const void *)&d[vertex * 2u], (int32_t)c[7], false);
#else
        const int32_t p = (int32_t)(int16_t)c[3] * (int16_t)vxy, q0 = ((int32_t)c[3] >> 16) * ((int32_t)vxy >> 16);
        const int32_t s0 = (int32_t)(int16_t)c[4] * (int16_t)d[vertex * 2u + 1u];
        const int32_t i2 = (int32_t)c[7] + (p >> 12) + (q0 >> 12) + (s0 >> 12) + (((p & 0xfff) + (q0 & 0xfff) + (s0 & 0xfff)) >> 12);
#endif
        const float h = gte->fp[0];
        const int32_t i0 = (int32_t)x, i1 = (int32_t)y;
        z = (float)i2;
        /* 0 <= IR+32768 < 65536 */
        if (__builtin_expect((((uint32_t)i0 | (uint32_t)i1 | ((uint32_t)i2 + 32768u)) & 0xffff0000u) != 0u, 0)) return false;
        {
            const bool near = h >= z + z;                       /* trop pres ou derriere la camera : quotient au maximum, comme la PS1 */
            const float q = near ? 131071.0f / 65536.0f : h / z;
            const float fx = (float)(i0 - 32768) * q + gte->fp[1], fy = (float)(i1 - 32768) * q + gte->fp[2];
            uint32_t flags = near ? *accumulated_flags | (i2 < 0 ? 0x80060000u : 0x80020000u) : *accumulated_flags;
            int32_t sx = (int32_t)fx, sy = (int32_t)fy;
            if (__builtin_expect(fx < 0.0f || fy < 0.0f || (((uint32_t)sx | (uint32_t)sy) & ~2047u) != 0u, 0)) {
                /* sommet hors de l'ecran : borne comme la PS1 (au-dela de 32 000 pixels, un autre debordement s'ajoute : version entiere) */
                if (!(fx > -31000.0f && fx < 32000.0f && fy > -31000.0f && fy < 32000.0f)) return false;
                if (fx < 0.0f) { sx = 0; flags |= 0x80004000u; } else if (sx > 2047) { sx = 2047; flags |= 0x80004000u; }
                if (fy < 0.0f) { sy = 0; flags |= 0x80002000u; } else if (sy > 2047) { sy = 2047; flags |= 0x80002000u; }
            }
            if (last) {
                const float cue = q * gte->fp[3] + gte->fp[4];
                const int32_t mac0 = (int32_t)cue, ir0 = mac0 >> 12;
                d[24] = (uint32_t)mac0;
                if (__builtin_expect((uint32_t)ir0 > 0x1000u, 0)) { flags |= 1u << 12; d[8] = ir0 < 0 ? 0u : 0x1000u; } else d[8] = (uint32_t)ir0;
            }
            d[25] = d[9] = (uint32_t)(i0 - 32768); d[26] = d[10] = (uint32_t)(i1 - 32768); d[27] = d[11] = (uint32_t)i2;
            { const uint32_t a = d[17], b = d[18], e = d[19]; d[16] = a; d[17] = b; d[18] = e; d[19] = i2 < 0 ? 0u : (uint32_t)i2; }
            { const uint32_t a = d[13], b = d[14]; d[12] = a; d[13] = b; d[14] = (uint32_t)(uint16_t)(sx - 1024) | (uint32_t)(sy - 1024) << 16; }
            *accumulated_flags = flags;
            gte->control[31] = flags;
        }
    }
#ifdef GTE_FPU_CHECK
    { extern unsigned long gte_fpu_hits; ++gte_fpu_hits; }
#endif
    return true;
}
/* RTPT : les trois sommets d'un coup. Rien n'est ecrit en cas de debordement rare (faux : refaire un sommet a la fois). Meme
 * calcul que gte_rtps_fpu, mais les files SXY et SZ sont remplies d'un coup, et seul le dernier sommet donne MAC, IR et l'attenuation. */
static bool gte_rtpt_fpu(PsxGte *gte)
{
    uint32_t *const d = gte->data;
    const float h = gte->fp[0], ox = gte->fp[1], oy = gte->fp[2];
    uint32_t sxy[3], sz[3], flags = 0u;
    int32_t i0 = 0, i1 = 0, i2 = 0;
    float q = 0.0f;
    for (unsigned k = 0u; k < 3u; ++k) {
        const uint32_t vxy = d[k * 2u];
        register float x __asm__("fr4") = (float)(int16_t)vxy;
        register float y __asm__("fr5") = (float)((int32_t)vxy >> 16);
        register float z __asm__("fr6") = (float)(int16_t)d[k * 2u + 1u];
        register float w __asm__("fr7") = 1.0f;
        int32_t sx, sy;
#ifdef GTE_FPU_CHECK
        {
            const float *const m = gte_fp_matrix;
            const float a = m[0] * x + m[4] * y + m[8] * z + m[12], b = m[1] * x + m[5] * y + m[9] * z + m[13], c = m[2] * x + m[6] * y + m[10] * z + m[14];
            x = a; y = b; z = c; w = 1.0f;
        }
#else
        __asm__("ftrv xmtrx,fv4" : "+f"(x), "+f"(y), "+f"(z), "+f"(w));
#endif
        i0 = (int32_t)x; i1 = (int32_t)y;
#ifdef GTE_MACW
        {
            const int16_t *row = (const int16_t *)(const void *)&gte->control[3];
            i2 = gte_row_macw(&row, (const int16_t *)(const void *)&d[k * 2u], (int32_t)gte->control[7], false);
        }
#else
        i2 = gte_row((int16_t)gte->control[3], (int32_t)gte->control[3] >> 16, (int16_t)gte->control[4], (int16_t)vxy, (int32_t)vxy >> 16,
                     (int16_t)d[k * 2u + 1u], (int32_t)gte->control[7]);
#endif
        if (__builtin_expect((((uint32_t)i0 | (uint32_t)i1 | ((uint32_t)i2 + 32768u)) & 0xffff0000u) != 0u, 0)) return false;
        z = (float)i2;
        if (__builtin_expect(h >= z + z, 0)) { q = 131071.0f / 65536.0f; flags |= i2 < 0 ? 0x80060000u : 0x80020000u; }       /* trop pres ou derriere */
        else q = h / z;
        x = (float)(i0 - 32768) * q + ox; y = (float)(i1 - 32768) * q + oy;
        sx = (int32_t)x; sy = (int32_t)y;
        if (__builtin_expect(x < 0.0f || y < 0.0f || (((uint32_t)sx | (uint32_t)sy) & ~2047u) != 0u, 0)) {                    /* hors de l'ecran */
            if (!(x > -31000.0f && x < 32000.0f && y > -31000.0f && y < 32000.0f)) return false;
            if (x < 0.0f) { sx = 0; flags |= 0x80004000u; } else if (sx > 2047) { sx = 2047; flags |= 0x80004000u; }
            if (y < 0.0f) { sy = 0; flags |= 0x80002000u; } else if (sy > 2047) { sy = 2047; flags |= 0x80002000u; }
        }
        sxy[k] = (uint32_t)(uint16_t)(sx - 1024) | (uint32_t)(sy - 1024) << 16; sz[k] = i2 < 0 ? 0u : (uint32_t)i2;
    }
    d[12] = sxy[0]; d[13] = sxy[1]; d[14] = sxy[2];
    d[16] = d[19]; d[17] = sz[0]; d[18] = sz[1]; d[19] = sz[2];
    d[25] = d[9] = (uint32_t)(i0 - 32768); d[26] = d[10] = (uint32_t)(i1 - 32768); d[27] = d[11] = (uint32_t)i2;
    {
        const int32_t mac0 = (int32_t)(q * gte->fp[3] + gte->fp[4]), ir0 = mac0 >> 12;
        d[24] = (uint32_t)mac0;
        if (__builtin_expect((uint32_t)ir0 > 0x1000u, 0)) { flags |= 1u << 12; d[8] = ir0 < 0 ? 0u : 0x1000u; } else d[8] = (uint32_t)ir0;
    }
    gte->control[31] = flags;
#ifdef GTE_FPU_CHECK
    { extern unsigned long gte_fpu_hits; ++gte_fpu_hits; }
#endif
    return true;
}
#endif

static void gte_execute_rtpt(PsxGte *gte, uint32_t instruction)
{
    uint32_t accumulated_flags = 0u;
    unsigned vertex;
#ifdef GTE_FPU
    if (gte->immediate && (instruction & ((1u << 19) | (1u << 10))) == (1u << 19)) {
        if (gte->fp_state == 0u) gte_fp_load(gte);
        if (gte->fp_state == 1u) {
            if (gte_rtpt_fpu(gte)) return;
            for (vertex = 0u; vertex < 3u; ++vertex)
                if (!gte_rtps_fpu(gte, vertex, vertex == 2u, &accumulated_flags)) gte_execute_rtps_fast(gte, instruction, vertex, vertex == 2u, &accumulated_flags);
            return;
        }
    }
#endif
    if (gte_rtps_can_be_fast(gte, instruction)) {
        for (vertex = 0u; vertex < 3u; ++vertex) gte_execute_rtps_fast(gte, instruction, vertex, vertex == 2u, &accumulated_flags);
        return;
    }
    for (vertex = 0u; vertex < 3u; ++vertex)
        gte_execute_rtps(gte, instruction, vertex, vertex == 2u, &accumulated_flags);
}

static void gte_push_rgb(PsxGte *gte, uint32_t value)
{
    gte->data[20] = gte->data[21];
    gte->data[21] = gte->data[22];
    gte->data[22] = value;
}

static inline uint32_t gte_color_channel(int64_t mac, unsigned component, uint32_t *flags)
{
    const int32_t channel = (int32_t)mac >> 4;
    if ((uint32_t)channel <= 255u) return (uint32_t)channel;
    *flags |= 1u << (21u - component);
    return channel < 0 ? 0u : 255u;
}

/* ---- Eclairage et matrices en 32 bits : resultats et drapeaux identiques aux versions completes quand sf=1 et que la translation reste
 * sous 2^30 (aucun debordement possible sur 44 bits). Verifie par tests/test_gte_fast.c. ---- */
static inline bool gte_small(uint32_t v) { return v + 0x40000000u < 0x80000000u; }


/* out = m * v + tr ; m : premier des cinq mots de la matrice, v : x, y, z sur 16 bits. raw : sans division par 4096 ni translation. */
static inline __attribute__((always_inline)) void gte_matmul(const uint32_t *m, const uint32_t *v, int32_t t0, int32_t t1, int32_t t2, bool raw, int32_t *out)
{
#ifdef GTE_MACW
    const int16_t *row = (const int16_t *)(const void *)m;
    const int16_t *const p = (const int16_t *)(const void *)v;
    out[0] = gte_row_macw(&row, p, t0, raw);
    out[1] = gte_row_macw(&row, p, t1, raw);
    out[2] = gte_row_macw(&row, p, t2, raw);
#else
    const int32_t x = (int16_t)v[0], y = (int32_t)v[0] >> 16, z = (int16_t)v[1];
    const int32_t a[9] = { (int16_t)m[0], (int32_t)m[0] >> 16, (int16_t)m[1], (int32_t)m[1] >> 16, (int16_t)m[2], (int32_t)m[2] >> 16,
                           (int16_t)m[3], (int32_t)m[3] >> 16, (int16_t)m[4] };
    for (unsigned i = 0u; i < 3u; ++i)
        out[i] = raw ? (int32_t)((uint32_t)(a[3u * i] * x) + (uint32_t)(a[3u * i + 1u] * y) + (uint32_t)(a[3u * i + 2u] * z))
                     : gte_row(a[3u * i], a[3u * i + 1u], a[3u * i + 2u], x, y, z, i == 0u ? t0 : i == 1u ? t1 : t2);
#endif
}

static inline uint32_t gte_clamp3(int32_t *v, int32_t low)
{
    uint32_t flags = 0u;
    if (low == 0 && __builtin_expect((((uint32_t)v[0] | (uint32_t)v[1] | (uint32_t)v[2]) >> 15) == 0u, 1)) return 0u;       /* cas courant */
    if (low != 0 && __builtin_expect(((((uint32_t)v[0] + 32768u) | ((uint32_t)v[1] + 32768u) | ((uint32_t)v[2] + 32768u)) >> 16) == 0u, 1)) return 0u;
    if (v[0] > 32767) { v[0] = 32767; flags |= 1u << 24; } else if (v[0] < low) { v[0] = low; flags |= 1u << 24; }
    if (v[1] > 32767) { v[1] = 32767; flags |= 1u << 23; } else if (v[1] < low) { v[1] = low; flags |= 1u << 23; }
    if (v[2] > 32767) { v[2] = 32767; flags |= 1u << 22; } else if (v[2] < low) { v[2] = low; flags |= 1u << 22; }
    return flags;
}


static inline __attribute__((always_inline)) bool gte_nccs_core(PsxGte *gte, bool sf, const int32_t low)
{
    const uint32_t rgbc = gte->data[6];
    int32_t l[3], c[3];
    uint32_t flags, v[2];
    if (!sf || !gte_small(gte->control[13]) || !gte_small(gte->control[14]) || !gte_small(gte->control[15])) return false;
    gte_matmul(&gte->control[8], &gte->data[0], 0, 0, 0, false, l);
    flags = gte_clamp3(l, low);
    v[0] = (uint16_t)l[0] | (uint32_t)l[1] << 16; v[1] = (uint32_t)l[2];
    gte_matmul(&gte->control[16], v, (int32_t)gte->control[13], (int32_t)gte->control[14], (int32_t)gte->control[15], false, c);
    flags |= gte_clamp3(c, low);
    c[0] = (int32_t)(rgbc & 0xffu) * c[0] >> 8;
    c[1] = (int32_t)((rgbc >> 8u) & 0xffu) * c[1] >> 8;
    c[2] = (int32_t)((rgbc >> 16u) & 0xffu) * c[2] >> 8;
    gte->data[25] = (uint32_t)c[0]; gte->data[26] = (uint32_t)c[1]; gte->data[27] = (uint32_t)c[2];
    if (__builtin_expect((((uint32_t)c[0] | (uint32_t)c[1] | (uint32_t)c[2]) >> 12) == 0u, 1)) {          /* aucune couleur ne sature */
        gte_push_rgb(gte, (uint32_t)(c[0] >> 4) | (uint32_t)(c[1] >> 4) << 8u | (uint32_t)(c[2] >> 4) << 16u | (rgbc & 0xff000000u));
        gte->data[9] = (uint32_t)c[0]; gte->data[10] = (uint32_t)c[1]; gte->data[11] = (uint32_t)c[2];
        if (flags & 0x7f87e000u) flags |= 0x80000000u;
        gte->control[31] = flags;
        return true;
    }
    gte_push_rgb(gte, gte_color_channel(c[0], 0u, &flags) | gte_color_channel(c[1], 1u, &flags) << 8u | gte_color_channel(c[2], 2u, &flags) << 16u | (rgbc & 0xff000000u));
    flags |= gte_clamp3(c, low);
    gte->data[9] = (uint32_t)c[0]; gte->data[10] = (uint32_t)c[1]; gte->data[11] = (uint32_t)c[2];
    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
    return true;
}

static bool gte_nccs_fast(PsxGte *gte, uint32_t instruction) { return gte_nccs_core(gte, (instruction & (1u << 19u)) != 0u, (instruction & (1u << 10u)) ? 0 : -32768); }
static void gte_nccs_usual(PsxGte *gte, uint32_t instruction) { if (!gte_nccs_core(gte, true, 0)) gte_execute_nccs(gte, instruction); }     /* sf = 1, lm = 1 */

/* Matrice et vecteur ordinaires ; raw : sf = 0, seulement sans translation. Les parametres sont des constantes dans les versions specialisees plus bas. */
static inline __attribute__((always_inline)) bool gte_mvmva_core(PsxGte *gte, unsigned matrix, unsigned vector, unsigned translation, bool raw, int32_t low)
{
    const uint32_t *const t = &gte->control[5u + translation * 8u];
    int32_t t0 = 0, t1 = 0, t2 = 0, o[3];
    uint32_t flags, ir[2];
    const uint32_t *v = &gte->data[vector * 2u];
    if (translation != 3u) {
        t0 = (int32_t)t[0]; t1 = (int32_t)t[1]; t2 = (int32_t)t[2];
        if (!gte_small((uint32_t)t0) || !gte_small((uint32_t)t1) || !gte_small((uint32_t)t2)) return false;
    }
    if (vector == 3u) { ir[0] = (uint16_t)gte->data[9] | gte->data[10] << 16; ir[1] = gte->data[11]; v = ir; }
    gte_matmul(&gte->control[matrix * 8u], v, t0, t1, t2, raw, o);
    gte->data[25] = (uint32_t)o[0]; gte->data[26] = (uint32_t)o[1]; gte->data[27] = (uint32_t)o[2];
    flags = gte_clamp3(o, low);
    gte->data[9] = (uint32_t)o[0]; gte->data[10] = (uint32_t)o[1]; gte->data[11] = (uint32_t)o[2];
    if (flags & 0x7f800000u) flags |= 0x80000000u;
    gte->control[31] = flags;
    return true;
}

static bool gte_mvmva_fast(PsxGte *gte, uint32_t instruction)
{
    const unsigned matrix = (instruction >> 17u) & 3u, vector = (instruction >> 15u) & 3u, translation = (instruction >> 13u) & 3u;
    if (!(instruction & (1u << 19u)) || matrix == 3u || translation == 2u) return false;
    return gte_mvmva_core(gte, matrix, vector, translation, false, (instruction & (1u << 10u)) ? 0 : -32768);
}

/* Les formes que les jeux utilisent (lm = 0, avec TR ou sans translation), une fonction chacune : le code traduit les appelle directement. */
#define GTE_MVMVA(m, v) \
    static void gte_mvmva_##m##v##_tr(PsxGte *gte, uint32_t ins) { if (!gte_mvmva_core(gte, m##u, v##u, 0u, false, -32768)) gte_execute_mvmva(gte, ins); } \
    static void gte_mvmva_##m##v##_no(PsxGte *gte, uint32_t ins) { (void)ins; (void)gte_mvmva_core(gte, m##u, v##u, 3u, false, -32768); } \
    static void gte_mvmva_##m##v##_raw(PsxGte *gte, uint32_t ins) { (void)ins; (void)gte_mvmva_core(gte, m##u, v##u, 3u, true, -32768); }
GTE_MVMVA(0, 0) GTE_MVMVA(0, 1) GTE_MVMVA(0, 2) GTE_MVMVA(0, 3) GTE_MVMVA(1, 0) GTE_MVMVA(1, 1) GTE_MVMVA(1, 2) GTE_MVMVA(1, 3)
GTE_MVMVA(2, 0) GTE_MVMVA(2, 1) GTE_MVMVA(2, 2) GTE_MVMVA(2, 3)
static PsxGteOperation gte_mvmva_special(uint32_t ins)
{
#define GTE_MVMVA_PAIR(m, v) { gte_mvmva_##m##v##_tr, gte_mvmva_##m##v##_no, gte_mvmva_##m##v##_raw }
    static const PsxGteOperation table[12][3] = {
        GTE_MVMVA_PAIR(0, 0), GTE_MVMVA_PAIR(0, 1), GTE_MVMVA_PAIR(0, 2), GTE_MVMVA_PAIR(0, 3), GTE_MVMVA_PAIR(1, 0), GTE_MVMVA_PAIR(1, 1),
        GTE_MVMVA_PAIR(1, 2), GTE_MVMVA_PAIR(1, 3), GTE_MVMVA_PAIR(2, 0), GTE_MVMVA_PAIR(2, 1), GTE_MVMVA_PAIR(2, 2), GTE_MVMVA_PAIR(2, 3)
    };
    const unsigned kind = (ins >> 15u) & 15u, translation = (ins >> 13u) & 3u;
    if (PSX_GTE_NO_FAST || (ins & (1u << 10u)) || kind >= 12u || (translation != 3u && (translation != 0u || !(ins & (1u << 19u))))) return gte_execute_mvmva;
    return table[kind][translation == 0u ? 0 : (ins & (1u << 19u)) ? 1 : 2];
}

static void gte_execute_interpolate(PsxGte *gte, uint32_t instruction,
                                       bool from_rgb, uint32_t source_rgb,
                                       uint32_t *accumulated_flags)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t ir0 = gte_signed16(gte->data[8]);
    const uint32_t channels[3] = {
        source_rgb & 0xffu,
        (source_rgb >> 8u) & 0xffu,
        (source_rgb >> 16u) & 0xffu
    };
    uint32_t flags = 0u;
    uint32_t rgb = gte->data[6] & 0xff000000u;
    int64_t mac[3];
    unsigned i;

    /* Cas courant : sf = 1 et rien ne sature. (lointain * 4096 - source) >> 12 est alors exact en 32 bits, car source est un multiple de 4096. */
    if (!PSX_GTE_NO_FAST && shift == 12u) {
        int32_t m[3];
        uint32_t bad = 0u;
        for (i = 0u; i < 3u; ++i) {
            const int32_t source = from_rgb ? (int32_t)(channels[i] << 4u) : gte_signed16(gte->data[9u + i]);
            const uint32_t far = gte->control[21u + i];
            const int32_t difference = (int32_t)(far - (uint32_t)source);
            bad |= (far + 0x1000000u) & 0xfe000000u;
            bad |= ((uint32_t)difference + 32768u) & 0xffff0000u;
            m[i] = source + ((ir0 * (int32_t)(int16_t)difference) >> 12);
            /* resultat dans 0..4095 : ni IR ni la couleur ne saturent, quel que soit lm */
            bad |= (uint32_t)m[i] & 0xfffff000u;
        }
        if (__builtin_expect(bad == 0u, 1)) {
            for (i = 0u; i < 3u; ++i) gte->data[25u + i] = gte->data[9u + i] = (uint32_t)m[i];
            gte_push_rgb(gte, rgb | (uint32_t)(m[0] >> 4) | (uint32_t)(m[1] >> 4) << 8 | (uint32_t)(m[2] >> 4) << 16);
            if (!accumulated_flags) gte->control[31] = 0u;
            return;
        }
    }
    for (i = 0u; i < 3u; ++i) {
        int64_t source = from_rgb
            ? ((int64_t)channels[i] << 16u)
            : ((int64_t)gte_signed16(gte->data[9u + i]) << 12u);
        int64_t far = (int64_t)(int32_t)gte->control[21u + i] * 4096;
        int32_t difference = gte_saturate_ir(
            gte_shift_mac(far - source, shift), i, false, &flags);

        mac[i] = source + (int64_t)ir0 * difference;
        mac[i] = gte_wrap_mac(mac[i], i, &flags);
        mac[i] = gte_shift_mac(mac[i], shift);
        gte->data[25u + i] = (uint32_t)mac[i];
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            mac[i], i, lm, &flags);
    }

    rgb |= gte_color_channel(mac[0], 0u, &flags) |
           (gte_color_channel(mac[1], 1u, &flags) << 8u) |
           (gte_color_channel(mac[2], 2u, &flags) << 16u);
    gte_push_rgb(gte, rgb);
    if (accumulated_flags) {
        *accumulated_flags |= flags;
    } else {
        if (flags & 0x7f87e000u) flags |= 0x80000000u;
        gte->control[31] = flags;
    }
}

static void gte_execute_dpct(PsxGte *gte, uint32_t instruction)
{
    uint32_t accumulated_flags = 0u;
    unsigned i;

    /* Each iteration consumes the current oldest RGB FIFO entry. The push
     * shifts the next original color into RGB0 for the following iteration. */
    for (i = 0u; i < 3u; ++i) {
        uint32_t source_rgb = gte->data[20];
        gte_execute_interpolate(gte, instruction, true, source_rgb,
                                &accumulated_flags);
    }

    if (accumulated_flags & 0x7f87e000u)
        accumulated_flags |= 0x80000000u;
    gte->control[31] = accumulated_flags;
}

static void gte_execute_ncs(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t normal[3];
    int32_t light[3];
    int64_t light_mac[3], color_mac[3];
    uint32_t flags = 0u;
    uint32_t code = gte->data[6] & 0xff000000u;
    uint32_t rgb;
    unsigned i, j;

    normal[0] = gte_signed16(gte->data[0]);
    normal[1] = gte_signed16(gte->data[0] >> 16u);
    normal[2] = gte_signed16(gte->data[1]);

    /* Stage 1: normal transformed by the light matrix. */
    for (i = 0u; i < 3u; ++i) {
        light_mac[i] = 0;
        for (j = 0u; j < 3u; ++j) {
            light_mac[i] += (int64_t)gte_matrix_element(gte, 1u, i, j) *
                            normal[j];
            light_mac[i] = gte_wrap_mac(light_mac[i], i, &flags);
        }
        light[i] = gte_saturate_ir(gte_shift_mac(light_mac[i], shift),
                                   i, lm, &flags);
    }

    /* Stage 2: color matrix plus background color. */
    for (i = 0u; i < 3u; ++i) {
        color_mac[i] = (int64_t)(int32_t)gte->control[13u + i] * 4096;
        color_mac[i] = gte_wrap_mac(color_mac[i], i, &flags);
        for (j = 0u; j < 3u; ++j) {
            color_mac[i] += (int64_t)gte_matrix_element(gte, 2u, i, j) *
                            light[j];
            color_mac[i] = gte_wrap_mac(color_mac[i], i, &flags);
        }
        color_mac[i] = gte_shift_mac(color_mac[i], shift);
        gte->data[25u + i] = (uint32_t)color_mac[i];
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            color_mac[i], i, lm, &flags);
    }

    rgb = gte_color_channel(color_mac[0], 0u, &flags) |
          (gte_color_channel(color_mac[1], 1u, &flags) << 8u) |
          (gte_color_channel(color_mac[2], 2u, &flags) << 16u) | code;
    gte_push_rgb(gte, rgb);

    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_nccs(PsxGte *gte, uint32_t instruction)
{
    if (!PSX_GTE_NO_FAST && gte_nccs_fast(gte, instruction)) return;
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t normal[3], light[3], color_ir[3];
    int64_t light_mac[3], color_mac[3];
    uint32_t flags = 0u, code = gte->data[6] & 0xff000000u;
    uint32_t rgb;
    unsigned i, j;

    normal[0] = gte_signed16(gte->data[0]);
    normal[1] = gte_signed16(gte->data[0] >> 16u);
    normal[2] = gte_signed16(gte->data[1]);

    /* Stage 1: transform the normal by the light matrix. */
    for (i = 0u; i < 3u; ++i) {
        light_mac[i] = 0;
        for (j = 0u; j < 3u; ++j) {
            light_mac[i] += (int64_t)gte_matrix_element(gte, 1u, i, j) *
                            normal[j];
            light_mac[i] = gte_wrap_mac(light_mac[i], i, &flags);
        }
        light[i] = gte_saturate_ir(gte_shift_mac(light_mac[i], shift),
                                   i, lm, &flags);
    }

    /* Stage 2: background plus color-matrix transform. */
    for (i = 0u; i < 3u; ++i) {
        color_mac[i] = (int64_t)(int32_t)gte->control[13u + i] * 4096;
        color_mac[i] = gte_wrap_mac(color_mac[i], i, &flags);
        for (j = 0u; j < 3u; ++j) {
            color_mac[i] += (int64_t)gte_matrix_element(gte, 2u, i, j) *
                            light[j];
            color_mac[i] = gte_wrap_mac(color_mac[i], i, &flags);
        }
        color_mac[i] = gte_shift_mac(color_mac[i], shift);
        color_ir[i] = gte_saturate_ir(color_mac[i], i, lm, &flags);
    }

    /* Stage 3: modulate by RGBC and retain the GTE's extra four-bit scale. */
    {
        const uint32_t channels[3] = {
            gte->data[6] & 0xffu,
            (gte->data[6] >> 8u) & 0xffu,
            (gte->data[6] >> 16u) & 0xffu
        };
        for (i = 0u; i < 3u; ++i) {
            int64_t mac = ((int64_t)channels[i] * color_ir[i]) * 16;
            int64_t result;
            mac = gte_wrap_mac(mac, i, &flags);
            result = gte_shift_mac(mac, shift);
            gte->data[25u + i] = (uint32_t)result;
            gte->data[9u + i] = (uint32_t)gte_saturate_ir(
                result, i, lm, &flags);
            color_mac[i] = result;
        }
    }

    rgb = gte_color_channel(color_mac[0], 0u, &flags) |
          (gte_color_channel(color_mac[1], 1u, &flags) << 8u) |
          (gte_color_channel(color_mac[2], 2u, &flags) << 16u) | code;
    gte_push_rgb(gte, rgb);

    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_dcpl(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int64_t mac[3];
    const uint32_t channels[3] = {
        gte->data[6] & 0xffu,
        (gte->data[6] >> 8u) & 0xffu,
        (gte->data[6] >> 16u) & 0xffu
    };
    int32_t ir0 = gte_signed16(gte->data[8]);
    uint32_t flags = 0u;
    uint32_t rgb = gte->data[6] & 0xff000000u;
    unsigned i;

    /* RGBC modulation followed by far-color interpolation. */
    for (i = 0u; i < 3u; ++i) {
        int64_t base = (int64_t)channels[i] * gte_signed16(gte->data[9u + i]) * 16;
        int64_t far = (int64_t)(int32_t)gte->control[21u + i] * 4096;
        int32_t difference;
        base = gte_wrap_mac(base, i, &flags);
        difference = gte_saturate_ir(
            gte_shift_mac(far - base, shift), i, false, &flags);
        mac[i] = base + (int64_t)ir0 * difference;
        mac[i] = gte_wrap_mac(mac[i], i, &flags);
        mac[i] = gte_shift_mac(mac[i], shift);
        gte->data[25u + i] = (uint32_t)mac[i];
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            mac[i], i, lm, &flags);
    }

    rgb |= gte_color_channel(mac[0], 0u, &flags) |
           (gte_color_channel(mac[1], 1u, &flags) << 8u) |
           (gte_color_channel(mac[2], 2u, &flags) << 16u);
    gte_push_rgb(gte, rgb);
    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_cc(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t input_ir[3], color_ir[3];
    int64_t mac[3];
    const uint32_t channels[3] = {
        gte->data[6] & 0xffu,
        (gte->data[6] >> 8u) & 0xffu,
        (gte->data[6] >> 16u) & 0xffu
    };
    uint32_t flags = 0u;
    uint32_t rgb = gte->data[6] & 0xff000000u;
    unsigned i, j;

    input_ir[0] = gte_signed16(gte->data[9]);
    input_ir[1] = gte_signed16(gte->data[10]);
    input_ir[2] = gte_signed16(gte->data[11]);

    /* Background plus color matrix, followed by RGBC modulation. */
    for (i = 0u; i < 3u; ++i) {
        int64_t accumulator = (int64_t)(int32_t)gte->control[13u + i] * 4096;
        accumulator = gte_wrap_mac(accumulator, i, &flags);
        for (j = 0u; j < 3u; ++j) {
            accumulator += (int64_t)gte_matrix_element(gte, 2u, i, j) *
                           input_ir[j];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
        }
        color_ir[i] = gte_saturate_ir(
            gte_shift_mac(accumulator, shift), i, lm, &flags);
    }

    for (i = 0u; i < 3u; ++i) {
        mac[i] = (int64_t)channels[i] * color_ir[i] * 16;
        mac[i] = gte_wrap_mac(mac[i], i, &flags);
        mac[i] = gte_shift_mac(mac[i], shift);
        gte->data[25u + i] = (uint32_t)mac[i];
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            mac[i], i, lm, &flags);
    }

    rgb |= gte_color_channel(mac[0], 0u, &flags) |
           (gte_color_channel(mac[1], 1u, &flags) << 8u) |
           (gte_color_channel(mac[2], 2u, &flags) << 16u);
    gte_push_rgb(gte, rgb);
    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_cdp(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t input_ir[3], color_ir[3];
    int64_t mac[3];
    const uint32_t channels[3] = {
        gte->data[6] & 0xffu,
        (gte->data[6] >> 8u) & 0xffu,
        (gte->data[6] >> 16u) & 0xffu
    };
    int32_t ir0 = gte_signed16(gte->data[8]);
    uint32_t flags = 0u;
    uint32_t rgb = gte->data[6] & 0xff000000u;
    unsigned i, j;

    input_ir[0] = gte_signed16(gte->data[9]);
    input_ir[1] = gte_signed16(gte->data[10]);
    input_ir[2] = gte_signed16(gte->data[11]);

    /* BK + color matrix * IR. */
    for (i = 0u; i < 3u; ++i) {
        int64_t accumulator = (int64_t)(int32_t)gte->control[13u + i] * 4096;
        accumulator = gte_wrap_mac(accumulator, i, &flags);
        for (j = 0u; j < 3u; ++j) {
            accumulator += (int64_t)gte_matrix_element(gte, 2u, i, j) *
                           input_ir[j];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
        }
        accumulator = gte_shift_mac(accumulator, shift);
        color_ir[i] = gte_saturate_ir(accumulator, i, lm, &flags);
    }

    /* RGBC modulation followed by far-color interpolation. */
    for (i = 0u; i < 3u; ++i) {
        int64_t base = (int64_t)channels[i] * color_ir[i] * 16;
        int64_t far = (int64_t)(int32_t)gte->control[21u + i] * 4096;
        int32_t difference;
        base = gte_wrap_mac(base, i, &flags);
        difference = gte_saturate_ir(
            gte_shift_mac(far - base, shift), i, false, &flags);
        mac[i] = base + (int64_t)ir0 * difference;
        mac[i] = gte_wrap_mac(mac[i], i, &flags);
        mac[i] = gte_shift_mac(mac[i], shift);
        gte->data[25u + i] = (uint32_t)mac[i];
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            mac[i], i, lm, &flags);
    }

    rgb |= gte_color_channel(mac[0], 0u, &flags) |
           (gte_color_channel(mac[1], 1u, &flags) << 8u) |
           (gte_color_channel(mac[2], 2u, &flags) << 16u);
    gte_push_rgb(gte, rgb);
    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_ncds(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t normal[3], light[3], color_ir[3];
    const uint32_t channels[3] = {
        gte->data[6] & 0xffu,
        (gte->data[6] >> 8u) & 0xffu,
        (gte->data[6] >> 16u) & 0xffu
    };
    int32_t ir0 = gte_signed16(gte->data[8]);
    int64_t mac[3];
    uint32_t flags = 0u;
    uint32_t rgb = gte->data[6] & 0xff000000u;
    unsigned i, j;

    normal[0] = gte_signed16(gte->data[0]);
    normal[1] = gte_signed16(gte->data[0] >> 16u);
    normal[2] = gte_signed16(gte->data[1]);

    /* Stage 1: light matrix times normal. */
    for (i = 0u; i < 3u; ++i) {
        int64_t accumulator = 0;
        for (j = 0u; j < 3u; ++j) {
            accumulator += (int64_t)gte_matrix_element(gte, 1u, i, j) *
                           normal[j];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
        }
        light[i] = gte_saturate_ir(gte_shift_mac(accumulator, shift),
                                   i, lm, &flags);
    }

    /* Stage 2: background plus color matrix. */
    for (i = 0u; i < 3u; ++i) {
        int64_t accumulator = (int64_t)(int32_t)gte->control[13u + i] * 4096;
        accumulator = gte_wrap_mac(accumulator, i, &flags);
        for (j = 0u; j < 3u; ++j) {
            accumulator += (int64_t)gte_matrix_element(gte, 2u, i, j) *
                           light[j];
            accumulator = gte_wrap_mac(accumulator, i, &flags);
        }
        accumulator = gte_shift_mac(accumulator, shift);
        color_ir[i] = gte_saturate_ir(accumulator, i, lm, &flags);
    }

    /* Stage 3: modulate the color, then interpolate toward far color. */
    for (i = 0u; i < 3u; ++i) {
        int64_t base = (int64_t)channels[i] * color_ir[i] * 16;
        int64_t far = (int64_t)(int32_t)gte->control[21u + i] * 4096;
        int32_t difference;
        base = gte_wrap_mac(base, i, &flags);
        difference = gte_saturate_ir(
            gte_shift_mac(far - base, shift), i, false, &flags);
        mac[i] = base + (int64_t)ir0 * difference;
        mac[i] = gte_wrap_mac(mac[i], i, &flags);
        mac[i] = gte_shift_mac(mac[i], shift);
        gte->data[25u + i] = (uint32_t)mac[i];
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            mac[i], i, lm, &flags);
    }

    rgb |= gte_color_channel(mac[0], 0u, &flags) |
           (gte_color_channel(mac[1], 1u, &flags) << 8u) |
           (gte_color_channel(mac[2], 2u, &flags) << 16u);
    gte_push_rgb(gte, rgb);
    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_ncdt(PsxGte *gte, uint32_t instruction)
{
    uint32_t saved_v0 = gte->data[0];
    uint32_t saved_v0z = gte->data[1];
    uint32_t accumulated_flags = 0u;
    unsigned vertex;

    for (vertex = 0u; vertex < 3u; ++vertex) {
        uint32_t flags;
        gte->data[0] = gte->data[vertex * 2u];
        gte->data[1] = gte->data[vertex * 2u + 1u];
        gte_execute_ncds(gte, instruction);
        flags = gte->control[31];
        accumulated_flags |= flags & 0x7fffffffu;
    }

    gte->data[0] = saved_v0;
    gte->data[1] = saved_v0z;
    if (accumulated_flags & 0x7f87e000u)
        accumulated_flags |= 0x80000000u;
    gte->control[31] = accumulated_flags;
}

static void gte_execute_nct(PsxGte *gte, uint32_t instruction)
{
    uint32_t saved_v0 = gte->data[0];
    uint32_t saved_v0z = gte->data[1];
    uint32_t accumulated_flags = 0u;
    unsigned vertex;

    /* NCT applies the NCS lighting/color pipeline to V0, V1 and V2. */
    for (vertex = 0u; vertex < 3u; ++vertex) {
        uint32_t flags;
        gte->data[0] = gte->data[vertex * 2u];
        gte->data[1] = gte->data[vertex * 2u + 1u];
        gte_execute_ncs(gte, instruction);
        flags = gte->control[31];
        accumulated_flags |= flags & 0x7fffffffu;
    }

    gte->data[0] = saved_v0;
    gte->data[1] = saved_v0z;
    if (accumulated_flags & 0x7f87e000u)
        accumulated_flags |= 0x80000000u;
    gte->control[31] = accumulated_flags;
}

static void gte_execute_ncct(PsxGte *gte, uint32_t instruction)
{
    uint32_t saved_v0 = gte->data[0];
    uint32_t saved_v0z = gte->data[1];
    uint32_t accumulated_flags = 0u;
    unsigned vertex;

    /* NCCT applies the complete NCCS pipeline to V0, V1 and V2. */
    for (vertex = 0u; vertex < 3u; ++vertex) {
        uint32_t flags;
        gte->data[0] = gte->data[vertex * 2u];
        gte->data[1] = gte->data[vertex * 2u + 1u];
        gte_execute_nccs(gte, instruction);
        flags = gte->control[31];
        accumulated_flags |= flags & 0x7fffffffu;
    }

    gte->data[0] = saved_v0;
    gte->data[1] = saved_v0z;
    if (accumulated_flags & 0x7f87e000u)
        accumulated_flags |= 0x80000000u;
    gte->control[31] = accumulated_flags;
}

static void gte_execute_gpl(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t ir0 = gte_signed16(gte->data[8]);
    uint32_t flags = 0u, rgb = gte->data[6] & 0xff000000u;
    unsigned i;

    for (i = 0u; i < 3u; ++i) {
        int32_t ir = gte_signed16(gte->data[9u + i]);
        int32_t previous_mac = (int32_t)gte->data[25u + i];
        int64_t mac = ((int64_t)previous_mac * (INT64_C(1) << shift)) +
                      ((int64_t)ir0 * ir);
        int64_t result;

        mac = gte_wrap_mac(mac, i, &flags);
        result = gte_shift_mac(mac, shift);
        gte->data[25u + i] = (uint32_t)result;
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            result, i, lm, &flags);
        rgb |= gte_color_channel(result, i, &flags) << (8u * i);
    }
    gte_push_rgb(gte, rgb);

    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_gpf(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t ir0 = gte_signed16(gte->data[8]);
    uint32_t flags = 0u, rgb = gte->data[6] & 0xff000000u;
    unsigned i;

    if (!PSX_GTE_NO_FAST && shift != 0u) {                      /* un produit 16x16 divise par 4096 ne deborde jamais, seul IR peut saturer */
        int32_t o[3];
        for (i = 0u; i < 3u; ++i) o[i] = (ir0 * gte_signed16(gte->data[9u + i])) >> 12;
        gte->data[25] = (uint32_t)o[0]; gte->data[26] = (uint32_t)o[1]; gte->data[27] = (uint32_t)o[2];
        rgb |= gte_color_channel(o[0], 0u, &flags) | gte_color_channel(o[1], 1u, &flags) << 8u | gte_color_channel(o[2], 2u, &flags) << 16u;
        gte_push_rgb(gte, rgb);
        flags |= gte_clamp3(o, lm ? 0 : -32768);
        gte->data[9] = (uint32_t)o[0]; gte->data[10] = (uint32_t)o[1]; gte->data[11] = (uint32_t)o[2];
        if (flags & 0x7f87e000u) flags |= 0x80000000u;
        gte->control[31] = flags;
        return;
    }
    for (i = 0u; i < 3u; ++i) {
        int32_t ir = gte_signed16(gte->data[9u + i]);
        int64_t mac = (int64_t)ir0 * ir;
        int64_t result;

        mac = gte_wrap_mac(mac, i, &flags);
        result = gte_shift_mac(mac, shift);
        gte->data[25u + i] = (uint32_t)result;
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            result, i, lm, &flags);
        rgb |= gte_color_channel(result, i, &flags) << (8u * i);
    }
    gte_push_rgb(gte, rgb);

    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_op(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    int32_t ir1 = gte_signed16(gte->data[9]);
    int32_t ir2 = gte_signed16(gte->data[10]);
    int32_t ir3 = gte_signed16(gte->data[11]);
    int32_t d1 = gte_matrix_element(gte, 0u, 0u, 0u);
    int32_t d2 = gte_matrix_element(gte, 0u, 1u, 1u);
    int32_t d3 = gte_matrix_element(gte, 0u, 2u, 2u);
    int64_t mac[3];
    uint32_t flags = 0u;
    unsigned i;

    mac[0] = (int64_t)ir3 * d2 - (int64_t)ir2 * d3;
    mac[1] = (int64_t)ir1 * d3 - (int64_t)ir3 * d1;
    mac[2] = (int64_t)ir2 * d1 - (int64_t)ir1 * d2;

    for (i = 0u; i < 3u; ++i) {
        int64_t result;
        mac[i] = gte_wrap_mac(mac[i], i, &flags);
        result = gte_shift_mac(mac[i], shift);
        gte->data[25u + i] = (uint32_t)result;
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            result, i, lm, &flags);
    }

    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_sqr(PsxGte *gte, uint32_t instruction)
{
    unsigned shift = (instruction & (1u << 19u)) ? 12u : 0u;
    bool lm = (instruction & (1u << 10u)) != 0u;
    uint32_t flags = 0u;
    unsigned i;

    for (i = 0u; i < 3u; ++i) {
        int32_t ir = gte_signed16(gte->data[9u + i]);
        int64_t mac = (int64_t)ir * ir;
        int64_t result;

        mac = gte_wrap_mac(mac, i, &flags);
        result = gte_shift_mac(mac, shift);
        gte->data[25u + i] = (uint32_t)result;
        gte->data[9u + i] = (uint32_t)gte_saturate_ir(
            result, i, lm, &flags);
    }

    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_avsz(PsxGte *gte, bool four)
{
    unsigned first = four ? 16u : 17u;
    unsigned count = four ? 4u : 3u;
    int64_t sum = 0;
    int64_t mac0;
    int64_t otz;
    uint32_t flags = 0u;
    unsigned i;

    for (i = 0u; i < count; ++i)
        sum += (int64_t)(gte->data[first + i] & 0xffffu);

    mac0 = sum * (int16_t)gte->control[four ? 30u : 29u];
    gte_check_mac0_overflow(mac0, &flags);
    gte->data[24] = (uint32_t)mac0;

    otz = gte_shift_mac(mac0, 12u);
    if (otz < 0) {
        flags |= 1u << 18u;
        otz = 0;
    } else if (otz > 0xffff) {
        flags |= 1u << 18u;
        otz = 0xffff;
    }
    gte->data[7] = (uint32_t)otz;

    if (flags & 0x7f87e000u) flags |= 0x80000000u;
    gte->control[31] = flags;
}

static void gte_execute_nclip(PsxGte *gte, uint32_t instruction)
{
    int64_t x0, y0, x1, y1, x2, y2, area;
    uint32_t flags = 0u;
    (void)instruction;
    {                                             /* coordonnees d'ecran habituelles (-1024..1023) : 32 bits suffisent */
        const uint32_t p0 = gte->data[12], p1 = gte->data[13], p2 = gte->data[14];
        const int32_t ax = (int16_t)p0, ay = (int32_t)p0 >> 16, bx = (int16_t)p1, by = (int32_t)p1 >> 16, cx = (int16_t)p2, cy = (int32_t)p2 >> 16;
        if ((((uint32_t)(ax + 1024) | (uint32_t)(ay + 1024) | (uint32_t)(bx + 1024) | (uint32_t)(by + 1024) | (uint32_t)(cx + 1024) |
              (uint32_t)(cy + 1024)) & ~2047u) == 0u) {
            gte->data[24] = (uint32_t)((bx - ax) * (cy - ay) - (cx - ax) * (by - ay));
            gte->control[31] = 0u;
            return;
        }
    }

    /* SXY registers pack signed SX in bits 0..15 and SY in bits 16..31. */
    x0 = gte_signed16(gte->data[12]);
    y0 = gte_signed16(gte->data[12] >> 16);
    x1 = gte_signed16(gte->data[13]);
    y1 = gte_signed16(gte->data[13] >> 16);
    x2 = gte_signed16(gte->data[14]);
    y2 = gte_signed16(gte->data[14] >> 16);

    /* Signed screen-space triangle area. Keep the intermediate wide so
     * overflow is detected before MAC0 is reduced to its 32-bit register. */
    area = x0 * (y1 - y2) + x1 * (y2 - y0) + x2 * (y0 - y1);
    gte->data[24] = (uint32_t)area;

    if (area > INT32_MAX) flags |= 1u << 16;
    if (area < INT32_MIN) flags |= 1u << 15;
    if (flags != 0u) flags |= 1u << 31;
    gte->control[31] = flags;
}

static void gte_execute_rtps_one(PsxGte *gte, uint32_t instruction)
{
    uint32_t accumulated_flags = 0u;
#ifdef GTE_FPU
    if (gte->immediate && (instruction & ((1u << 19) | (1u << 10))) == (1u << 19)) {
        if (gte->fp_state == 0u) gte_fp_load(gte);
        if (gte->fp_state == 1u && gte_rtps_fpu(gte, 0u, true, &accumulated_flags)) return;
    }
#endif
    if (gte_rtps_can_be_fast(gte, instruction)) gte_execute_rtps_fast(gte, instruction, 0u, true, &accumulated_flags);
    else gte_execute_rtps(gte, instruction, 0u, true, &accumulated_flags);
}

static void gte_execute_dpcs(PsxGte *gte, uint32_t instruction) { gte_execute_interpolate(gte, instruction, true, gte->data[6], NULL); }
static void gte_execute_intpl(PsxGte *gte, uint32_t instruction) { gte_execute_interpolate(gte, instruction, false, 0u, NULL); }
static void gte_execute_avsz3(PsxGte *gte, uint32_t instruction) { (void)instruction; gte_execute_avsz(gte, false); }
static void gte_execute_avsz4(PsxGte *gte, uint32_t instruction) { (void)instruction; gte_execute_avsz(gte, true); }

PsxGteOperation psx_gte_operation(uint32_t instruction)
{
    switch (instruction & 0x3fu) {
    case 0x01u: return gte_execute_rtps_one;
    case 0x06u: return gte_execute_nclip;
    case 0x0cu: return gte_execute_op;
    case 0x10u: return gte_execute_dpcs;
    case 0x11u: return gte_execute_intpl;
    case 0x12u: return gte_mvmva_special(instruction);
    case 0x13u: return gte_execute_ncds;
    case 0x14u: return gte_execute_cdp;
    case 0x16u: return gte_execute_ncdt;
    case 0x1bu: return !PSX_GTE_NO_FAST && (instruction & 0x80400u) == 0x80400u ? gte_nccs_usual : gte_execute_nccs;
    case 0x1cu: return gte_execute_cc;
    case 0x1eu: return gte_execute_ncs;
    case 0x20u: return gte_execute_nct;
    case 0x28u: return gte_execute_sqr;
    case 0x29u: return gte_execute_dcpl;
    case 0x2au: return gte_execute_dpct;
    case 0x2du: return gte_execute_avsz3;
    case 0x2eu: return gte_execute_avsz4;
    case 0x30u: return gte_execute_rtpt;
    case 0x3du: return gte_execute_gpf;
    case 0x3eu: return gte_execute_gpl;
    case 0x3fu: return gte_execute_ncct;
    default: return NULL;
    }
}

static bool gte_execute_immediate(PsxGte *gte, uint32_t instruction)
{
    const PsxGteOperation operation = psx_gte_operation(instruction);
    if (!gte || !operation) return false;
    operation(gte, instruction);
    return true;
}

/* Latencies use the documented PSX-SPX clock counts. The command issue
 * cycle is consumed by the CPU instruction itself; busy_cycles therefore
 * stores the remaining clocks after issue.
 */
uint8_t psx_gte_command_cycles(uint32_t instruction)
{
    switch (instruction & 0x3fu) {
    case 0x01u: return 15u; /* RTPS */
    case 0x06u: return 8u;  /* NCLIP */
    case 0x0cu: return 6u;  /* OP */
    case 0x10u: case 0x11u: case 0x12u: return 8u; /* DPCS, INTPL, MVMVA */
    case 0x13u: return 19u; /* NCDS */
    case 0x14u: return 13u; /* CDP */
    case 0x16u: return 44u; /* NCDT */
    case 0x1bu: return 17u; /* NCCS */
    case 0x1cu: return 11u; /* CC */
    case 0x1eu: return 14u; /* NCS */
    case 0x20u: return 30u; /* NCT */
    case 0x28u: return 5u;  /* SQR */
    case 0x29u: return 8u;  /* DCPL */
    case 0x2au: return 17u; /* DPCT */
    case 0x2du: return 5u;  /* AVSZ3 */
    case 0x2eu: return 6u;  /* AVSZ4 */
    case 0x30u: return 23u; /* RTPT */
    case 0x3du: case 0x3eu: return 5u; /* GPF, GPL */
    case 0x3fu: return 39u; /* NCCT */
    default: return 0u;
    }
}

bool psx_gte_execute(PsxGte *gte, uint32_t instruction)
{
    return gte_execute_immediate(gte, instruction);
}

bool psx_gte_issue(PsxGte *gte, uint32_t instruction)
{
    PsxGte result;
    uint8_t cycles;
    if (!gte || gte->busy_cycles != 0u || gte->pending) return false;
    cycles = psx_gte_command_cycles(instruction);
    if (cycles == 0u) return false;
    if (gte->immediate) return gte_execute_immediate(gte, instruction);

    result = *gte;
    result.busy_cycles = 0u;
    result.pending = false;
    if (!gte_execute_immediate(&result, instruction)) return false;

    memcpy(gte->pending_data, result.data, sizeof(gte->pending_data));
    memcpy(gte->pending_control, result.control,
           sizeof(gte->pending_control));
    gte->pending = true;
    gte->busy_cycles = (uint8_t)(cycles - 1u);
    if (gte->busy_cycles == 0u) {
        memcpy(gte->data, gte->pending_data, sizeof(gte->data));
        memcpy(gte->control, gte->pending_control, sizeof(gte->control));
    gte->fp_state = 0u;
        gte->fp_state = 0u;
        gte->pending = false;
    }
    return true;
}

void psx_gte_advance_cycles(PsxGte *gte, uint32_t cycles)
{
    if (!gte || !gte->pending || gte->busy_cycles == 0u || cycles == 0u)
        return;
    if (cycles < gte->busy_cycles) {
        gte->busy_cycles = (uint8_t)(gte->busy_cycles - cycles);
        return;
    }
    memcpy(gte->data, gte->pending_data, sizeof(gte->data));
    memcpy(gte->control, gte->pending_control, sizeof(gte->control));
    gte->busy_cycles = 0u;
    gte->pending = false;
}

uint8_t psx_gte_busy_cycles(const PsxGte *gte)
{
    return gte ? gte->busy_cycles : 0u;
}

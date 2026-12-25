#include "dreampsx/mdec.h"
#include <string.h>

static const uint8_t zigzag_to_natural[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

void psx_mdec_reset(PsxMdec *mdec)
{
    if (!mdec) return;
    mdec->command = 0u;
    mdec->words_left = 0u;
    mdec->table_pos = 0u;
    mdec->status_bits = 0u;
    mdec->enable_in = mdec->enable_out = false;
    mdec->half_ready = false;
    mdec->fifo_read = mdec->fifo_count = 0u;
    mdec->dma_in_active = mdec->dma_out_active = false;
    mdec->block = 0u;
    mdec->pos = -1;
    mdec->out_pos = mdec->out_len = 0u;
    mdec->budget = 0u;
}

/* ------------------------------------------------------------------------------------------------ */
/* Entree */

static bool take_word(PsxMdec *m, const PsxMemory *memory, uint32_t *value)
{
    if (m->fifo_count != 0u) {
        *value = m->fifo[m->fifo_read];
        m->fifo_read = (m->fifo_read + 1u) % PSX_MDEC_FIFO_WORDS;
        m->fifo_count--;
        return true;
    }
    if (m->dma_in_active && m->dma_in_words != 0u) {
        *value = *(const uint32_t *)(const void *)(memory->ram + (m->dma_in_addr & (PSX_RAM_SIZE - 4u)));
        m->dma_in_addr += 4u;
        m->dma_in_words--;
        return true;
    }
    return false;
}

static bool take_half(PsxMdec *m, const PsxMemory *memory, uint32_t *value)
{
    if (m->half_ready) { m->half_ready = false; *value = m->word >> 16u; return true; }
    if (m->words_left == 0u || !take_word(m, memory, &m->word)) return false;
    m->words_left--;
    m->half_ready = true;
    *value = m->word & 0xffffu;
    return true;
}

/* ------------------------------------------------------------------------------------------------ */
/* Transformee inverse 8x8, entiers 32 bits (Loeffler, Ligtenberg et Moschytz, 12 multiplications par ligne) */

#define FIX(x) ((int32_t)((x) * 8192.0 + 0.5))
#define PASS1 2

static inline void idct_1d(int32_t s0, int32_t s1, int32_t s2, int32_t s3, int32_t s4, int32_t s5, int32_t s6, int32_t s7, int32_t *o)
{
    int32_t z1 = (s2 + s6) * FIX(0.541196100);
    const int32_t t2 = z1 - s6 * FIX(1.847759065), t3 = z1 + s2 * FIX(0.765366865);
    const int32_t t0 = (s0 + s4) * 8192, t1 = (s0 - s4) * 8192;
    const int32_t a0 = t0 + t3, a3 = t0 - t3, a1 = t1 + t2, a2 = t1 - t2;
    int32_t b0 = s7, b1 = s5, b2 = s3, b3 = s1, z2, z3, z4, z5;
    z1 = b0 + b3; z2 = b1 + b2; z3 = b0 + b2; z4 = b1 + b3;
    z5 = (z3 + z4) * FIX(1.175875602);
    b0 *= FIX(0.298631336); b1 *= FIX(2.053119869); b2 *= FIX(3.072711026); b3 *= FIX(1.501321110);
    z1 *= -FIX(0.899976223); z2 *= -FIX(2.562915447);
    z3 = z3 * -FIX(1.961570560) + z5; z4 = z4 * -FIX(0.390180644) + z5;
    b0 += z1 + z3; b1 += z2 + z4; b2 += z2 + z3; b3 += z1 + z4;
    o[0] = a0 + b3; o[7] = a0 - b3; o[1] = a1 + b2; o[6] = a1 - b2;
    o[2] = a2 + b1; o[5] = a2 - b1; o[3] = a3 + b0; o[4] = a3 - b0;
}

static inline int clamp8(int32_t v) { return v < -128 ? -128 : v > 127 ? 127 : (int)v; }

static void idct(int16_t *c, unsigned highest)
{
    int32_t w[64], o[8];
    if (highest == 0u) {                                   /* composante continue seule : bloc uni */
        const int16_t v = (int16_t)clamp8((c[0] + 4) >> 3);
        for (unsigned i = 0u; i < 64u; ++i) c[i] = v;
        return;
    }
    for (unsigned x = 0u; x < 8u; ++x) {                   /* colonnes */
        const int16_t *p = c + x;
        if ((p[8] | p[16] | p[24] | p[32] | p[40] | p[48] | p[56]) == 0) {
            const int32_t v = (int32_t)p[0] * (1 << PASS1);
            for (unsigned y = 0u; y < 8u; ++y) w[y * 8u + x] = v;
            continue;
        }
        idct_1d(p[0], p[8], p[16], p[24], p[32], p[40], p[48], p[56], o);
        for (unsigned y = 0u; y < 8u; ++y) w[y * 8u + x] = (o[y] + (1 << (12 - PASS1))) >> (13 - PASS1);
    }
    for (unsigned y = 0u; y < 8u; ++y) {                   /* lignes */
        const int32_t *p = w + y * 8u;
        idct_1d(p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], o);
        for (unsigned x = 0u; x < 8u; ++x) c[y * 8u + x] = (int16_t)clamp8((o[x] + (1 << (15 + PASS1))) >> (16 + PASS1));
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* Decompression d'un bloc. Vrai quand il est complet, faux s'il manque des donnees (reprise possible). */

static inline int32_t signed10(uint32_t v) { return (int32_t)(v << 22) >> 22; }

static bool read_block(PsxMdec *m, const PsxMemory *memory, unsigned block, const uint8_t *qt)
{
    int16_t *const c = m->coef[block];
    uint32_t n;
    if (m->pos < 0) {
        do { if (!take_half(m, memory, &n)) return false; } while (n == 0xfe00u);      /* bourrage */
        memset(c, 0, 64u * sizeof *c);
        m->q = n >> 10u;
        m->highest = 0u;
        c[0] = (int16_t)(m->q == 0u ? signed10(n & 0x3ffu) * 2 : signed10(n & 0x3ffu) * qt[0]);
        m->pos = 0;
    }
    for (;;) {
        int32_t v;
        if (!take_half(m, memory, &n)) return false;
        m->pos += (int)(n >> 10u) + 1;
        if (m->pos > 63) break;
        v = signed10(n & 0x3ffu);
        if (m->q == 0u) v *= 2;
        else {
            v = (v * qt[m->pos] * (int32_t)m->q + 4) >> 3;
            if (v < -1024) v = -1024; else if (v > 1023) v = 1023;
        }
        c[m->q == 0u ? (unsigned)m->pos : zigzag_to_natural[m->pos]] = (int16_t)v;
        if (v != 0) m->highest = (unsigned)m->pos;
        if (m->pos == 63) break;
    }
    m->pos = -1;
    idct(c, m->highest);
    return true;
}

static void emit_color(PsxMdec *m)
{
    const bool rgb15 = (m->command & (3u << 27u)) == (3u << 27u);
    const uint32_t flip = (m->command & (1u << 26u)) ? 0u : 0x80u;
    const uint32_t top = (m->command & (1u << 25u)) ? 0x8000u : 0u;
    uint16_t *const o16 = (uint16_t *)(void *)m->out;
    uint8_t *const o24 = (uint8_t *)(void *)m->out;
    for (unsigned cy = 0u; cy < 8u; ++cy)
        for (unsigned cx = 0u; cx < 8u; ++cx) {
            const int32_t cr = m->coef[0][cy * 8u + cx], cb = m->coef[1][cy * 8u + cx];
            const int32_t r = (cr * 359) >> 8, g = -((cb * 88 + cr * 183) >> 8), b = (cb * 454) >> 8;
            const int16_t *y = &m->coef[2u + (cy >> 2u) * 2u + (cx >> 2u)][(cy & 3u) * 16u + (cx & 3u) * 2u];
            const unsigned at = cy * 32u + cx * 2u;
            static const uint8_t yo[4] = { 0, 1, 8, 9 }, po[4] = { 0, 1, 16, 17 };
            for (unsigned k = 0u; k < 4u; ++k) {
                const int32_t l = y[yo[k]];
                const uint32_t R = ((uint32_t)clamp8(l + r) & 0xffu) ^ flip, G = ((uint32_t)clamp8(l + g) & 0xffu) ^ flip, B = ((uint32_t)clamp8(l + b) & 0xffu) ^ flip;
                const unsigned p = at + po[k];
                if (rgb15) o16[p] = (uint16_t)(top | (R >> 3u) | ((G >> 3u) << 5u) | ((B >> 3u) << 10u));
                else { o24[p * 3u] = (uint8_t)R; o24[p * 3u + 1u] = (uint8_t)G; o24[p * 3u + 2u] = (uint8_t)B; }
            }
        }
    m->out_len = rgb15 ? 128u : 192u;
}

static void emit_mono(PsxMdec *m)
{
    const uint32_t flip = (m->command & (1u << 26u)) ? 0u : 0x80u;
    uint8_t *const o = (uint8_t *)(void *)m->out;
    if (((m->command >> 27u) & 3u) == 0u) {
        for (unsigned i = 0u; i < 32u; ++i)
            o[i] = (uint8_t)(((((uint32_t)m->coef[0][i * 2u] & 0xffu) ^ flip) >> 4u) | ((((uint32_t)m->coef[0][i * 2u + 1u] & 0xffu) ^ flip) & 0xf0u));
        m->out_len = 8u;
    } else {
        for (unsigned i = 0u; i < 64u; ++i) o[i] = (uint8_t)(((uint32_t)m->coef[0][i] & 0xffu) ^ flip);
        m->out_len = 16u;
    }
}

/* Consomme l'entree : tables tout de suite, un macrobloc a la fois pour les images (tant que la sortie est vide). */
static void run(PsxMdec *m, const PsxMemory *memory)
{
    uint32_t w;
    for (;;) {
        if (m->command == 0u) {
            if (!take_word(m, memory, &w)) return;
            m->status_bits = (w >> 25u) & 15u;
            m->command = w;
            m->table_pos = 0u;
            switch (w >> 29u) {
            case 1u: m->words_left = w & 0xffffu; m->block = 0u; m->pos = -1; m->half_ready = false; break;
            case 2u: m->words_left = (w & 1u) ? 32u : 16u; break;
            case 3u: m->words_left = 32u; break;
            default: m->words_left = 0u; break;
            }
            if (m->words_left == 0u) { m->command = 0u; continue; }
        }
        if ((m->command >> 29u) != 1u) {
            while (m->words_left != 0u) {
                if (!take_word(m, memory, &w)) return;
                m->words_left--;
                if ((m->command >> 29u) == 2u) {
                    for (unsigned k = 0u; k < 4u; ++k) m->quant[(m->table_pos >> 6u) & 1u][m->table_pos & 63u] = (uint8_t)(w >> (k * 8u)), m->table_pos++;
                } else {
                    for (unsigned k = 0u; k < 2u; ++k) m->scale[m->table_pos++ & 63u] = (int16_t)(w >> (k * 16u));
                }
            }
            m->command = 0u;
            continue;
        }
        if (m->out_pos < m->out_len) return;
        {
            const bool color = (m->command & (1u << 28u)) != 0u;
            const uint32_t cost = PSX_MDEC_BLOCK_CYCLES * (color ? 6u : 1u);
            if (m->budget < cost) return;
            if (color) {
                while (m->block < 6u) {
                    if (!read_block(m, memory, m->block, m->quant[m->block < 2u ? 1 : 0])) goto starved;
                    m->block++;
                }
            } else if (!read_block(m, memory, 0u, m->quant[0])) goto starved;
            m->block = 0u;
            m->budget -= cost;
            m->out_pos = 0u;
            if (color) emit_color(m); else emit_mono(m);
            m->macroblocks++;
            return;
        }
starved:
        if (m->words_left != 0u || m->half_ready) return;      /* la suite viendra */
        m->command = 0u;                                       /* image terminee (le bourrage final est consomme) */
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* DMA */

static uint32_t dma_words(const PsxDmaChannel *c)
{
    const uint32_t size = c->bcr & 0xffffu, count = c->bcr >> 16u;
    if (((c->chcr >> 9u) & 3u) == 0u) return size ? size : 0x10000u;
    return (size ? size : 0x10000u) * (count ? count : 0x10000u);
}

static void finish(PsxDmaController *dma, unsigned channel, uint32_t address)
{
    dma->channel[channel].madr = address & 0x00fffffcu;
    dma->channel[channel].bcr &= 0xffffu;
    (void)psx_dma_complete_channel(dma, channel);
}

bool psx_mdec_service(PsxMdec *m, PsxDmaController *dma, PsxMemory *memory, uint32_t cycles)
{
    bool ended = false;
    const uint32_t c0 = dma->channel[0].chcr, c1 = dma->channel[1].chcr;
    if (!(c0 & (1u << 24u))) m->dma_in_active = false;
    else if (!m->dma_in_active && psx_dma_channel_enabled(dma, 0u) && m->enable_in) {
        m->dma_in_active = true; m->dma_in_addr = dma->channel[0].madr; m->dma_in_words = dma_words(&dma->channel[0]);
    }
    if (!(c1 & (1u << 24u))) m->dma_out_active = false;
    else if (!m->dma_out_active && psx_dma_channel_enabled(dma, 1u) && m->enable_out) {
        m->dma_out_active = true; m->dma_out_addr = dma->channel[1].madr; m->dma_out_words = dma_words(&dma->channel[1]);
    }
    m->budget += cycles;
    if (m->budget > 65536u) m->budget = 65536u;
    for (;;) {
        run(m, memory);
        if (!m->dma_out_active || m->out_pos >= m->out_len) break;
        while (m->out_pos < m->out_len && m->dma_out_words != 0u) {
            (void)psx_memory_write32(memory, m->dma_out_addr & (PSX_RAM_SIZE - 4u), m->out[m->out_pos++]);
            m->dma_out_addr += 4u;
            m->dma_out_words--;
        }
        if (m->dma_out_words == 0u) { m->dma_out_active = false; finish(dma, 1u, m->dma_out_addr); ended = true; break; }
    }
    if (m->dma_in_active && m->dma_in_words == 0u) { m->dma_in_active = false; finish(dma, 0u, m->dma_in_addr); ended = true; }
    if (!m->dma_out_active && m->out_pos < m->out_len && m->budget > PSX_MDEC_BLOCK_CYCLES * 6u) m->budget = PSX_MDEC_BLOCK_CYCLES * 6u;
    return ended;
}

/* ------------------------------------------------------------------------------------------------ */
/* Registres */

uint32_t psx_mdec_read_status(const PsxMdec *m, const PsxDmaController *dma)
{
    static const uint8_t current[6] = { 4, 5, 0, 1, 2, 3 };
    uint32_t s = (m->status_bits << 23u) | ((m->words_left - 1u) & 0xffffu) | ((uint32_t)current[m->block < 6u ? m->block : 0u] << 16u);
    const bool out = m->out_pos < m->out_len;
    (void)dma;
    if (!out) s |= 1u << 31u;
    if (m->fifo_count >= 32u) s |= 1u << 30u;
    if (m->command != 0u || out) s |= 1u << 29u;
    if (m->enable_in && m->fifo_count < 32u) s |= 1u << 28u;
    if (m->enable_out && out) s |= 1u << 27u;
    return s;
}

uint32_t psx_mdec_read_data(PsxMdec *m, PsxDmaController *dma, PsxMemory *memory)
{
    uint32_t v = 0u;
    if (m->out_pos < m->out_len) v = m->out[m->out_pos++];
    (void)psx_mdec_service(m, dma, memory, 0u);
    return v;
}

void psx_mdec_write_control(PsxMdec *m, uint32_t value)
{
    if (value & (1u << 31u)) psx_mdec_reset(m);
    m->enable_in = (value & (1u << 30u)) != 0u;
    m->enable_out = (value & (1u << 29u)) != 0u;
}

void psx_mdec_write_data(PsxMdec *m, PsxDmaController *dma, PsxMemory *memory, uint32_t value)
{
    if (m->fifo_count < PSX_MDEC_FIFO_WORDS) {
        m->fifo[(m->fifo_read + m->fifo_count) % PSX_MDEC_FIFO_WORDS] = value;
        m->fifo_count++;
    }
    (void)psx_mdec_service(m, dma, memory, 0u);
}

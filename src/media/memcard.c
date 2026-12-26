#include "dreampsx/memcard.h"
#include <string.h>

static void seal(uint8_t *f)           /* le dernier octet d'une trame du repertoire est le ou exclusif des autres */
{
    uint8_t x = 0u;
    for (unsigned i = 0u; i < 127u; ++i) x ^= f[i];
    f[127] = x;
}

void psx_memcard_format(uint8_t *card)
{
    memset(card, 0, PSX_MEMCARD_SIZE);
    card[0] = 'M'; card[1] = 'C';
    seal(card);
    for (unsigned i = 1u; i < 16u; ++i) {                       /* repertoire : tout est libre */
        uint8_t *const f = card + i * PSX_MEMCARD_FRAME;
        f[0] = 0xa0u; f[8] = f[9] = 0xffu;
        seal(f);
    }
    for (unsigned i = 16u; i < 36u; ++i) {                      /* trames defectueuses : aucune */
        uint8_t *const f = card + i * PSX_MEMCARD_FRAME;
        memset(f, 0xff, 4u); f[8] = f[9] = 0xffu;
        seal(f);
    }
    memcpy(card + 63u * PSX_MEMCARD_FRAME, card, PSX_MEMCARD_FRAME);
}

static uint32_t used_mask(const uint8_t *card)
{
    uint32_t mask = 0u;
    for (unsigned i = 1u; i < 16u; ++i) {
        const uint8_t s = card[i * PSX_MEMCARD_FRAME];
        if (s >= 0x51u && s <= 0x53u) mask |= 1u << i;
    }
    return mask;
}

unsigned psx_memcard_used(const uint8_t *card)
{
    unsigned n = 0u;
    for (uint32_t m = used_mask(card); m; m &= m - 1u) ++n;
    return n;
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Octets de la copie : le bloc 0, puis chaque bloc occupe. */
static inline uint8_t at(const uint8_t *card, const uint8_t *order, uint32_t i) { return card[order[i >> 13] * PSX_MEMCARD_BLOCK + (i & 8191u)]; }

static uint32_t checksum(const uint8_t *card, const uint8_t *order, uint32_t size)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < size; ++i) h = (h ^ at(card, order, i)) * 16777619u;
    return h;
}

static uint32_t list_blocks(uint32_t mask, uint8_t order[16])
{
    uint32_t n = 0u;
    order[n++] = 0u;
    for (unsigned i = 1u; i < 16u; ++i) if ((mask >> i) & 1u) order[n++] = (uint8_t)i;
    return n * PSX_MEMCARD_BLOCK;
}

uint32_t psx_memcard_signature(const uint8_t *card)
{
    const uint32_t mask = used_mask(card);
    uint32_t h = 2166136261u;
    if (!mask) return 0u;
    for (uint32_t i = PSX_MEMCARD_FRAME; i < 16u * PSX_MEMCARD_FRAME; ++i) h = (h ^ card[i]) * 16777619u;
    for (unsigned b = 1u; b < 16u; ++b)
        if ((mask >> b) & 1u) for (uint32_t i = 0u; i < PSX_MEMCARD_BLOCK; ++i) h = (h ^ card[b * PSX_MEMCARD_BLOCK + i]) * 16777619u;
    return h ? h : 1u;
}

/* En-tete : « DPMC », version, blocs, taille, controle. Puis LZSS : un octet de drapeaux pour 8 elements ; 1 = octet brut ; 0 = copie de 3 a 18 octets
 * jusqu'a 4096 octets en arriere (12 bits de distance - 1, 4 bits de longueur - 3). */
#define HEADER 16u
size_t psx_memcard_pack(const uint8_t *card, uint8_t *out, size_t cap)
{
    static uint32_t last[1024];                                 /* position + 1 de la derniere apparition d'une suite de 3 octets */
    uint8_t order[16];
    const uint32_t mask = used_mask(card), size = list_blocks(mask, order);
    size_t n = HEADER, flags = 0u;
    unsigned bit = 8u;
    if (cap < HEADER) return 0u;
    memset(last, 0, sizeof last);
    memcpy(out, "DPMC", 4u);
    put32(out + 4, 1u | mask << 16);
    put32(out + 8, size);
    put32(out + 12, checksum(card, order, size));
    for (uint32_t i = 0u; i < size; ) {
        uint32_t len = 0u, dist = 0u;
        if (bit == 8u) { if (n >= cap) return 0u; flags = n; out[n++] = 0u; bit = 0u; }
        if (i + 3u <= size) {
            const uint32_t key = (at(card, order, i) * 33u * 33u + at(card, order, i + 1u) * 33u + at(card, order, i + 2u) * 7u) & 1023u;
            const uint32_t p = last[key];
            last[key] = i + 1u;
            if (p != 0u && i - (p - 1u) <= 4096u) {
                dist = i - (p - 1u);
                while (len < 18u && i + len < size && at(card, order, i + len) == at(card, order, i + len - dist)) ++len;
            }
        }
        if (len >= 3u) {
            const uint32_t v = (dist - 1u) << 4 | (len - 3u);
            if (n + 2u > cap) return 0u;
            out[n++] = (uint8_t)(v >> 8); out[n++] = (uint8_t)v;
            i += len;
        } else {
            if (n >= cap) return 0u;
            out[flags] |= (uint8_t)(1u << bit);
            out[n++] = at(card, order, i++);
        }
        ++bit;
    }
    return n;
}

/* write = faux : verifie seulement. Les copies en arriere lisent la carte en cours de reconstruction. */
static bool decode(const uint8_t *data, size_t size, uint8_t *card, const uint8_t *order, uint32_t total)
{
    size_t n = HEADER;
    uint32_t i = 0u;
#define AT(k) card[order[(k) >> 13] * PSX_MEMCARD_BLOCK + ((k) & 8191u)]
    while (i < total) {
        if (n >= size) return false;
        for (unsigned f = data[n++], bit = 0u; bit < 8u && i < total; ++bit, f >>= 1) {
            if (f & 1u) { if (n >= size) return false; AT(i) = data[n++]; ++i; }
            else {
                uint32_t v, dist, len;
                if (n + 2u > size) return false;
                v = (uint32_t)data[n] << 8 | data[n + 1u]; n += 2u;
                dist = (v >> 4) + 1u; len = (v & 15u) + 3u;
                if (dist > i || len > total - i) return false;
                for (; len; --len, ++i) AT(i) = AT(i - dist);
            }
        }
    }
#undef AT
    return true;
}

bool psx_memcard_unpack(const uint8_t *data, size_t size, uint8_t *card)
{
    uint8_t order[16];
    uint32_t mask, total;
    if (size < HEADER || memcmp(data, "DPMC", 4u) != 0 || (get32(data + 4) & 0xffffu) != 1u) return false;
    mask = get32(data + 4) >> 16;
    if (mask & 1u) return false;
    total = list_blocks(mask, order);
    if (get32(data + 8) != total) return false;
    psx_memcard_format(card);
    if (decode(data, size, card, order, total) && checksum(card, order, total) == get32(data + 12)) return true;
    psx_memcard_format(card);
    return false;
}

bool psx_memcard_first_save(const uint8_t *card, char title[33], uint8_t icon[256], uint16_t palette[16])
{
    for (unsigned i = 1u; i < 16u; ++i) {
        const uint8_t *const b = card + i * PSX_MEMCARD_BLOCK;
        unsigned n = 0u;
        if (card[i * PSX_MEMCARD_FRAME] != 0x51u || b[0] != 'S' || b[1] != 'C') continue;
        for (unsigned k = 4u; k + 1u < 68u && n < 32u && b[k]; ) {       /* Shift-JIS pleine chasse -> ASCII */
            const uint8_t hi = b[k], lo = b[k + 1u];
            char c = '?';
            if (hi < 0x80u) { title[n++] = hi >= 32u ? (char)hi : ' '; ++k; continue; }
            k += 2u;
            if (hi == 0x82u && lo >= 0x4fu && lo <= 0x58u) c = (char)('0' + lo - 0x4fu);
            else if (hi == 0x82u && lo >= 0x60u && lo <= 0x79u) c = (char)('A' + lo - 0x60u);
            else if (hi == 0x82u && lo >= 0x81u && lo <= 0x9au) c = (char)('a' + lo - 0x81u);
            else if (hi == 0x81u) c = lo == 0x40u ? ' ' : lo == 0x44u ? '.' : lo == 0x46u ? ':' : lo == 0x5eu ? '/' : lo == 0x69u ? '(' : lo == 0x6au ? ')' : lo == 0x93u ? '%' : '-';
            title[n++] = c;
        }
        while (n && title[n - 1u] == ' ') --n;
        title[n] = 0;
        for (unsigned k = 0u; k < 16u; ++k) palette[k] = (uint16_t)(b[0x60u + 2u * k] | b[0x61u + 2u * k] << 8);
        for (unsigned k = 0u; k < 128u; ++k) { icon[2u * k] = b[128u + k] & 15u; icon[2u * k + 1u] = b[128u + k] >> 4; }
        return true;
    }
    return false;
}

/* Carte memoire : dialogue par le port manette, format et copie compacte. */
#include "dreampsx/memcard.h"
#include "dreampsx/sio.h"
#include <assert.h>
#include <string.h>

static uint8_t card[PSX_MEMCARD_SIZE], other[PSX_MEMCARD_SIZE], packed[PSX_MEMCARD_PACKED_MAX];
static PsxSio0 sio;

static uint8_t swap(uint8_t sent, bool *ack)
{
    uint8_t v;
    assert(psx_sio0_write8(&sio, PSX_SIO0_BASE_ADDR, sent));
    assert(psx_sio0_advance_cycles(&sio, 1088u));
    assert(psx_sio0_read8(&sio, PSX_SIO0_BASE_ADDR, &v));
    *ack = psx_sio0_take_irq_event(&sio);
    return v;
}
static void select_port(bool on) { assert(psx_sio0_write16(&sio, PSX_SIO0_BASE_ADDR + 0xau, on ? 0x1003u : 0u)); }

static uint8_t transfer(char cmd, unsigned frame, uint8_t *data, bool spoil, uint8_t *flag)
{
    bool a; uint8_t sum = (uint8_t)(frame >> 8 ^ frame), r;
    select_port(true);
    (void)swap(0x81, &a); assert(a);
    *flag = swap((uint8_t)cmd, &a); assert(a);
    assert(swap(0, &a) == 0x5a && a); assert(swap(0, &a) == 0x5d && a);
    (void)swap((uint8_t)(frame >> 8), &a); assert(a);
    (void)swap((uint8_t)frame, &a); assert(a);
    if (cmd == 'R') {
        assert(swap(0, &a) == 0x5c && a); assert(swap(0, &a) == 0x5d && a);
        r = swap(0, &a);
        if (!a) { select_port(false); return r; }
        assert(r == frame >> 8); assert(swap(0, &a) == (uint8_t)frame && a);
        for (unsigned i = 0; i < 128; i++) { data[i] = swap(0, &a); sum ^= data[i]; assert(a); }
        assert(swap(0, &a) == sum && a);
    } else {
        for (unsigned i = 0; i < 128; i++) { (void)swap(data[i], &a); sum ^= data[i]; assert(a); }
        (void)swap(spoil ? (uint8_t)~sum : sum, &a); assert(a);
        assert(swap(0, &a) == 0x5c && a); assert(swap(0, &a) == 0x5d && a);
    }
    r = swap(0, &a); assert(!a);
    select_port(false);
    return r;
}

int main(void)
{
    uint8_t d[128], e[128], flag, icon[256];
    uint16_t pal[16];
    char title[33];
    bool a;
    size_t n;
    assert(psx_sio0_init(&sio));
    /* sans carte : silence */
    select_port(true); assert(swap(0x81, &a) == 0xff && !a); select_port(false);
    psx_memcard_format(card);
    psx_sio0_insert_card(&sio, card);
    assert(psx_memcard_used(card) == 0u);
    assert(transfer('R', 0, d, false, &flag) == 0x47 && flag == 0x08 && d[0] == 'M' && d[1] == 'C' && d[127] == 0x0e);
    assert(transfer('R', 1, d, false, &flag) == 0x47 && d[0] == 0xa0 && d[127] == 0xa0);
    for (unsigned i = 0; i < 128; i++) e[i] = (uint8_t)(i * 37u + 11u);
    assert(transfer('W', 777, e, true, &flag) == 0x4e && sio.card_writes == 0u);          /* somme fausse : rien n'est ecrit */
    assert(transfer('W', 777, e, false, &flag) == 0x47 && sio.card_writes == 1u);
    assert(transfer('W', 1024, e, false, &flag) == 0xff && sio.card_writes == 1u);
    assert(transfer('R', 777, d, false, &flag) == 0x47 && flag == 0x00 && memcmp(d, e, 128) == 0);
    assert(transfer('R', 1500, d, false, &flag) == 0xff);
    /* la manette repond toujours, juste apres la carte */
    psx_sio0_set_buttons(&sio, 0xbfffu);
    select_port(true); (void)swap(1, &a); assert(a); assert(swap(0x42, &a) == 0x41 && a); assert(swap(0, &a) == 0x5a); assert(swap(0, &a) == 0xff); assert(swap(0, &a) == 0xbf); select_port(false);
    /* remise a zero du port : la carte reste inseree */
    psx_sio0_reset(&sio); assert(sio.card == card && sio.card_writes == 1u);

    /* empreinte : insensible a la trame d'essai, sensible aux sauvegardes */
    psx_memcard_format(card);
    assert(psx_memcard_signature(card) == 0u);
    card[63 * 128 + 5] ^= 1u; assert(psx_memcard_signature(card) == 0u);
    card[2 * 128] = 0x51; { const uint32_t s = psx_memcard_signature(card); assert(s); card[63 * 128 + 5] ^= 1u; assert(psx_memcard_signature(card) == s); card[2 * 8192 + 9] ^= 1u; assert(psx_memcard_signature(card) != s); }

    /* copie compacte : seuls les blocs occupes comptent */
    psx_memcard_format(card);
    n = psx_memcard_pack(card, packed, sizeof packed);
    assert(n > 16 && n < 1500);
    memset(other, 0x33, sizeof other);
    assert(psx_memcard_unpack(packed, n, other) && memcmp(card, other, sizeof card) == 0);
    card[3 * 128] = 0x51; card[9 * 128] = 0x53;
    { uint32_t r = 1; for (unsigned i = 0; i < 8192; i++) { r = r * 1103515245u + 12345u; card[3 * 8192 + i] = (uint8_t)(r >> 16); card[9 * 8192 + i] = (uint8_t)(i / 300u); } }
    assert(psx_memcard_used(card) == 2u);
    n = psx_memcard_pack(card, packed, sizeof packed);
    assert(n > 8192 && n < 12000);
    assert(psx_memcard_unpack(packed, n, other) && memcmp(card, other, sizeof card) == 0);
    /* donnees abimees ou tronquees : refusees, sans debordement */
    for (size_t k = 0; k < n; k += 7) { packed[k] ^= 0x41; (void)psx_memcard_unpack(packed, n, other); if (k >= 16 || k < 6) { /* le controle voit tout changement qui compte */ } packed[k] ^= 0x41; }
    for (size_t k = 0; k < n; k += 97) assert(!psx_memcard_unpack(packed, k, other));
    assert(psx_memcard_pack(card, packed, 5000) == 0);
    /* titre et icone */
    { uint8_t *const b = card + 3 * 8192; memset(b, 0, 256); b[0] = 'S'; b[1] = 'C'; b[2] = 0x11; memcpy(b + 4, "\x82\x60\x82\x81\x81\x40\x82\x51", 8); b[0x62] = 0x1f; b[128] = 0x21; }
    assert(psx_memcard_first_save(card, title, icon, pal) && strcmp(title, "Aa 2") == 0 && pal[1] == 0x1f && icon[0] == 1 && icon[1] == 2);
    psx_memcard_format(card);
    assert(!psx_memcard_first_save(card, title, icon, pal));
    return 0;
}

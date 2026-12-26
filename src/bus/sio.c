#include "dreampsx/sio.h"

#include <string.h>

#define SIO0_DR_OFFSET   0x00u
#define SIO0_SR_OFFSET   0x04u
#define SIO0_MR_OFFSET   0x08u
#define SIO0_CR_OFFSET   0x0au
#define SIO0_BR_OFFSET   0x0eu

#define SIO0_CR_TXEN     (1u << 0u)
#define SIO0_CR_DTR      (1u << 1u)
#define SIO0_CR_RXEN     (1u << 2u)
#define SIO0_CR_ERRRST   (1u << 4u)
#define SIO0_CR_RESET    (1u << 6u)
#define SIO0_CR_PORT2    (1u << 13u)

#define SIO0_SR_TX_READY (1u << 0u)
#define SIO0_SR_RX_READY (1u << 1u)
#define SIO0_SR_TX_EMPTY (1u << 2u)
#define SIO0_SR_DSR      (1u << 7u)
#define SIO0_SR_IRQ      (1u << 9u)

static uint32_t sio0_status(const PsxSio0 *sio)
{
    uint32_t status = 0u;
    if (!sio->transfer_pending)
        status |= SIO0_SR_TX_READY | SIO0_SR_TX_EMPTY;
    if (sio->rx_count != 0u) status |= SIO0_SR_RX_READY;
    if (sio->dsr) status |= SIO0_SR_DSR;
    if (sio->irq_pending) status |= SIO0_SR_IRQ;
    return status;
}

static void sio0_clear_rx(PsxSio0 *sio)
{
    sio->rx_head = 0u;
    sio->rx_count = 0u;
}

static void sio0_push_rx(PsxSio0 *sio, uint8_t value)
{
    uint8_t tail;
    if (sio->rx_count >= PSX_SIO0_RX_FIFO_CAPACITY) return;
    tail = (uint8_t)((sio->rx_head + sio->rx_count) %
                     PSX_SIO0_RX_FIFO_CAPACITY);
    sio->rx_fifo[tail] = value;
    ++sio->rx_count;
}

static uint8_t sio0_pop_rx(PsxSio0 *sio)
{
    uint8_t value;
    if (sio->rx_count == 0u) return 0xffu;
    value = sio->rx_fifo[sio->rx_head];
    sio->rx_head = (uint8_t)((sio->rx_head + 1u) %
                             PSX_SIO0_RX_FIFO_CAPACITY);
    --sio->rx_count;
    return value;
}

static uint8_t sio0_peek_rx(const PsxSio0 *sio, unsigned index)
{
    if (index >= sio->rx_count) return 0xffu;
    return sio->rx_fifo[(sio->rx_head + index) %
                        PSX_SIO0_RX_FIFO_CAPACITY];
}

static void sio0_ack(PsxSio0 *sio)
{
    if (sio->ack_delay_setting != 0u) {
        sio->ack_scheduled = true;
        sio->ack_delay_remaining = sio->ack_delay_setting;
        return;
    }
    sio->dsr = true;
    sio->dsr_cycles_remaining = 68u; /* Approx. 2 us at 33.8688 MHz. */
    sio->irq_pending = true;
    sio->irq_event = true;
}

/* Dialogue avec la carte memoire, un octet a la fois. Rend l'octet recu ; *more : la carte repond /ACK et attend la suite. */
static uint8_t sio0_card(PsxSio0 *sio, uint8_t sent, bool *more)
{
    const unsigned p = sio->card_phase++;
    const uint8_t before = sio->card_last;
    uint8_t out = before;
    *more = true;
    sio->card_last = sent;
    if (p == 0u) return 0xffu;                                              /* 0x81 : adresse */
    if (p == 1u) {                                                          /* commande */
        sio->card_command = sent;
        if (sent != 'R' && sent != 'W' && sent != 'S') { *more = false; sio->card_phase = 0u; }
        return sio->card_flag;
    }
    if (p == 2u) return 0x5au;
    if (p == 3u) return 0x5du;
    if (sio->card_command == 'S') {
        static const uint8_t id[6] = { 0x5cu, 0x5du, 0x04u, 0x00u, 0x00u, 0x80u };
        out = id[p - 4u];
        if (p == 9u) { *more = false; sio->card_phase = 0u; }
        return out;
    }
    if (p == 4u) { sio->card_frame = (uint16_t)(sent << 8); sio->card_sum = sent; return 0u; }
    if (p == 5u) { sio->card_frame |= sent; sio->card_sum ^= sent; return before; }
    if (sio->card_command == 'R') {
        if (p == 6u) return 0x5cu;
        if (p == 7u) return 0x5du;
        if (sio->card_frame >= 1024u) { *more = false; sio->card_phase = 0u; return 0xffu; }
        if (p == 8u) return (uint8_t)(sio->card_frame >> 8);
        if (p == 9u) return (uint8_t)sio->card_frame;
        if (p < 138u) { out = sio->card[sio->card_frame * 128u + p - 10u]; sio->card_sum ^= out; return out; }
        if (p == 138u) return sio->card_sum;
        *more = false; sio->card_phase = 0u;
        return 0x47u;
    }
    if (p < 134u) { sio->card_buffer[p - 6u] = sent; sio->card_sum ^= sent; return before; }
    if (p == 134u) { sio->card_sum ^= sent; return before; }                /* nul si la somme de controle est bonne */
    if (p == 135u) return 0x5cu;
    if (p == 136u) return 0x5du;
    *more = false; sio->card_phase = 0u;
    if (sio->card_frame >= 1024u) return 0xffu;
    if (sio->card_sum != 0u) return 0x4eu;
    memcpy(sio->card + sio->card_frame * 128u, sio->card_buffer, 128u);
    sio->card_flag &= (uint8_t)~0x08u;                                      /* la carte n'est plus « nouvelle » */
    sio->card_writes++;
    return 0x47u;
}

static uint8_t sio0_exchange(PsxSio0 *sio, uint8_t sent)
{
    uint8_t received = 0xffu;
    bool acknowledge = false;

    if ((sio->control & (SIO0_CR_TXEN | SIO0_CR_DTR)) !=
        (SIO0_CR_TXEN | SIO0_CR_DTR)) {
        sio0_push_rx(sio, received);
        return received;
    }

    /* Only the first controller port is populated by this initial device. */
    if ((sio->control & SIO0_CR_PORT2) != 0u) {
        sio0_push_rx(sio, received);
        return received;
    }

    if (sio->card && !sio->selected && (sio->card_phase != 0u || sent == 0x81u)) {
        received = sio0_card(sio, sent, &acknowledge);
    } else if (!sio->selected) {
        if (sent == 0x01u) {
            sio->selected = true;
            sio->protocol_phase = 1u;
            acknowledge = true;
        }
    } else {
        switch (sio->protocol_phase) {
        case 1u: /* Command */
            if (sent == 0x42u) {
                received = sio->analog_mode ? 0x73u : 0x41u;
                /* DualShock analog ID advertises three following halfwords. */
                sio->protocol_phase = 2u;
                acknowledge = true;
            } else {
                sio->protocol_phase = 0u;
                sio->selected = false;
            }
            break;
        case 2u: /* TAP byte */
            received = 0x5au;
            sio->protocol_phase = 3u;
            acknowledge = true;
            break;
        case 3u: /* First motor byte; return button bits 0..7. */
            received = (uint8_t)sio->buttons;
            sio->protocol_phase = 4u;
            acknowledge = true;
            break;
        case 4u: /* Second button byte. */
            received = (uint8_t)(sio->buttons >> 8u);
            if (sio->analog_mode) {
                sio->protocol_phase = 5u;
                acknowledge = true;
            } else {
                sio->protocol_phase = 5u;
            }
            break;
        case 5u: /* Right analog stick X; final byte has no /ACK in digital mode. */
            if (sio->analog_mode) {
                received = sio->analog_axes[0];
                sio->protocol_phase = 6u;
                acknowledge = true;
            }
            break;
        case 6u:
            if (sio->analog_mode) {
                received = sio->analog_axes[1];
                sio->protocol_phase = 7u;
                acknowledge = true;
            }
            break;
        case 7u:
            if (sio->analog_mode) {
                received = sio->analog_axes[2];
                sio->protocol_phase = 8u;
                acknowledge = true;
            }
            break;
        case 8u: /* Left analog stick Y; final byte has no /ACK. */
            if (sio->analog_mode) {
                received = sio->analog_axes[3];
                sio->protocol_phase = 9u;
            }
            break;
        default:
            sio->protocol_phase = 0u;
            sio->selected = false;
            break;
        }
    }

    sio0_push_rx(sio, received);
    if (acknowledge) sio0_ack(sio);
    return received;
}

static uint32_t sio0_transfer_duration(const PsxSio0 *sio)
{
    const unsigned factor_code = sio->mode & 3u;
    const uint32_t factor = factor_code < 2u ? 1u :
                            (factor_code == 2u ? 16u : 64u);
    uint32_t bit_cycles = (uint32_t)sio->baud * factor;
    unsigned bits = 5u + ((sio->mode >> 2u) & 3u);

    if ((sio->mode & (1u << 4u)) != 0u) ++bits;
    bit_cycles &= ~1u;
    if (bit_cycles == 0u) bit_cycles = 1u;
    return bit_cycles * bits;
}

static void sio0_begin_transfer(PsxSio0 *sio, uint8_t value)
{
    if ((sio->control & SIO0_CR_TXEN) == 0u) return;
    /* SIO0 has one active shift register; a write while busy replaces it. */
    sio->tx_data = value;
    sio->transfer_cycles_remaining = sio0_transfer_duration(sio);
    if (sio->transfer_cycles_remaining == 0u)
        sio->transfer_cycles_remaining = 1u;
    sio->transfer_pending = true;
}

static void sio0_write_control(PsxSio0 *sio, uint16_t value)
{
    const bool was_selected = (sio->control & SIO0_CR_DTR) != 0u;
    const uint16_t next = (uint16_t)(value & 0x3f07u);

    if ((value & SIO0_CR_RESET) != 0u) {
        const uint16_t buttons = sio->buttons;
        psx_sio0_reset(sio);
        sio->buttons = buttons;
        return;
    }

    if ((value & SIO0_CR_ERRRST) != 0u) {
        sio->irq_pending = false;
    }

    sio->control = next;
    if ((next & SIO0_CR_DTR) == 0u) {
        sio->selected = false;
        sio->card_phase = 0u;
        sio->protocol_phase = 0u;
        sio0_clear_rx(sio);
    } else if (!was_selected) {
        sio->selected = false;
        sio->card_phase = 0u;
        sio->protocol_phase = 0u;
        sio0_clear_rx(sio);
    }
}

bool psx_sio0_init(PsxSio0 *sio)
{
    if (!sio) return false;
    memset(sio, 0, sizeof(*sio));
    sio->initialized = true;
    sio->buttons = 0xffffu;
    sio->analog_axes[0] = 0x80u;
    sio->analog_axes[1] = 0x80u;
    sio->analog_axes[2] = 0x80u;
    sio->analog_axes[3] = 0x80u;
    psx_sio0_reset(sio);
    return true;
}

void psx_sio0_reset(PsxSio0 *sio)
{
    uint16_t buttons;
    uint8_t axes[4];
    bool analog_mode;
    uint32_t ack_delay, writes;
    uint8_t *card;
    uint8_t flag;
    if (!sio) return;
    card = sio->card; writes = sio->card_writes; flag = sio->card_flag;
    ack_delay = sio->ack_delay_setting;
    buttons = sio->buttons;
    memcpy(axes, sio->analog_axes, sizeof(axes));
    analog_mode = sio->analog_mode;
    memset(sio, 0, sizeof(*sio));
    sio->buttons = buttons;
    memcpy(sio->analog_axes, axes, sizeof(axes));
    sio->analog_mode = analog_mode;
    sio->ack_delay_setting = ack_delay;
    sio->card = card; sio->card_writes = writes; sio->card_flag = flag;
    sio->mode = 0x000du; /* Eight data bits, no parity, clock idle high. */
    sio->baud = 0x0088u; /* Standard controller clock reload. */
    sio->initialized = true;
}

void psx_sio0_set_buttons(PsxSio0 *sio, uint16_t buttons)
{
    if (sio && sio->initialized) sio->buttons = buttons;
}

void psx_sio0_set_analog_state(PsxSio0 *sio, bool enabled,
                               uint8_t right_x, uint8_t right_y,
                               uint8_t left_x, uint8_t left_y)
{
    if (!sio || !sio->initialized) return;
    sio->analog_mode = enabled;
    sio->analog_axes[0] = right_x;
    sio->analog_axes[1] = right_y;
    sio->analog_axes[2] = left_x;
    sio->analog_axes[3] = left_y;
}

void psx_sio0_insert_card(PsxSio0 *sio, uint8_t *card)
{
    if (!sio) return;
    sio->card = card;
    sio->card_phase = 0u;
    sio->card_flag = 0x08u;
}

void psx_sio0_set_ack_delay(PsxSio0 *sio, uint32_t cycles)
{
    if (sio) sio->ack_delay_setting = cycles;
}

bool psx_sio0_take_irq_event(PsxSio0 *sio)
{
    bool event;
    if (!sio || !sio->initialized) return false;
    event = sio->irq_event;
    sio->irq_event = false;
    return event;
}

bool psx_sio0_advance_cycles(PsxSio0 *sio, uint32_t cycles)
{
    uint32_t remaining = cycles;
    if (!sio || !sio->initialized) return false;

    if (sio->ack_scheduled) {
        if (cycles >= sio->ack_delay_remaining) {
            const uint32_t keep = sio->ack_delay_setting;
            sio->ack_scheduled = false;
            sio->ack_delay_setting = 0u;
            sio0_ack(sio);
            sio->ack_delay_setting = keep;
        } else {
            sio->ack_delay_remaining -= cycles;
        }
    }

    if (sio->dsr_cycles_remaining != 0u) {
        if (remaining >= sio->dsr_cycles_remaining) {
            remaining -= sio->dsr_cycles_remaining;
            sio->dsr_cycles_remaining = 0u;
            sio->dsr = false;
        } else {
            sio->dsr_cycles_remaining -= remaining;
            remaining = 0u;
        }
    }

    if (sio->transfer_pending) {
        if (cycles < sio->transfer_cycles_remaining) {
            sio->transfer_cycles_remaining -= cycles;
            return true;
        }

        remaining = cycles - sio->transfer_cycles_remaining;
        sio->transfer_cycles_remaining = 0u;
        sio->transfer_pending = false;
        (void)sio0_exchange(sio, sio->tx_data);

        /* The new /ACK pulse starts at the end of the serial byte. */
        if (sio->dsr_cycles_remaining != 0u) {
            if (remaining >= sio->dsr_cycles_remaining) {
                sio->dsr_cycles_remaining = 0u;
                sio->dsr = false;
            } else {
                sio->dsr_cycles_remaining -= remaining;
            }
        }
    }
    return true;
}

bool psx_sio0_read8(PsxSio0 *sio, uint32_t address, uint8_t *value)
{
    uint32_t offset;
    uint16_t reg;
    if (!sio || !sio->initialized || !value ||
        address < PSX_SIO0_BASE_ADDR ||
        address >= PSX_SIO0_BASE_ADDR + 0x10u)
        return false;
    offset = address - PSX_SIO0_BASE_ADDR;

    if (offset < 4u) {
        *value = offset == 0u ? sio0_pop_rx(sio) : 0xffu;
        return true;
    }
    if (offset >= SIO0_SR_OFFSET && offset < SIO0_SR_OFFSET + 4u) {
        *value = (uint8_t)(sio0_status(sio) >> ((offset - SIO0_SR_OFFSET) * 8u));
        return true;
    }
    if (offset >= SIO0_MR_OFFSET && offset < SIO0_MR_OFFSET + 2u)
        reg = sio->mode;
    else if (offset >= SIO0_CR_OFFSET && offset < SIO0_CR_OFFSET + 2u)
        reg = sio->control;
    else if (offset >= SIO0_BR_OFFSET && offset < SIO0_BR_OFFSET + 2u)
        reg = sio->baud;
    else {
        *value = 0xffu;
        return true;
    }
    *value = (uint8_t)(reg >> ((offset & 1u) * 8u));
    return true;
}

bool psx_sio0_read16(PsxSio0 *sio, uint32_t address, uint16_t *value)
{
    uint32_t offset;
    if (!sio || !sio->initialized || !value ||
        address < PSX_SIO0_BASE_ADDR ||
        address >= PSX_SIO0_BASE_ADDR + 0x10u)
        return false;
    offset = address - PSX_SIO0_BASE_ADDR;
    if (offset == SIO0_DR_OFFSET) {
        *value = sio0_pop_rx(sio);
        return true;
    }
    if (offset == SIO0_SR_OFFSET) {
        *value = (uint16_t)sio0_status(sio);
        return true;
    }
    if (offset == SIO0_MR_OFFSET) {
        *value = sio->mode;
        return true;
    }
    if (offset == SIO0_CR_OFFSET) {
        *value = sio->control;
        return true;
    }
    if (offset == SIO0_BR_OFFSET) {
        *value = sio->baud;
        return true;
    }
    return false;
}

bool psx_sio0_read32(PsxSio0 *sio, uint32_t address, uint32_t *value)
{
    uint32_t offset;
    if (!sio || !sio->initialized || !value ||
        address < PSX_SIO0_BASE_ADDR ||
        address >= PSX_SIO0_BASE_ADDR + 0x10u)
        return false;
    offset = address - PSX_SIO0_BASE_ADDR;
    if (offset == SIO0_DR_OFFSET) {
        *value = (uint32_t)sio0_pop_rx(sio) |
                 ((uint32_t)sio0_peek_rx(sio, 0u) << 8u) |
                 ((uint32_t)sio0_peek_rx(sio, 1u) << 16u) |
                 ((uint32_t)sio0_peek_rx(sio, 2u) << 24u);
        return true;
    }
    if (offset == SIO0_SR_OFFSET) {
        *value = sio0_status(sio);
        return true;
    }
    return false;
}

bool psx_sio0_write8(PsxSio0 *sio, uint32_t address, uint8_t value)
{
    uint32_t offset;
    if (!sio || !sio->initialized || address < PSX_SIO0_BASE_ADDR ||
        address >= PSX_SIO0_BASE_ADDR + 0x10u)
        return false;
    offset = address - PSX_SIO0_BASE_ADDR;
    if (offset < 4u) {
        if (offset == SIO0_DR_OFFSET)
            sio0_begin_transfer(sio, value);
        return true;
    }
    if (offset >= SIO0_MR_OFFSET && offset < SIO0_MR_OFFSET + 2u) {
        const unsigned shift = (offset & 1u) * 8u;
        sio->mode = (uint16_t)((sio->mode & ~(0xffu << shift)) |
                               ((uint16_t)value << shift));
        return true;
    }
    if (offset >= SIO0_CR_OFFSET && offset < SIO0_CR_OFFSET + 2u) {
        const unsigned shift = (offset & 1u) * 8u;
        const uint16_t next = (uint16_t)((sio->control & ~(0xffu << shift)) |
                                         ((uint16_t)value << shift));
        sio0_write_control(sio, next);
        return true;
    }
    if (offset >= SIO0_BR_OFFSET && offset < SIO0_BR_OFFSET + 2u) {
        const unsigned shift = (offset & 1u) * 8u;
        sio->baud = (uint16_t)((sio->baud & ~(0xffu << shift)) |
                               ((uint16_t)value << shift));
        return true;
    }
    return true;
}

bool psx_sio0_write16(PsxSio0 *sio, uint32_t address, uint16_t value)
{
    uint32_t offset;
    if (!sio || !sio->initialized || address < PSX_SIO0_BASE_ADDR ||
        address >= PSX_SIO0_BASE_ADDR + 0x10u)
        return false;
    offset = address - PSX_SIO0_BASE_ADDR;
    if (offset == SIO0_DR_OFFSET) {
        sio0_begin_transfer(sio, (uint8_t)value);
        return true;
    }
    if (offset == SIO0_MR_OFFSET) {
        sio->mode = value;
        return true;
    }
    if (offset == SIO0_CR_OFFSET) {
        sio0_write_control(sio, value);
        return true;
    }
    if (offset == SIO0_BR_OFFSET) {
        sio->baud = value;
        return true;
    }
    return false;
}

bool psx_sio0_write32(PsxSio0 *sio, uint32_t address, uint32_t value)
{
    if (address == PSX_SIO0_BASE_ADDR)
        return psx_sio0_write8(sio, address, (uint8_t)value);
    return false;
}

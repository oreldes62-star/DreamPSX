#ifndef DREAMPSX_SIO_H
#define DREAMPSX_SIO_H

#include <stdbool.h>
#include <stdint.h>

#define PSX_SIO0_BASE_ADDR 0x1f801040u
#define PSX_SIO0_RX_FIFO_CAPACITY 8u

typedef struct {
    uint8_t rx_fifo[PSX_SIO0_RX_FIFO_CAPACITY];
    uint8_t rx_head;
    uint8_t rx_count;
    uint16_t mode;
    uint16_t control;
    uint16_t baud;
    uint16_t buttons;
    uint8_t analog_axes[4]; /* Right X/Y, then left X/Y; 0x80 is centered. */
    bool analog_mode;
    uint8_t tx_data;
    uint32_t transfer_cycles_remaining;
    uint32_t dsr_cycles_remaining;
    uint32_t ack_delay_setting;   /* delai /ACK apres l'octet recu (0 = immediat) */
    uint32_t ack_delay_remaining;
    bool ack_scheduled;
    uint8_t protocol_phase;
    bool selected;
    bool transfer_pending;
    bool dsr;
    bool irq_pending;
    bool irq_event;
    /* carte memoire du premier emplacement : 128 Kio fournis par l'appelant, NULL si absente */
    uint8_t *card;
    uint32_t card_writes;         /* trames ecrites depuis le debut */
    uint16_t card_phase;          /* 0 : la carte n'est pas en dialogue */
    uint16_t card_frame;
    uint8_t card_command, card_flag, card_sum, card_last;
    uint8_t card_buffer[128];
    bool initialized;
} PsxSio0;

bool psx_sio0_init(PsxSio0 *sio);
void psx_sio0_reset(PsxSio0 *sio);
/* Controller button bits are active-low, matching the PS1 digital pad. */
void psx_sio0_set_buttons(PsxSio0 *sio, uint16_t buttons);
/* Enable DualShock analog reporting and update its four 8-bit axes. */
void psx_sio0_set_analog_state(PsxSio0 *sio, bool enabled,
                               uint8_t right_x, uint8_t right_y,
                               uint8_t left_x, uint8_t left_y);
/* Sur la console le /ACK de la manette arrive quelques microsecondes APRES l'octet recu ; les pilotes du BIOS
 * sondent l'ACK avant l'octet et echouent si les deux apparaissent ensemble. Valeur realiste : ~300 cycles. */
/* Insere une carte memoire (ou NULL pour la retirer). */
void psx_sio0_insert_card(PsxSio0 *sio, uint8_t *card);
void psx_sio0_set_ack_delay(PsxSio0 *sio, uint32_t cycles);
bool psx_sio0_take_irq_event(PsxSio0 *sio);
/* Advance the SIO0 baud clock in PS1 master-clock cycles. */
bool psx_sio0_advance_cycles(PsxSio0 *sio, uint32_t cycles);

bool psx_sio0_read8(PsxSio0 *sio, uint32_t address, uint8_t *value);
bool psx_sio0_read16(PsxSio0 *sio, uint32_t address, uint16_t *value);
bool psx_sio0_read32(PsxSio0 *sio, uint32_t address, uint32_t *value);
bool psx_sio0_write8(PsxSio0 *sio, uint32_t address, uint8_t value);
bool psx_sio0_write16(PsxSio0 *sio, uint32_t address, uint16_t value);
bool psx_sio0_write32(PsxSio0 *sio, uint32_t address, uint32_t value);

#endif

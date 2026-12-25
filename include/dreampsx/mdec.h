#ifndef DREAMPSX_MDEC_H
#define DREAMPSX_MDEC_H

#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/dma.h"
#include "dreampsx/memory.h"

/* MDEC : decodeur d'images compressees (videos). Commandes : 1 = decoder des macroblocs, 2 = tables de quantification, 3 = table IDCT.
 * Les mots arrivent par le DMA 0 (ou le port 0x1f801820) et les pixels repartent par le DMA 1 (ou le meme port). */
#define PSX_MDEC_DATA_ADDR 0x1f801820u
#define PSX_MDEC_CTRL_ADDR 0x1f801824u
#define PSX_MDEC_FIFO_WORDS 1024u          /* mots ecrits par le CPU et pas encore lus */
#define PSX_MDEC_BLOCK_CYCLES 448u         /* duree provisoire d'un bloc 8x8 (6 par macrobloc couleur) */

typedef struct {
    uint32_t command;                      /* commande en cours, 0 = aucune */
    uint32_t words_left;                   /* mots de parametres encore attendus */
    uint32_t table_pos;
    uint32_t status_bits;                  /* bits 23..26 du registre d'etat, recopies de la commande */
    bool enable_in, enable_out;
    uint8_t quant[2][64];                  /* 0 = luminance, 1 = couleur */
    int16_t scale[64];
    /* entree */
    uint32_t word;
    bool half_ready;                       /* le demi-mot haut de word reste a lire */
    uint32_t fifo[PSX_MDEC_FIFO_WORDS];
    uint32_t fifo_read, fifo_count;
    bool dma_in_active;
    uint32_t dma_in_addr, dma_in_words;
    /* bloc en cours : le flux peut s'arreter n'importe ou */
    unsigned block;                        /* 0 Cr, 1 Cb, 2..5 Y1..Y4 */
    int pos;                               /* -1 = debut de bloc attendu */
    unsigned q;
    unsigned highest;                      /* dernier coefficient non nul (raccourcis de la transformee) */
    int16_t coef[6][64];
    /* sortie */
    uint32_t out[192];
    uint32_t out_pos, out_len;
    bool dma_out_active;
    uint32_t dma_out_addr, dma_out_words;
    uint32_t budget;                       /* cycles disponibles pour decoder */
    uint64_t macroblocks;                  /* statistique */
} PsxMdec;

void psx_mdec_reset(PsxMdec *mdec);
uint32_t psx_mdec_read_status(const PsxMdec *mdec, const PsxDmaController *dma);
uint32_t psx_mdec_read_data(PsxMdec *mdec, PsxDmaController *dma, PsxMemory *memory);
void psx_mdec_write_control(PsxMdec *mdec, uint32_t value);
void psx_mdec_write_data(PsxMdec *mdec, PsxDmaController *dma, PsxMemory *memory, uint32_t value);
/* Fait avancer decodage et DMA 0/1 ; vrai si un canal vient de se terminer (interruption DMA a reevaluer). */
bool psx_mdec_service(PsxMdec *mdec, PsxDmaController *dma, PsxMemory *memory, uint32_t cycles);

#endif

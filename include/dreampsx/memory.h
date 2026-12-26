#ifndef DREAMPSX_MEMORY_H
#define DREAMPSX_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PSX_RAM_SIZE       (2u * 1024u * 1024u)
/* Cases fines (16 octets) : le noyau PS1 melange code et variables ; des cases larges videraient le cache de blocs pour rien. */
#define PSX_CODE_MAP_SHIFT 4u
#define PSX_RAM_MIRROR_END 0x00800000u
#define PSX_SCRATCH_BASE   0x1f800000u
#define PSX_SCRATCH_SIZE   0x00000400u
#define PSX_BIOS_BASE      0x1fc00000u
#define PSX_BIOS_SIZE      0x00080000u

/* Avec le compilateur dynamique, l'appelant reserve cette marge apres les 2 Mio de RAM : le controle d'adresse porte sur le debut d'un groupe
 * d'acces, et un programme fautif pourrait en deborder. */
#define PSX_RAM_MARGIN 128u

typedef struct {
    uint8_t *ram;              /* Caller-owned, exactly 2 MiB. */
    const uint8_t *bios;       /* Caller-owned, exactly 512 KiB. */
    uint8_t scratchpad[PSX_SCRATCH_SIZE];
    uint8_t scratch_margin[PSX_RAM_MARGIN];    /* un acces groupe du compilateur dynamique peut deborder un peu (programme fautif) */
    bool initialized;
    /* Compilateur dynamique : une case par bloc de 256 octets de RAM contenant du code traduit. Une ecriture (CPU ou DMA)
     * sur un mot marque positionne code_dirty et elargit l'intervalle touche : le compilateur ne refait que les blocs concernes. */
    uint8_t *code_map;         /* NULL si inactif, sinon un octet par case de (1 << PSX_CODE_MAP_SHIFT) octets de RAM ; bit n : le mot n contient du code. */
    volatile uint32_t code_dirty;
    uint32_t code_low, code_high;      /* octets de RAM reecrits (bornes incluses), valables si code_dirty */
} PsxMemory;

/* RAM and BIOS storage remain owned by the caller and must outlive PsxMemory.
 * BIOS is read-only. The supplied sizes must match the hardware regions.
 */
bool psx_memory_init(PsxMemory *memory,
                     uint8_t *ram, size_t ram_size,
                     const uint8_t *bios, size_t bios_size);

bool psx_memory_read8(const PsxMemory *memory, uint32_t address, uint8_t *value);
bool psx_memory_read16(const PsxMemory *memory, uint32_t address, uint16_t *value);
bool psx_memory_read32(const PsxMemory *memory, uint32_t address, uint32_t *value);
bool psx_memory_write8(PsxMemory *memory, uint32_t address, uint8_t value);
bool psx_memory_write16(PsxMemory *memory, uint32_t address, uint16_t value);
bool psx_memory_write32(PsxMemory *memory, uint32_t address, uint32_t value);
/* True only when an aligned 32-bit write is mapped to writable memory. */
bool psx_memory_can_write32(const PsxMemory *memory, uint32_t address);

/* Une ecriture a `offset` dans la RAM touche-t-elle un mot de code traduit ? Au mot pres : des jeux (Crash Bandicoot 2) rangent des variables
 * entre deux fonctions, et jeter tout le code traduit a chaque fois couterait enormement. */
static inline void psx_memory_code_written(PsxMemory *memory, uint32_t low, uint32_t high)
{
    if (!memory->code_dirty) { memory->code_low = low; memory->code_high = high; memory->code_dirty = 1u; return; }
    if (low < memory->code_low) memory->code_low = low;
    if (high > memory->code_high) memory->code_high = high;
}

static inline bool psx_memory_is_code(const PsxMemory *memory, size_t offset)
{
    return (memory->code_map[offset >> PSX_CODE_MAP_SHIFT] >> ((offset >> 2u) & 3u) & 1u) != 0u;
}

#endif

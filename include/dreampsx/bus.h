#ifndef DREAMPSX_BUS_H
#define DREAMPSX_BUS_H

#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/irq.h"
#include "dreampsx/memory.h"
#include "dreampsx/gpu.h"
#include "dreampsx/timers.h"
#include "dreampsx/dma.h"
#include "dreampsx/cdrom.h"
#include "dreampsx/spu.h"
#include "dreampsx/sio.h"
#include "dreampsx/mdec.h"

/* CPU-facing bus. Memory and IRQ controller are owned by the machine. */
#define PSX_BUS_WRITE_QUEUE_CAPACITY 4u

typedef struct {
    uint32_t address;
    uint32_t value;
    uint8_t width;
} PsxBusQueuedWrite;

typedef struct {
    PsxMemory *memory;
    PsxIrqController *irq;
    PsxGpu *gpu;
    PsxTimers *timers;
    PsxDmaController *dma;
    PsxCdrom *cdrom;
    PsxSpu *spu;
    PsxSio0 *sio;
    PsxMdec *mdec;                  /* NULL : absent (canaux DMA 0 et 1 sans suite) */
    PsxBusQueuedWrite write_queue[PSX_BUS_WRITE_QUEUE_CAPACITY];
    uint8_t write_queue_count;
    uint32_t write_queue_drain_cycles_remaining;
    /* Deferred CD-ROM DMA3 bus ownership. Timing is a provisional model. */
    uint32_t cdrom_dma_cycles_remaining;
    uint32_t cdrom_dma_control;
    uint64_t cdrom_dma_payload_before;
    uint64_t cdrom_dma_headers_before;
    bool cdrom_dma_in_progress;
    bool cdrom_dma_completion_pending;
    bool cdrom_dma_suspended;
    bool initialized;
    /* Horloge paresseuse (mode allege, voir psx_machine_sync) : rien ne peut arriver avant lazy_quiet cycles ; lazy_pending cycles sont deja
     * ecoules sans avoir ete appliques aux peripheriques. Tout acces a un registre les applique d'abord. */
    uint32_t lazy_quiet, lazy_pending;
    void (*lazy_sync)(void *machine);
    void *lazy_machine;
    uint32_t ctrl_regs[11]; /* memoire/cache : voir bus_ctrl_slot */
} PsxBus;

bool psx_bus_init(PsxBus *bus, PsxMemory *memory, PsxIrqController *irq,
                  PsxGpu *gpu, PsxTimers *timers);
void psx_bus_attach_dma(PsxBus *bus, PsxDmaController *dma);
void psx_bus_attach_cdrom(PsxBus *bus, PsxCdrom *cdrom);
void psx_bus_attach_sio(PsxBus *bus, PsxSio0 *sio);
/* Advance the CPU-owned gaps between active chopped DMA windows. */
bool psx_bus_advance_dma_cycles(PsxBus *bus, uint32_t cpu_cycles);
/* Pending CPU stores are committed when the DMA releases the main bus. */
bool psx_bus_drain_write_queue(PsxBus *bus);
bool psx_bus_write_queue_full(const PsxBus *bus);
/* Estimated R3000A W-buffer flush cost from measured 1 KiB page timings. */
uint32_t psx_bus_write_queue_drain_cycles(const PsxBus *bus);
/* Measured baseline CPU load cost in R3000A cycles, including issue:
 * scratchpad=1, on-die I/O=5, main RAM=7, BIOS=27 (default timing).
 * Returns 0 for unmapped regions. BIOS timing-register overrides and
 * instruction-cache effects are intentionally not modelled yet. */
uint32_t psx_bus_read_access_cycles(const PsxBus *bus, uint32_t address);
bool psx_bus_read8(const PsxBus *bus, uint32_t address, uint8_t *value);
bool psx_bus_read16(const PsxBus *bus, uint32_t address, uint16_t *value);
bool psx_bus_read32(const PsxBus *bus, uint32_t address, uint32_t *value);
bool psx_bus_write8(PsxBus *bus, uint32_t address, uint8_t value);
bool psx_bus_write16(PsxBus *bus, uint32_t address, uint16_t value);
bool psx_bus_write32(PsxBus *bus, uint32_t address, uint32_t value);
/* CPU-originated word stores use GP0's bounded FIFO and may be retried. */
bool psx_bus_cpu_write32(PsxBus *bus, uint32_t address, uint32_t value);

#endif

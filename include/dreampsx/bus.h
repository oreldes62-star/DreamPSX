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

/* CPU-facing bus. Memory and IRQ controller are owned by the machine. */
typedef struct {
    PsxMemory *memory;
    PsxIrqController *irq;
    PsxGpu *gpu;
    PsxTimers *timers;
    PsxDmaController *dma;
    PsxCdrom *cdrom;
    PsxSpu *spu;
    bool initialized;
} PsxBus;

bool psx_bus_init(PsxBus *bus, PsxMemory *memory, PsxIrqController *irq,
                  PsxGpu *gpu, PsxTimers *timers);
void psx_bus_attach_dma(PsxBus *bus, PsxDmaController *dma);
void psx_bus_attach_cdrom(PsxBus *bus, PsxCdrom *cdrom);
/* Advance the CPU-owned gaps between active chopped DMA windows. */
bool psx_bus_advance_dma_cycles(PsxBus *bus, uint32_t cpu_cycles);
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

#endif

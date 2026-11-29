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

/* CPU-facing bus. Memory and IRQ controller are owned by the machine. */
typedef struct {
    PsxMemory *memory;
    PsxIrqController *irq;
    PsxGpu *gpu;
    PsxTimers *timers;
    PsxDmaController *dma;
    PsxCdrom *cdrom;
    PsxSpu *spu;
    PsxSio *sio;
    bool initialized;
} PsxBus;

bool psx_bus_init(PsxBus *bus, PsxMemory *memory, PsxIrqController *irq,
                  PsxGpu *gpu, PsxTimers *timers);
void psx_bus_attach_dma(PsxBus *bus, PsxDmaController *dma);
void psx_bus_attach_cdrom(PsxBus *bus, PsxCdrom *cdrom);
void psx_bus_attach_sio(PsxBus *bus, PsxSio *sio);
bool psx_bus_read8(const PsxBus *bus, uint32_t address, uint8_t *value);
bool psx_bus_read16(const PsxBus *bus, uint32_t address, uint16_t *value);
bool psx_bus_read32(const PsxBus *bus, uint32_t address, uint32_t *value);
bool psx_bus_write8(PsxBus *bus, uint32_t address, uint8_t value);
bool psx_bus_write16(PsxBus *bus, uint32_t address, uint16_t value);
bool psx_bus_write32(PsxBus *bus, uint32_t address, uint32_t value);
/* Retry queued DMA after a device makes transfer data available. */
bool psx_bus_retry_dma(PsxBus *bus);

#endif

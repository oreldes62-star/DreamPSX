#include "dreampsx/dma.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

int main(void)
{
    PsxDmaController dma = {0};
    uint32_t dicr = 0u;

    assert(psx_dma_init(&dma));

    /* Enable the DICR master gate and the completion IRQs for DMA3/CD-ROM
     * and DMA6/OTC. Completing one channel must not erase the other's flag. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 19u) | (1u << 22u)));
    assert(psx_dma_complete_channel(&dma, 6u));
    assert(psx_dma_complete_channel(&dma, 3u));

    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &dicr));
    assert((dicr & (1u << 30u)) != 0u);
    assert((dicr & (1u << 27u)) != 0u);
    assert((dicr & (1u << 31u)) != 0u);
    assert(psx_dma_irq_output(&dma));

    /* Acknowledge OTC6 only. DMA3's pending completion must keep the master
     * interrupt asserted until software acknowledges that independent flag. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 19u) | (1u << 22u) |
                           (1u << 30u)));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &dicr));
    assert((dicr & (1u << 30u)) == 0u);
    assert((dicr & (1u << 27u)) != 0u);
    assert((dicr & (1u << 31u)) != 0u);
    assert(psx_dma_irq_output(&dma));

    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 19u) | (1u << 22u) |
                           (1u << 27u)));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &dicr));
    assert((dicr & (1u << 27u)) == 0u);
    assert((dicr & (1u << 31u)) == 0u);
    assert(!psx_dma_irq_output(&dma));

    puts("dma irq independence tests passed");
    return 0;
}

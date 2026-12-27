#include "dreampsx/dma.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

int main(void)
{
    PsxDmaController dma = {0};
    uint32_t value = 0u;

    assert(psx_dma_init(&dma));

    /* CHCR chopping fields encode power-of-two DMA words and CPU cycles.
     * Decode them independently so the later bus scheduler can consume the
     * exact hardware windows without duplicating register bit arithmetic. */
    assert(!psx_dma_chopping_enabled(0u));
    assert(psx_dma_chopping_enabled(1u << 8u));
    for (uint32_t n = 0u; n < 8u; ++n) {
        const uint32_t control = (1u << 8u) | (n << 16u) |
                                 ((7u - n) << 20u);
        assert(psx_dma_chopping_dma_window(control) == (1u << n));
        assert(psx_dma_chopping_cpu_window(control) == (1u << (7u - n)));
    }
    assert(psx_dma_read32(&dma, PSX_DMA_DPCR_ADDR, &value));
    assert(value == 0x07654321u);
    /* DPCR has one four-bit field per channel: priority[2:0], enable[3]. */
    assert(!psx_dma_channel_enabled(&dma, 2u));
    assert(psx_dma_channel_priority(&dma, 2u) == 3u);
    assert(!psx_dma_channel_enabled(&dma, PSX_DMA_CHANNEL_COUNT));
    assert(psx_dma_channel_priority(&dma, PSX_DMA_CHANNEL_COUNT) == 0u);
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x07654b21u));
    assert(psx_dma_channel_enabled(&dma, 2u));
    assert(psx_dma_channel_priority(&dma, 2u) == 3u);
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x07654321u));
    /* Among enabled pending channels, lower priority number wins. Ties
     * resolve deterministically to the lower channel index. */
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x0000aac0u));
    assert(psx_dma_select_channel(&dma, (1u << 1u) | (1u << 2u) |
                                  (1u << 3u)) == 2);
    assert(psx_dma_select_channel(&dma, 1u << 6u) == -1);
    assert(psx_dma_select_channel(&dma, 0u) == -1);
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x0000a2c0u));
    assert(psx_dma_select_channel(&dma, (1u << 1u) | (1u << 2u) |
                                  (1u << 3u)) == 3);
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x000092c0u));
    assert(psx_dma_select_channel(&dma, (1u << 1u) | (1u << 2u) |
                                  (1u << 3u)) == 3);
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x07654321u));

    /* CHCR requests persist in discovery while DPCR temporarily blocks
     * arbitration; enabling the channel makes it immediately selectable. */
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x08u, 0x01000200u));
    assert(psx_dma_pending_mask(&dma) == 1u);
    assert(psx_dma_select_channel(&dma, psx_dma_pending_mask(&dma)) == -1);
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 8u));
    assert(psx_dma_select_channel(&dma, psx_dma_pending_mask(&dma)) == 0);
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x08u, 0u));

    /* The scheduler queue retains disabled requests and takes enabled
     * channels by priority, removing only the selected entry. */
    assert(psx_dma_enqueue_channel(&dma, 2u));
    assert(psx_dma_enqueue_channel(&dma, 1u));
    assert(psx_dma_enqueue_channel(&dma, 3u));
    assert(!psx_dma_enqueue_channel(&dma, PSX_DMA_CHANNEL_COUNT));
    assert(psx_dma_queued_mask(&dma) ==
           ((1u << 1u) | (1u << 2u) | (1u << 3u)));
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0u));
    assert(psx_dma_take_channel(&dma) == -1);
    assert(psx_dma_queued_mask(&dma) ==
           ((1u << 1u) | (1u << 2u) | (1u << 3u)));
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x0000aac0u));
    assert(psx_dma_take_channel(&dma) == 2);
    assert(psx_dma_queued_mask(&dma) == ((1u << 1u) | (1u << 3u)));
    assert(psx_dma_take_channel(&dma) == 3);
    assert(psx_dma_take_channel(&dma) == 1);
    assert(psx_dma_take_channel(&dma) == -1);

    /* Arbitration must use the current DPCR priorities, not the priority
     * snapshot from when a request first entered the queue. */
    assert(psx_dma_enqueue_channel(&dma, 1u));
    assert(psx_dma_enqueue_channel(&dma, 2u));
    assert(psx_dma_enqueue_channel(&dma, 3u));
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x0000aac0u));
    assert(psx_dma_take_channel(&dma) == 2);
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x0000a2c0u));
    assert(psx_dma_take_channel(&dma) == 3);
    assert(psx_dma_queued_mask(&dma) == (1u << 1u));
    psx_dma_reset(&dma);
    dma.dicr = 0x7fu << 16u;
    assert(psx_dma_queued_mask(&dma) == 0u);

    /* Queue refresh mirrors CHCR exactly: newly armed requests appear and
     * cancelled requests disappear, while DPCR enable remains separate. */
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x08u, 0x01000200u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u, 0x11000000u));
    psx_dma_refresh_queue(&dma);
    assert(psx_dma_queued_mask(&dma) == ((1u << 0u) | (1u << 2u)));
    assert(psx_dma_select_channel(&dma, psx_dma_queued_mask(&dma)) == -1);
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x08u, 0u));
    psx_dma_refresh_queue(&dma);
    assert(psx_dma_queued_mask(&dma) == (1u << 2u));
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR,
                           (1u << 11u) | (1u << 15u)));
    assert(psx_dma_select_channel(&dma, psx_dma_queued_mask(&dma)) == 2);

    /* Pending discovery honors CHCR start and sync mode; DPCR arbitration
     * is applied separately by the priority selector. */
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x00008888u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x18u, 0x01000200u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u, 0x01000000u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x38u, 0x01000400u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x48u, 0x01000200u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x08u, 0x01000600u));
    assert(psx_dma_pending_mask(&dma) == ((1u << 1u) | (1u << 3u) | (1u << 4u)));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u, 0x11000000u));
    assert(psx_dma_pending_mask(&dma) ==
           ((1u << 1u) | (1u << 2u) | (1u << 3u) | (1u << 4u)));
    assert(psx_dma_select_channel(&dma, psx_dma_pending_mask(&dma)) == 1);
    assert(psx_dma_pending_mask(NULL) == 0u);

    /* A request transitions queued -> active -> queued on abort, and
     * queued -> active -> completed on success. */
    psx_dma_reset(&dma);
    dma.dicr = 0x7fu << 16u;
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR,
                           (1u << 11u) | (1u << 15u)));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u, 0x11000000u));
    psx_dma_refresh_queue(&dma);
    assert(psx_dma_queued_mask(&dma) == (1u << 2u));
    assert(psx_dma_active_mask(&dma) == 0u);
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x38u,
                           0x01000200u));
    psx_dma_refresh_queue(&dma);
    assert(psx_dma_begin_channel(&dma) == 2);
    assert(psx_dma_queued_mask(&dma) == (1u << 3u));
    assert(psx_dma_active_mask(&dma) == (1u << 2u));
    /* Refreshing CHCR requests must not put an in-flight channel back into
     * the pending queue before its completion/abort transition. */
    psx_dma_refresh_queue(&dma);
    assert(psx_dma_queued_mask(&dma) == (1u << 3u));
    /* A second channel cannot claim the DMA bus while channel 2 is active. */
    assert(psx_dma_begin_channel(&dma) == -1);
    psx_dma_abort_channel(&dma, 2u);
    assert(psx_dma_active_mask(&dma) == 0u);
    assert(psx_dma_queued_mask(&dma) == ((1u << 2u) | (1u << 3u)));
    assert(psx_dma_begin_channel(&dma) == 2);
    assert(psx_dma_complete_channel(&dma, 2u));
    assert(psx_dma_active_mask(&dma) == 0u);
    assert(psx_dma_queued_mask(&dma) == (1u << 3u));
    assert(psx_dma_begin_channel(&dma) == 3);
    assert(psx_dma_active_mask(&dma) == (1u << 3u));
    assert(psx_dma_complete_channel(&dma, 3u));
    assert(psx_dma_active_mask(&dma) == 0u);
    assert(psx_dma_queued_mask(&dma) == 0u);
    assert(psx_dma_pending_mask(&dma) == 0u);
    /* Restore independent outstanding requests used by the completion
     * bookkeeping checks below; the lifecycle test intentionally reset DMA. */
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u, 0x11000000u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x38u, 0x01000200u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x48u, 0x01000200u));

    /* Successful completion retires CHCR and latches the channel IRQ flag. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 17u)));
    assert(psx_dma_complete_channel(&dma, 1u));
    assert(!psx_dma_complete_channel(&dma, PSX_DMA_CHANNEL_COUNT));
    assert(psx_dma_pending_mask(&dma) == ((1u << 2u) | (1u << 3u) | (1u << 4u)));
    assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x18u, &value));
    assert((value & (1u << 24u)) == 0u);
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 25u)) != 0u);
    assert((value & (1u << 31u)) != 0u);
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           0x7f000000u));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 31u)) == 0u);
    /* Clear the DICR control enables too; W1C only cleared status above. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR, 0u));

    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x07654321u));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert(value == 0u);

    /* Channel 2 is the GPU channel; each channel has MADR/BCR/CHCR. */
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x20u,
                           0x80123457u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x24u,
                           0x00030010u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u,
                           0x01000201u));
    assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x20u, &value));
    assert(value == 0x00123454u); /* MADR is 24-bit and word-aligned. */
    assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x24u, &value));
    assert(value == 0x00030010u);
    assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x28u, &value));
    assert(value == 0x01000201u);

    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR, 0x0fffffffu));
    assert(psx_dma_read32(&dma, PSX_DMA_DPCR_ADDR, &value));
    assert(value == 0x0fffffffu);

    /* DICR control bits are writable; channel flags are W1C. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR, 0x00ff0000u));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert(value == 0x00ff0000u);
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR, 0x81000000u));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert(value == 0u); /* DICR control bits are replaced by the write. */

    /* Master IRQ is derived from force-IRQ or enabled channel flags. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR, 1u << 15u));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 31u)) != 0u);
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR, 0u));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 31u)) == 0u);

    /* A channel flag only raises master IRQ when its channel and master
     * enables are both set. */
    dma.dicr = (1u << 23u) | (1u << 16u) | (1u << 24u);
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 31u)) != 0u);
    dma.dicr = (1u << 23u) | (1u << 24u);
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 31u)) == 0u);

    /* DICR keeps per-channel completion flags independent. Clearing one
     * W1C flag must not erase another channel's pending interrupt. */
    psx_dma_reset(&dma);
    dma.dicr = 0x7fu << 16u;
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 16u) | (1u << 18u)));
    assert(psx_dma_complete_channel(&dma, 0u));
    assert(psx_dma_complete_channel(&dma, 2u));
    assert(psx_dma_irq_output(&dma));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & ((1u << 24u) | (1u << 26u))) ==
           ((1u << 24u) | (1u << 26u)));
    assert((value & (1u << 31u)) != 0u);

    /* Acknowledge channel 0 only; channel 2 must continue asserting IRQ. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 16u) | (1u << 18u) |
                           (1u << 24u)));
    assert(psx_dma_irq_output(&dma));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 24u)) == 0u);
    assert((value & (1u << 26u)) != 0u);
    assert((value & (1u << 31u)) != 0u);

    /* Disabling the remaining channel suppresses the master IRQ and drops
     * its flag: a later enable must not replay an old completion. */
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 16u)));
    assert(!psx_dma_irq_output(&dma));
    assert(psx_dma_read32(&dma, PSX_DMA_DICR_ADDR, &value));
    assert((value & (1u << 26u)) == 0u);
    assert((value & (1u << 31u)) == 0u);

    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 16u) | (1u << 18u)));
    assert(!psx_dma_irq_output(&dma));
    assert(psx_dma_write32(&dma, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 16u) | (1u << 18u) |
                           (1u << 26u)));
    assert(!psx_dma_irq_output(&dma));

    assert(!psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x0cu, &value));
    assert(psx_dma_read32(&dma, PSX_DMA_DPCR_ADDR, &value));
    assert(value == 0x07654321u);
    assert(!psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 1u, &value));
    assert(!psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x0cu, 0u));

    psx_dma_reset(&dma);
    dma.dicr = 0x7fu << 16u;
    assert(psx_dma_data_words_transferred(&dma) == 0u);
    assert(psx_dma_manual_words_transferred(&dma) == 0u);
    assert(psx_dma_request_words_transferred(&dma) == 0u);
    assert(psx_dma_linked_list_words_transferred(&dma) == 0u);
    assert(psx_dma_linked_list_headers_read(&dma) == 0u);
    assert(psx_dma_data_words_transferred(NULL) == 0u);
    assert(psx_dma_manual_words_transferred(NULL) == 0u);
    assert(psx_dma_request_words_transferred(NULL) == 0u);
    assert(psx_dma_linked_list_words_transferred(NULL) == 0u);
    assert(psx_dma_linked_list_headers_read(NULL) == 0u);
    assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x28u, &value));
    assert(value == 0u);
    assert(psx_dma_read32(&dma, PSX_DMA_DPCR_ADDR, &value));
    assert(value == 0x07654321u);

    /* CD-ROM DMA3: transfer one complete ReadN sector into main RAM. */
    {
        PsxDmaController cd_dma = {0};
        PsxCdrom cdrom = {0};
        PsxMemory memory = {0};
        static uint8_t ram[PSX_RAM_SIZE];
        static uint8_t bios[PSX_BIOS_SIZE];
        static uint8_t iso[PSX_CDROM_SECTOR_SIZE];
        uint32_t word = 0u;

        for (unsigned i = 0u; i < sizeof(iso); ++i)
            iso[i] = (uint8_t)(i * 13u + 7u);

        assert(psx_dma_init(&cd_dma));
        cd_dma.dicr = 0x7fu << 16u;
        assert(psx_cdrom_init(&cdrom));
        assert(psx_memory_init(&memory, ram, sizeof(ram),
                               bios, sizeof(bios)));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));

        /* ReadN LBA 0 (00:02:00), then enable the data FIFO request. */
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_write8(&cdrom, PSX_CDROM_BASE_ADDR, 0u));

        /* DMA3 must be enabled in DPCR and force-started in burst mode. */
        assert(psx_dma_write32(&cd_dma, PSX_DMA_DPCR_ADDR,
                               cd_dma.dpcr | (1u << 15u)));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x30u, 0x100u));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x34u, 512u));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(psx_dma_execute_cdrom(&cd_dma, &memory, &cdrom));
        assert(cdrom.data_count == 0u);
        assert(psx_dma_cdrom_words_transferred(&cd_dma) == 512u);
        assert(psx_dma_data_words_transferred(&cd_dma) == 512u);
        assert(psx_memory_read32(&memory, 0x100u, &word));
        assert(word == ((uint32_t)iso[0] | ((uint32_t)iso[1] << 8u) |
                        ((uint32_t)iso[2] << 16u) |
                        ((uint32_t)iso[3] << 24u)));
        assert(psx_memory_read32(&memory, 0x8fcu, &word));
        assert(word == ((uint32_t)iso[2044] |
                        ((uint32_t)iso[2045] << 8u) |
                        ((uint32_t)iso[2046] << 16u) |
                        ((uint32_t)iso[2047] << 24u)));
        assert((cd_dma.dicr & (1u << 27u)) != 0u);
        assert((cd_dma.channel[3].chcr & (1u << 24u)) == 0u);

        /* A disabled DMA3 request must not consume the CD-ROM FIFO or
         * increment transfer counters. */
        cdrom.data_index = 0u;
        cdrom.data_count = 4u;
        cdrom.request = 0x80u;
        assert(psx_dma_write32(&cd_dma, PSX_DMA_DICR_ADDR, (1u << 27u) | (0x7fu << 16u)));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_DPCR_ADDR,
                               cd_dma.dpcr & ~(1u << 15u)));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x34u, 1u));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(psx_dma_execute_cdrom(&cd_dma, &memory, &cdrom));
        assert(cdrom.data_count == 4u);
        assert(psx_dma_cdrom_words_transferred(&cd_dma) == 512u);
        assert((cd_dma.dicr & (1u << 27u)) == 0u);

        assert(psx_dma_write32(&cd_dma, PSX_DMA_DPCR_ADDR,
                               cd_dma.dpcr | (1u << 15u)));
        /* An invalid destination must be rejected before the CD-ROM
         * FIFO is popped; the pending word and DMA cursor remain intact. */
        cdrom.data_index = 0u;
        cdrom.data_count = 4u;
        cdrom.request = 0x80u;
        cdrom.sector_data[0] = 0x12u;
        cdrom.sector_data[1] = 0x34u;
        cdrom.sector_data[2] = 0x56u;
        cdrom.sector_data[3] = 0x78u;
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x30u,
                               PSX_BIOS_BASE)); /* BIOS is readable, not DMA-writable. */
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x34u, 1u));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(!psx_dma_execute_cdrom(&cd_dma, &memory, &cdrom));
        assert(cdrom.data_index == 0u);
        assert(cdrom.data_count == 4u);
        assert(cd_dma.cdrom_words_transferred == 512u);
        /* MADR stores the 24-bit physical address, not the cached KSEG address. */
        assert(cd_dma.channel[3].madr == (PSX_BIOS_BASE & 0x00fffffcu));
        assert(cd_dma.channel[3].bcr == 1u);
        assert((cd_dma.channel[3].chcr & (1u << 24u)) != 0u);

        /* An undersupplied FIFO commits one word, then fails on the
         * second read. MADR must expose the exact committed position while
         * burst-mode BCR and CHCR remain available for diagnosis. */
        assert(psx_dma_write32(&cd_dma, PSX_DMA_DPCR_ADDR,
                               cd_dma.dpcr | (1u << 15u)));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x30u, 0x200u));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x34u, 2u));
        assert(psx_dma_write32(&cd_dma, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(!psx_dma_execute_cdrom(&cd_dma, &memory, &cdrom));
        assert(cdrom.data_count == 0u);
        assert(psx_dma_cdrom_words_transferred(&cd_dma) == 513u);
        assert(psx_memory_read32(&memory, 0x200u, &word));
        assert(word == 0x78563412u);
        assert((cd_dma.dicr & (1u << 27u)) == 0u);
        assert((cd_dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert(cd_dma.channel[3].madr == 0x204u);
        assert(cd_dma.channel[3].bcr == 1u);

        psx_cdrom_unmount(&cdrom);
    }

    /* DMA3 can now be serviced in bounded windows. MADR/BCR preserve
     * exact progress and the completion flag is deferred to the last window. */
    {
        PsxDmaController window_dma = {0};
        PsxCdrom window_cdrom = {0};
        PsxMemory window_memory = {0};
        static uint8_t window_ram[PSX_RAM_SIZE];
        static uint8_t window_bios[PSX_BIOS_SIZE];
        static uint8_t window_iso[PSX_CDROM_SECTOR_SIZE];
        bool completed = false;
        uint32_t word = 0u;

        for (unsigned i = 0u; i < sizeof(window_iso); ++i)
            window_iso[i] = (uint8_t)(i ^ 0x5au);
        assert(psx_dma_init(&window_dma));
        window_dma.dicr = 0x7fu << 16u;
        assert(psx_cdrom_init(&window_cdrom));
        assert(psx_memory_init(&window_memory, window_ram,
                               sizeof(window_ram), window_bios,
                               sizeof(window_bios)));
        assert(psx_cdrom_mount_iso(&window_cdrom, window_iso,
                                   sizeof(window_iso)));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(window_cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_write8(&window_cdrom, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_dma_write32(&window_dma, PSX_DMA_DPCR_ADDR,
                               window_dma.dpcr | (1u << 15u)));
        assert(psx_dma_write32(&window_dma, PSX_DMA_BASE_ADDR + 0x30u,
                               0x400u));
        assert(psx_dma_write32(&window_dma, PSX_DMA_BASE_ADDR + 0x34u, 8u));
        assert(psx_dma_write32(&window_dma, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));

        assert(psx_dma_execute_cdrom_window(&window_dma, &window_memory,
                                             &window_cdrom, 3u, &completed));
        assert(!completed);
        assert(window_dma.channel[3].madr == 0x40cu);
        assert(window_dma.channel[3].bcr == 5u);
        assert(window_cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 12u);
        assert((window_dma.dicr & (1u << 27u)) == 0u);
        assert((window_dma.channel[3].chcr & (1u << 24u)) != 0u);

        assert(psx_dma_execute_cdrom_window(&window_dma, &window_memory,
                                             &window_cdrom, 3u, &completed));
        assert(!completed);
        assert(window_dma.channel[3].madr == 0x418u);
        assert(window_dma.channel[3].bcr == 2u);
        assert(window_dma.cdrom_words_transferred == 6u);

        assert(psx_dma_execute_cdrom_window(&window_dma, &window_memory,
                                             &window_cdrom, 3u, &completed));
        assert(completed);
        assert(window_dma.channel[3].madr == 0x420u);
        assert(window_dma.channel[3].bcr == 0u);
        assert(window_cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 32u);
        assert(window_dma.cdrom_words_transferred == 8u);
        assert((window_dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((window_dma.dicr & (1u << 27u)) != 0u);
        assert(psx_memory_read32(&window_memory, 0x400u, &word));
        assert(word == ((uint32_t)window_iso[0] |
                        ((uint32_t)window_iso[1] << 8u) |
                        ((uint32_t)window_iso[2] << 16u) |
                        ((uint32_t)window_iso[3] << 24u)));
        assert(psx_memory_read32(&window_memory, 0x41cu, &word));
        assert(word == ((uint32_t)window_iso[28] |
                        ((uint32_t)window_iso[29] << 8u) |
                        ((uint32_t)window_iso[30] << 16u) |
                        ((uint32_t)window_iso[31] << 24u)));
        psx_cdrom_unmount(&window_cdrom);
    }

    /* GPU linked-list malformed chains must fail without retiring CHCR
     * or setting the completion flag. First exercise an unaligned next
     * pointer after a valid packet payload. */
    {
        PsxDmaController gpu_dma = {0};
        PsxMemory gpu_memory = {0};
        PsxGpu gpu = {0};
        static uint8_t gpu_ram[PSX_RAM_SIZE];
        static uint8_t gpu_bios[PSX_BIOS_SIZE];
        static uint16_t gpu_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
        uint32_t word = 0u;

        assert(psx_dma_init(&gpu_dma));
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&gpu_memory, gpu_ram, sizeof(gpu_ram),
                               gpu_bios, sizeof(gpu_bios)));
        assert(psx_gpu_init(&gpu, gpu_vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        assert(psx_memory_write32(&gpu_memory, 0x100u,
                                  (1u << 24u) | 0x121u));
        assert(psx_memory_write32(&gpu_memory, 0x104u, 0x00000000u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));
        assert(!psx_dma_execute_gpu_linked_list(&gpu_dma, &gpu_memory, &gpu));
        assert(psx_dma_linked_list_headers_read(&gpu_dma) == 1u);
        assert(psx_dma_linked_list_words_transferred(&gpu_dma) == 1u);
        assert(psx_dma_data_words_transferred(&gpu_dma) == 1u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert((gpu_dma.dicr & (1u << 26u)) == 0u);
        assert(psx_dma_read32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u, &word));
        assert(word == 0x100u);

        /* Any next-header address with bit 23 set ends the list, like the
         * hardware (psyqo links its last packet this way), and MADR keeps it.
         * The same list must be accepted in FIFO direction (GP1(04h) = 1). */
        psx_dma_reset(&gpu_dma);
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
        assert(psx_gpu_gp1_write(&gpu, 0x04000001u));
        assert(psx_memory_write32(&gpu_memory, 0x100u,
                                  (1u << 24u) | 0x00800000u));
        assert(psx_memory_write32(&gpu_memory, 0x104u, 0x00000000u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));
        assert(psx_dma_execute_gpu_linked_list(&gpu_dma, &gpu_memory, &gpu));
        assert(psx_dma_linked_list_headers_read(&gpu_dma) == 1u);
        assert(psx_dma_linked_list_words_transferred(&gpu_dma) == 1u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert((gpu_dma.dicr & (1u << 26u)) != 0u);

        /* A self-referential packet is a permanent cycle. It must fail
         * immediately after its payload, not consume the 65,536-header
         * defensive packet-count budget. */
        psx_dma_reset(&gpu_dma);
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        assert(psx_memory_write32(&gpu_memory, 0x100u,
                                  (1u << 24u) | 0x100u));
        assert(psx_memory_write32(&gpu_memory, 0x104u, 0xe1000000u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));
        assert(!psx_dma_execute_gpu_linked_list(&gpu_dma, &gpu_memory, &gpu));
        assert(psx_dma_linked_list_headers_read(&gpu_dma) == 1u);
        assert(psx_dma_linked_list_words_transferred(&gpu_dma) == 1u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert((gpu_dma.dicr & (1u << 26u)) == 0u);

        /* Mode allege : une liste de trois paquets qui tourne en rond est coupee apres quelques tours, et le transfert se termine
         * (Tekken 3 au moment du K.O.). */
        {
            bool finished = false;
            psx_dma_reset(&gpu_dma);
            gpu_dma.direct = true;
            assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
            assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
            for (uint32_t k = 0u; k < 3u; ++k) {
                assert(psx_memory_write32(&gpu_memory, 0x100u + 8u * k, (1u << 24u) | (k == 2u ? 0x100u : 0x108u + 8u * k)));
                assert(psx_memory_write32(&gpu_memory, 0x104u + 8u * k, 0xe1000000u));
            }
            assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR, gpu_dma.dpcr | (1u << 11u)));
            assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u, 0x100u));
            assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u, (1u << 24u) | (2u << 9u) | 1u));
            assert(psx_dma_execute_gpu_linked_list_fifo_window(&gpu_dma, &gpu_memory, &gpu, 16u, &finished));
            assert(finished && (gpu_dma.channel[2].chcr & (1u << 24u)) == 0u);
            assert(psx_dma_linked_list_headers_read(&gpu_dma) < 1024u);
            gpu_dma.direct = false;
        }

        /* A two-header cycle must also abort without replaying the first
         * packet a second time. */
        psx_dma_reset(&gpu_dma);
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        assert(psx_memory_write32(&gpu_memory, 0x100u,
                                  (1u << 24u) | 0x120u));
        assert(psx_memory_write32(&gpu_memory, 0x104u, 0xe1000000u));
        assert(psx_memory_write32(&gpu_memory, 0x120u,
                                  (1u << 24u) | 0x100u));
        assert(psx_memory_write32(&gpu_memory, 0x124u, 0xe2000000u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));
        assert(!psx_dma_execute_gpu_linked_list(&gpu_dma, &gpu_memory, &gpu));
        assert(psx_dma_linked_list_headers_read(&gpu_dma) == 2u);
        assert(psx_dma_linked_list_words_transferred(&gpu_dma) == 2u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert((gpu_dma.dicr & (1u << 26u)) == 0u);

        /* A three-header cycle is caught by the bounded recent-address
         * window before the first packet is replayed. */
        psx_dma_reset(&gpu_dma);
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        assert(psx_memory_write32(&gpu_memory, 0x100u,
                                  (1u << 24u) | 0x120u));
        assert(psx_memory_write32(&gpu_memory, 0x104u, 0xe1000000u));
        assert(psx_memory_write32(&gpu_memory, 0x120u,
                                  (1u << 24u) | 0x140u));
        assert(psx_memory_write32(&gpu_memory, 0x124u, 0xe2000000u));
        assert(psx_memory_write32(&gpu_memory, 0x140u,
                                  (1u << 24u) | 0x100u));
        assert(psx_memory_write32(&gpu_memory, 0x144u, 0xe3000000u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));
        assert(!psx_dma_execute_gpu_linked_list(&gpu_dma, &gpu_memory, &gpu));
        assert(psx_dma_linked_list_headers_read(&gpu_dma) == 3u);
        assert(psx_dma_linked_list_words_transferred(&gpu_dma) == 3u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert((gpu_dma.dicr & (1u << 26u)) == 0u);

        /* The eight-entry recent-address window must catch a cycle whose
         * length exactly fills that window, including zero-payload packets. */
        psx_dma_reset(&gpu_dma);
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        for (uint32_t packet = 0u; packet < 8u; ++packet) {
            const uint32_t packet_address = 0x100u + packet * 0x20u;
            const uint32_t next_address =
                packet == 7u ? 0x100u : packet_address + 0x20u;
            assert(psx_memory_write32(&gpu_memory, packet_address,
                                      next_address));
        }
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));
        assert(!psx_dma_execute_gpu_linked_list(&gpu_dma, &gpu_memory, &gpu));
        assert(psx_dma_linked_list_headers_read(&gpu_dma) == 8u);
        assert(psx_dma_linked_list_words_transferred(&gpu_dma) == 0u);
        /* The last unique packet remains the visible MADR when the
         * repeated first header is rejected before being fetched again. */
        assert(gpu_dma.channel[2].madr == 0x1e0u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert((gpu_dma.dicr & (1u << 26u)) == 0u);
    }

    /* SyncMode 0 manual GPU burst transfers retain the programmed MADR,
     * even when a short GPUREAD FIFO aborts after partial progress. */
    {
        PsxDmaController gpu_dma = {0};
        PsxMemory gpu_memory = {0};
        PsxGpu gpu = {0};
        static uint8_t gpu_ram[PSX_RAM_SIZE];
        static uint8_t gpu_bios[PSX_BIOS_SIZE];
        static uint16_t gpu_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
        uint32_t word = 0u;

        assert(psx_dma_init(&gpu_dma));
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&gpu_memory, gpu_ram, sizeof(gpu_ram),
                               gpu_bios, sizeof(gpu_bios)));
        assert(psx_gpu_init(&gpu, gpu_vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        gpu.dma_direction = 3u;
        gpu.transfer_mode = PSX_GPU_TRANSFER_VRAM_TO_CPU;
        gpu.transfer_width = 4u;
        gpu.transfer_height = 1u;
        gpu.transfer_pixel_count = 4u;
        gpu.transfer_pixel_index = 0u;
        gpu_vram[0] = 0x1234u;
        gpu_vram[1] = 0x5678u;
        gpu_vram[2] = 0x9abcu;
        gpu_vram[3] = 0xdef0u;

        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x24u, 3u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u)));
        assert(!psx_dma_execute_gpu_manual(&gpu_dma, &gpu_memory, &gpu));
        assert(psx_dma_manual_words_transferred(&gpu_dma) == 2u);
        assert(gpu_dma.channel[2].madr == 0x100u);
        assert(gpu_dma.channel[2].bcr == 3u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert(psx_memory_read32(&gpu_memory, 0x100u, &word));
        assert(word == 0x56781234u);
        assert(psx_memory_read32(&gpu_memory, 0x104u, &word));
        assert(word == 0xdef09abcu);
    }

    /* A chopped manual GPU transfer advances MADR/BCR one DMA window
     * at a time and only retires CHCR after the final window. */
    {
        PsxDmaController gpu_dma = {0};
        PsxMemory gpu_memory = {0};
        PsxGpu gpu = {0};
        static uint8_t gpu_ram[PSX_RAM_SIZE];
        static uint8_t gpu_bios[PSX_BIOS_SIZE];
        static uint16_t gpu_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
        bool completed = false;

        assert(psx_dma_init(&gpu_dma));
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&gpu_memory, gpu_ram, sizeof(gpu_ram),
                               gpu_bios, sizeof(gpu_bios)));
        assert(psx_gpu_init(&gpu, gpu_vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        assert(psx_memory_write32(&gpu_memory, 0x100u, 0xe1000000u));
        assert(psx_memory_write32(&gpu_memory, 0x104u, 0xe2000000u));
        assert(psx_memory_write32(&gpu_memory, 0x108u, 0xe3000000u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x24u, 3u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u) | (1u << 8u) |
                               (1u << 16u) | 1u));

        assert(psx_dma_execute_gpu_manual_window(&gpu_dma, &gpu_memory,
                                                  &gpu, &completed));
        assert(!completed);
        assert(gpu_dma.channel[2].madr == 0x108u);
        assert(gpu_dma.channel[2].bcr == 1u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert(psx_dma_manual_words_transferred(&gpu_dma) == 2u);

        assert(psx_dma_execute_gpu_manual_window(&gpu_dma, &gpu_memory,
                                                  &gpu, &completed));
        assert(completed);
        assert(gpu_dma.channel[2].madr == 0x10cu);
        assert(gpu_dma.channel[2].bcr == 0u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert(psx_dma_manual_words_transferred(&gpu_dma) == 3u);
    }

    /* GPU request-mode DMA must pause on a full GP0 FIFO without
     * advancing MADR/BCR, then resume from the first unaccepted word. */
    {
        PsxDmaController gpu_dma = {0};
        PsxMemory gpu_memory = {0};
        PsxGpu gpu = {0};
        static uint8_t gpu_ram[PSX_RAM_SIZE];
        static uint8_t gpu_bios[PSX_BIOS_SIZE];
        static uint16_t gpu_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
        bool completed = false;
        size_t serviced = 0u;
        uint32_t word;

        assert(psx_dma_init(&gpu_dma));
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&gpu_memory, gpu_ram, sizeof(gpu_ram),
                               gpu_bios, sizeof(gpu_bios)));
        assert(psx_gpu_init(&gpu, gpu_vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        for (uint32_t i = 0u; i < 8u; ++i)
            assert(psx_memory_write32(&gpu_memory, 0x300u + i * 4u,
                                      0xe1001000u + i));
        /* Leave four FIFO slots available to force partial DMA progress. */
        for (uint32_t i = 0u; i < 12u; ++i)
            assert(psx_gpu_gp0_enqueue(&gpu, 0xe1000000u + i));
        assert(psx_gpu_gp0_pending(&gpu) == 12u);

        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x300u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x24u,
                               0x00010008u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 9u) | 1u));

        /* Four slots are committed before backpressure. Progress must
         * update MADR and the current BCR block remainder. */
        assert(psx_dma_execute_gpu_request_window_fifo(
                   &gpu_dma, &gpu_memory, &gpu, 8u, &completed));
        assert(!completed);
        assert(gpu_dma.channel[2].madr == 0x310u);
        assert(gpu_dma.channel[2].bcr == 0x00010004u);
        assert(psx_dma_request_words_transferred(&gpu_dma) == 4u);
        assert(psx_gpu_gp0_pending(&gpu) == 16u);

        /* Free eight slots, then resume at word four without replay. */
        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 8u);
        assert(psx_dma_execute_gpu_request_window_fifo(
                   &gpu_dma, &gpu_memory, &gpu, 8u, &completed));
        assert(completed);
        assert(gpu_dma.channel[2].madr == 0x320u);
        assert(gpu_dma.channel[2].bcr == 0u);
        assert(psx_dma_request_words_transferred(&gpu_dma) == 8u);
        assert(psx_dma_data_words_transferred(&gpu_dma) == 8u);
        assert(psx_gpu_gp0_pending(&gpu) == 12u);
        for (uint32_t i = 0u; i < 4u; ++i) {
            const unsigned slot = (gpu.gp0_fifo_read + 8u + i) & 15u;
            assert(gpu.gp0_fifo[slot] == 0xe1001004u + i);
        }
        assert(psx_memory_read32(&gpu_memory, 0x31cu, &word));
        assert(word == 0xe1001007u);
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert((gpu_dma.dicr & (1u << 26u)) != 0u);
    }

    /* GPU request DMA keeps BCR block geometry when FIFO pressure
     * interrupts a window at and across block boundaries. */
    {
        PsxDmaController gpu_dma = {0};
        PsxMemory gpu_memory = {0};
        PsxGpu gpu = {0};
        static uint8_t gpu_ram[PSX_RAM_SIZE];
        static uint8_t gpu_bios[PSX_BIOS_SIZE];
        static uint16_t gpu_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
        bool completed = false;
        size_t serviced = 0u;

        assert(psx_dma_init(&gpu_dma));
        gpu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&gpu_memory, gpu_ram, sizeof(gpu_ram),
                               gpu_bios, sizeof(gpu_bios)));
        assert(psx_gpu_init(&gpu, gpu_vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
        for (uint32_t i = 0u; i < 30u; ++i)
            assert(psx_memory_write32(&gpu_memory, 0x500u + i * 4u,
                                      0xe1002000u + i));
        for (uint32_t i = 0u; i < 6u; ++i)
            assert(psx_gpu_gp0_enqueue(&gpu, 0xe1000000u + i));

        assert(psx_dma_write32(&gpu_dma, PSX_DMA_DPCR_ADDR,
                               gpu_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x500u));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x24u,
                               0x0003000au));
        assert(psx_dma_write32(&gpu_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 9u) | 1u));

        /* Ten words fill the FIFO exactly and retire the first BCR block. */
        assert(psx_dma_execute_gpu_request_window_fifo(
                   &gpu_dma, &gpu_memory, &gpu, 16u, &completed));
        assert(!completed);
        assert(gpu_dma.channel[2].madr == 0x528u);
        assert(gpu_dma.channel[2].bcr == 0x0002000au);
        assert(psx_dma_request_words_transferred(&gpu_dma) == 10u);

        /* Eight words resume block two but leave its final two words. */
        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 8u);
        assert(psx_dma_execute_gpu_request_window_fifo(
                   &gpu_dma, &gpu_memory, &gpu, 16u, &completed));
        assert(!completed);
        assert(gpu_dma.channel[2].madr == 0x548u);
        assert(gpu_dma.channel[2].bcr == 0x00020002u);
        assert(psx_dma_request_words_transferred(&gpu_dma) == 18u);

        /* The next yield crosses the block boundary and enters block three. */
        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 8u);
        assert(psx_dma_execute_gpu_request_window_fifo(
                   &gpu_dma, &gpu_memory, &gpu, 16u, &completed));
        assert(!completed);
        assert(gpu_dma.channel[2].madr == 0x568u);
        assert(gpu_dma.channel[2].bcr == 0x00010004u);
        assert(psx_dma_request_words_transferred(&gpu_dma) == 26u);

        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 8u);
        assert(psx_dma_execute_gpu_request_window_fifo(
                   &gpu_dma, &gpu_memory, &gpu, 16u, &completed));
        assert(completed);
        assert(gpu_dma.channel[2].madr == 0x578u);
        assert(gpu_dma.channel[2].bcr == 0u);
        assert(psx_dma_request_words_transferred(&gpu_dma) == 30u);
        assert(psx_gpu_gp0_pending(&gpu) == 12u);
        for (uint32_t i = 0u; i < 4u; ++i) {
            const unsigned slot = (gpu.gp0_fifo_read + 8u + i) & 15u;
            assert(gpu.gp0_fifo[slot] == 0xe100201au + i);
        }
        assert((gpu_dma.channel[2].chcr & (1u << 24u)) == 0u);
    }

    /* Channel 6 OTC constructs the descending ordering table used by
     * PS1 renderers. The final node must contain the 24-bit end marker. */
    {
        PsxDmaController otc_dma = {0};
        PsxMemory otc_memory = {0};
        static uint8_t otc_ram[PSX_RAM_SIZE];
        static uint8_t otc_bios[PSX_BIOS_SIZE];
        uint32_t node = 0u;

        assert(psx_dma_init(&otc_dma));
        otc_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&otc_memory, otc_ram, sizeof(otc_ram),
                               otc_bios, sizeof(otc_bios)));
        assert(psx_dma_write32(&otc_dma, PSX_DMA_DPCR_ADDR,
                               otc_dma.dpcr | (1u << 27u)));
        assert(psx_dma_write32(&otc_dma, PSX_DMA_BASE_ADDR + 0x60u,
                               0x1200u));
        assert(psx_dma_write32(&otc_dma, PSX_DMA_BASE_ADDR + 0x64u, 3u));
        assert(psx_dma_write32(&otc_dma, PSX_DMA_BASE_ADDR + 0x68u,
                               0x11000002u));
        assert(psx_dma_execute_otc(&otc_dma, &otc_memory));

        assert(psx_memory_read32(&otc_memory, 0x1200u, &node));
        assert(node == 0x11fcu);
        assert(psx_memory_read32(&otc_memory, 0x11fcu, &node));
        assert(node == 0x11f8u);
        assert(psx_memory_read32(&otc_memory, 0x11f8u, &node));
        assert(node == 0x00ffffffu);
        assert(otc_dma.channel[6].madr == 0x11f4u);
        assert((otc_dma.channel[6].bcr & 0xffffu) == 0u);
        assert((otc_dma.channel[6].chcr & (1u << 24u)) == 0u);
        assert((otc_dma.dicr & (1u << 30u)) != 0u);
        assert(psx_dma_data_words_transferred(&otc_dma) == 3u);
    }


    /* SPU channel 4 transfers two little-endian 16-bit cells per 32-bit
     * DMA word. Validate both directions and the SPU transfer cursor. */
    {
        PsxDmaController spu_dma = {0};
        PsxMemory spu_memory = {0};
        PsxSpu spu = {0};
        static uint8_t spu_ram[PSX_RAM_SIZE];
        static uint8_t spu_bios[PSX_BIOS_SIZE];
        uint32_t transferred = 0u;

        assert(psx_dma_init(&spu_dma));
        spu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&spu_memory, spu_ram, sizeof(spu_ram),
                               spu_bios, sizeof(spu_bios)));
        assert(psx_spu_init(&spu));
        assert(psx_memory_write32(&spu_memory, 0x200u, 0x1234abcdu));
        assert(psx_memory_write32(&spu_memory, 0x204u, 0x5678def0u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_DPCR_ADDR,
                               spu_dma.dpcr | (1u << 19u)));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x200u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u, 2u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000001u));
        assert(psx_dma_execute_spu_manual(&spu_dma, &spu_memory, &spu));
        assert(spu.ram[0x200u] == 0xcdu && spu.ram[0x201u] == 0xabu);
        assert(spu.ram[0x202u] == 0x34u && spu.ram[0x203u] == 0x12u);
        assert(spu.ram[0x204u] == 0xf0u && spu.ram[0x205u] == 0xdeu);
        assert(spu.ram[0x206u] == 0x78u && spu.ram[0x207u] == 0x56u);
        assert(spu_dma.channel[4].madr == 0x208u);
        assert(spu_dma.channel[4].bcr == 0u);
        assert((spu_dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((spu_dma.dicr & (1u << 28u)) != 0u);

        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x300u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u, 2u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000000u));
        assert(psx_dma_execute_spu_manual(&spu_dma, &spu_memory, &spu));
        assert(psx_memory_read32(&spu_memory, 0x300u, &transferred));
        assert(transferred == 0x1234abcdu);
        assert(psx_memory_read32(&spu_memory, 0x304u, &transferred));
        assert(transferred == 0x5678def0u);
        assert(spu_dma.channel[4].madr == 0x308u);
        assert(spu_dma.channel[4].bcr == 0u);

        /* The SPU transfer cursor wraps at the 512 KiB RAM boundary. */
        assert(psx_memory_write32(&spu_memory, 0x500u, 0x11223344u));
        assert(psx_memory_write32(&spu_memory, 0x504u, 0x55667788u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0xffffu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x500u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u, 2u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000001u));
        assert(psx_dma_execute_spu_manual(&spu_dma, &spu_memory, &spu));
        assert(spu.ram[0x7fff8u] == 0x44u);
        assert(spu.ram[0x7fff9u] == 0x33u);
        assert(spu.ram[0x7fffau] == 0x22u);
        assert(spu.ram[0x7fffbu] == 0x11u);
        assert(spu.ram[0x7fffcu] == 0x88u);
        assert(spu.ram[0x7fffdu] == 0x77u);
        assert(spu.ram[0x7fffeu] == 0x66u);
        assert(spu.ram[0x7ffffu] == 0x55u);
        assert(spu.ram[0x0000u] == 0u);
    }

    /* SPU DMA chopping yields after each programmed payload window and
     * only raises completion IRQ after the final word. */
    {
        PsxDmaController spu_dma = {0};
        PsxMemory spu_memory = {0};
        PsxSpu spu = {0};
        static uint8_t spu_ram[PSX_RAM_SIZE];
        static uint8_t spu_bios[PSX_BIOS_SIZE];
        bool completed = false;

        assert(psx_dma_init(&spu_dma));
        spu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&spu_memory, spu_ram, sizeof(spu_ram),
                               spu_bios, sizeof(spu_bios)));
        assert(psx_spu_init(&spu));
        assert(psx_memory_write32(&spu_memory, 0x600u, 0x01020304u));
        assert(psx_memory_write32(&spu_memory, 0x604u, 0x11121314u));
        assert(psx_memory_write32(&spu_memory, 0x608u, 0x21222324u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0080u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_DPCR_ADDR,
                               spu_dma.dpcr | (1u << 19u)));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x600u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u, 3u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11010101u));

        assert(psx_dma_execute_spu_manual_window(&spu_dma, &spu_memory,
                                                  &spu, &completed));
        assert(!completed);
        assert(spu_dma.channel[4].madr == 0x608u);
        assert(spu_dma.channel[4].bcr == 1u);
        assert((spu_dma.channel[4].chcr & (1u << 24u)) != 0u);
        assert(spu_dma.manual_words_transferred == 2u);
        assert(spu.ram[0x400u] == 0x04u && spu.ram[0x404u] == 0x14u);

        assert(psx_dma_execute_spu_manual_window(&spu_dma, &spu_memory,
                                                  &spu, &completed));
        assert(completed);
        assert(spu_dma.channel[4].madr == 0x60cu);
        assert(spu_dma.channel[4].bcr == 0u);
        assert((spu_dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((spu_dma.dicr & (1u << 28u)) != 0u);
        assert(spu_dma.manual_words_transferred == 3u);
    }

    /* A wrong SPUCNT transfer mode must not consume RAM or complete CHCR. */
    {
        PsxDmaController spu_dma = {0};
        PsxMemory spu_memory = {0};
        PsxSpu spu = {0};
        static uint8_t spu_ram[PSX_RAM_SIZE];
        static uint8_t spu_bios[PSX_BIOS_SIZE];
        assert(psx_dma_init(&spu_dma));
        spu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&spu_memory, spu_ram, sizeof(spu_ram),
                               spu_bios, sizeof(spu_bios)));
        assert(psx_spu_init(&spu));
        assert(psx_memory_write32(&spu_memory, 0x400u, 0xaabbccddu));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_DPCR_ADDR,
                               spu_dma.dpcr | (1u << 19u)));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x400u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u, 1u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000001u));
        assert(!psx_dma_execute_spu_manual(&spu_dma, &spu_memory, &spu));
        assert(spu_dma.channel[4].madr == 0x400u);
        assert(spu_dma.channel[4].bcr == 1u);
        assert((spu_dma.channel[4].chcr & (1u << 24u)) != 0u);
        assert(spu.ram[0x000u] == 0u && spu.ram[0x001u] == 0u);
    }

    /* Channel-4 request mode pauses at a full FIFO and resumes the same
     * programmed block after the SPU consumes its first 16 DMA words. */
    {
        PsxDmaController spu_dma = {0};
        PsxMemory spu_memory = {0};
        PsxSpu spu = {0};
        static uint8_t spu_ram[PSX_RAM_SIZE];
        static uint8_t spu_bios[PSX_BIOS_SIZE];
        bool completed = false;
        size_t serviced = 0u;
        uint32_t word;
        assert(psx_dma_init(&spu_dma));
        spu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&spu_memory, spu_ram, sizeof(spu_ram),
                               spu_bios, sizeof(spu_bios)));
        assert(psx_spu_init(&spu));
        for (uint32_t i = 0u; i < 32u; ++i)
            assert(psx_memory_write32(&spu_memory, 0x800u + i * 4u,
                                      0x90000000u + i));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_DPCR_ADDR,
                               spu_dma.dpcr | (1u << 19u)));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x800u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u,
                               0x00010020u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000201u));
        assert(psx_dma_execute_spu_request_block(&spu_dma, &spu_memory,
                                                  &spu, &completed));
        assert(!completed);
        assert(spu_dma.channel[4].madr == 0x840u);
        assert(spu_dma.spu_request_block_words_remaining == 16u);
        assert(psx_spu_fifo_count(&spu) == PSX_SPU_FIFO_CAPACITY);
        /* The next request opportunity services the full FIFO block,
         * then resumes the remaining half of the programmed block. */
        assert(psx_dma_execute_spu_request_block(&spu_dma, &spu_memory,
                                                  &spu, &completed));
        assert(completed);
        assert(spu_dma.channel[4].madr == 0x880u);
        assert(spu.ram[0x800u] == 0x00u && spu.ram[0x801u] == 0x00u);
        assert(spu_dma.spu_request_block_words_remaining == 0u);
        assert((spu_dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((spu_dma.channel[4].bcr >> 16u) == 0u);
        assert((spu_dma.dicr & (1u << 28u)) != 0u);
        assert(psx_spu_fifo_service_block(&spu, &serviced));
        assert(serviced == PSX_SPU_FIFO_CAPACITY);
        assert(psx_memory_read32(&spu_memory, 0x87cu, &word));
        assert(word == 0x9000001fu);
    }

    /* Request-mode SPU reads first refill an empty FIFO from SPU RAM, then
     * copy the complete 16-word block into main RAM. */
    {
        PsxDmaController spu_dma = {0};
        PsxMemory spu_memory = {0};
        PsxSpu spu = {0};
        static uint8_t spu_ram[PSX_RAM_SIZE];
        static uint8_t spu_bios[PSX_BIOS_SIZE];
        bool completed = false;
        uint32_t word;
        assert(psx_dma_init(&spu_dma));
        spu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&spu_memory, spu_ram, sizeof(spu_ram),
                               spu_bios, sizeof(spu_bios)));
        assert(psx_spu_init(&spu));
        for (uint32_t i = 0u; i < PSX_SPU_FIFO_CAPACITY; ++i) {
            spu.ram[0x800u + i * 2u] = (uint8_t)i;
            spu.ram[0x801u + i * 2u] = (uint8_t)(0x80u + i);
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_DPCR_ADDR,
                               spu_dma.dpcr | (1u << 19u)));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x1000u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u,
                               0x00010010u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000200u));
        assert(psx_dma_execute_spu_request_block(&spu_dma, &spu_memory,
                                                  &spu, &completed));
        assert(completed);
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(spu_dma.channel[4].madr == 0x1040u);
        assert(psx_memory_read32(&spu_memory, 0x1000u, &word));
        assert(word == 0x81018000u);
        assert(psx_memory_read32(&spu_memory, 0x103cu, &word));
        assert(word == 0x9f1f9e1eu);
        assert((spu_dma.dicr & (1u << 28u)) != 0u);
    }

    /* FIFO-backed linked-list DMA resumes in the middle of a large
     * packet, then follows the next header exactly once. */
    {
        PsxDmaController linked_dma = {0};
        PsxMemory linked_memory = {0};
        PsxGpu linked_gpu = {0};
        static uint8_t linked_ram[PSX_RAM_SIZE];
        static uint8_t linked_bios[PSX_BIOS_SIZE];
        static uint16_t linked_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
        bool completed = false;
        size_t serviced = 0u;

        assert(psx_dma_init(&linked_dma));
        linked_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&linked_memory, linked_ram, sizeof(linked_ram),
                               linked_bios, sizeof(linked_bios)));
        assert(psx_gpu_init(&linked_gpu, linked_vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        assert(psx_gpu_gp1_write(&linked_gpu, 0x04000002u));
        assert(psx_memory_write32(&linked_memory, 0x100u,
                                  (20u << 24u) | 0x200u));
        for (uint32_t i = 0u; i < 20u; ++i)
            assert(psx_memory_write32(&linked_memory, 0x104u + i * 4u, 0u));
        assert(psx_memory_write32(&linked_memory, 0x200u,
                                  (1u << 24u) | 0x00ffffffu));
        assert(psx_memory_write32(&linked_memory, 0x204u, 0u));
        assert(psx_dma_write32(&linked_dma, PSX_DMA_DPCR_ADDR,
                               linked_dma.dpcr | (1u << 11u)));
        assert(psx_dma_write32(&linked_dma, PSX_DMA_BASE_ADDR + 0x20u,
                               0x100u));
        assert(psx_dma_write32(&linked_dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));

        assert(psx_dma_execute_gpu_linked_list_fifo_window(
            &linked_dma, &linked_memory, &linked_gpu, 16u, &completed));
        assert(!completed);
        assert(psx_gpu_gp0_pending(&linked_gpu) == 16u);
        assert(psx_dma_linked_list_words_transferred(&linked_dma) == 16u);
        assert(psx_dma_linked_list_headers_read(&linked_dma) == 1u);

        assert(psx_dma_execute_gpu_linked_list_fifo_window(
            &linked_dma, &linked_memory, &linked_gpu, 16u, &completed));
        assert(!completed);
        assert(linked_dma.gpu_linked_fifo_waiting);
        assert(linked_dma.gpu_linked_payload_address == 0x144u);
        assert(psx_dma_linked_list_headers_read(&linked_dma) == 1u);
        assert(psx_gpu_gp0_service(&linked_gpu, 16u, &serviced));
        assert(serviced == 16u);

        /* The endpoint itself clears backpressure after the FIFO drains. */
        assert(psx_dma_execute_gpu_linked_list_fifo_window(
            &linked_dma, &linked_memory, &linked_gpu, 16u, &completed));
        assert(completed);
        assert(psx_gpu_gp0_pending(&linked_gpu) == 5u);
        assert(psx_dma_linked_list_words_transferred(&linked_dma) == 21u);
        assert(psx_dma_linked_list_headers_read(&linked_dma) == 2u);
        assert((linked_dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert((linked_dma.dicr & (1u << 26u)) != 0u);
    }

    /* A controller reset must discard every in-flight GPU cursor and
     * retry delay, not merely the visible channel registers. */
    dma.gpu_request_delay_cycles_remaining = 17u;
    dma.spu_request_delay_cycles_remaining = 23u;
    dma.gpu_request_block_size = 8u;
    dma.gpu_request_blocks_remaining = 3u;
    dma.gpu_manual_start_address = 0x100u;
    dma.gpu_manual_next_address = 0x120u;
    dma.gpu_manual_words_remaining = 4u;
    dma.gpu_manual_fifo_active = true;
    dma.gpu_manual_fifo_waiting = true;
    dma.gpu_linked_header_address = 0x200u;
    dma.gpu_linked_payload_address = 0x204u;
    dma.gpu_linked_next_header = 0x300u;
    dma.gpu_linked_payload_remaining = 5u;
    dma.gpu_linked_packet_count = 2u;
    dma.gpu_linked_total_words = 9u;
    dma.gpu_linked_fifo_active = true;
    dma.gpu_linked_fifo_waiting = true;
    dma.chopping_in_progress = true;
    dma.chopping_completion_pending = true;
    psx_dma_reset(&dma);
    dma.dicr = 0x7fu << 16u;
    assert(dma.gpu_request_delay_cycles_remaining == 0u);
    assert(dma.spu_request_delay_cycles_remaining == 0u);
    assert(dma.gpu_request_block_size == 0u);
    assert(dma.gpu_request_blocks_remaining == 0u);
    assert(dma.gpu_manual_start_address == 0u);
    assert(dma.gpu_manual_next_address == 0u);
    assert(dma.gpu_manual_words_remaining == 0u);
    assert(!dma.gpu_manual_fifo_active && !dma.gpu_manual_fifo_waiting);
    assert(dma.gpu_linked_header_address == 0u);
    assert(dma.gpu_linked_payload_address == 0u);
    assert(dma.gpu_linked_next_header == 0u);
    assert(dma.gpu_linked_payload_remaining == 0u);
    assert(dma.gpu_linked_packet_count == 0u);
    assert(dma.gpu_linked_total_words == 0u);
    assert(!dma.gpu_linked_fifo_active && !dma.gpu_linked_fifo_waiting);
    assert(!dma.chopping_in_progress && !dma.chopping_completion_pending);

    /* A device-to-RAM SPU request may expose one halfword before a full
     * 32-bit DMA word is available. Keep the channel armed until its pair
     * arrives; never consume half a word or advance MADR prematurely. */
    {
        PsxDmaController spu_dma = {0};
        PsxMemory spu_memory = {0};
        PsxSpu spu = {0};
        static uint8_t spu_ram[PSX_RAM_SIZE];
        static uint8_t spu_bios[PSX_BIOS_SIZE];
        bool completed = false;
        uint32_t word = 0u;

        assert(psx_dma_init(&spu_dma));
        spu_dma.dicr = 0x7fu << 16u;
        assert(psx_memory_init(&spu_memory, spu_ram, sizeof(spu_ram),
                               spu_bios, sizeof(spu_bios)));
        assert(psx_spu_init(&spu));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_spu_fifo_push(&spu, 0x1234u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_DPCR_ADDR,
                               spu_dma.dpcr | (1u << 19u)));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x40u,
                               0x2000u));
        /* Sync mode 1 encodes block count in BCR[31:16] and words per block
         * in BCR[15:0]; both are one for this single-word transfer. */
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x44u,
                               0x00010001u));
        assert(psx_dma_write32(&spu_dma, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000200u));
        assert(psx_dma_execute_spu_request_block(&spu_dma, &spu_memory,
                                                  &spu, &completed));
        assert(!completed);
        assert(spu_dma.channel[4].madr == 0x2000u);
        assert(spu_dma.spu_request_block_words_remaining == 1u);
        assert(psx_spu_fifo_count(&spu) == 1u);
        assert(psx_memory_read32(&spu_memory, 0x2000u, &word));
        assert(word == 0u);

        assert(psx_spu_fifo_push(&spu, 0xabcdu));
        assert(psx_dma_execute_spu_request_block(&spu_dma, &spu_memory,
                                                  &spu, &completed));
        assert(completed);
        assert(psx_memory_read32(&spu_memory, 0x2000u, &word));
        assert(word == 0xabcd1234u);
        assert(spu_dma.channel[4].madr == 0x2004u);
        assert((spu_dma.dicr & (1u << 28u)) != 0u);
    }

    puts("dma register tests passed");
    return 0;
}

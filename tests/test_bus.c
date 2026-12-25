#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dreampsx/bus.h"

int main(void)
{
    uint8_t ram[PSX_RAM_SIZE] = {0};
    uint8_t bios[PSX_BIOS_SIZE] = {0};
    PsxMemory memory = {0};
    PsxIrqController irq;
    PsxBus bus = {0};
    PsxGpu gpu;
    PsxTimers timers;
    PsxSpu spu;
    PsxDmaController dma = {0};
    static uint16_t gpu_vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
    uint32_t word = 0;
    uint16_t half = 0;
    uint8_t byte = 0;

    psx_irq_reset(&irq);
    psx_timers_reset(&timers);
    assert(psx_gpu_init(&gpu, gpu_vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    assert(psx_memory_init(&memory, ram, sizeof(ram), bios, sizeof(bios)));
    assert(psx_bus_init(&bus, &memory, &irq, &gpu, &timers));
    assert(psx_dma_init(&dma));
    dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
    psx_bus_attach_dma(&bus, &dma);

    /* Hardware-measured baseline CPU load timing, including issue cycle. */
    assert(psx_bus_read_access_cycles(&bus, 0x00000100u) == 7u);
    assert(psx_bus_read_access_cycles(&bus, 0x80600100u) == 7u);
    assert(psx_bus_read_access_cycles(&bus, 0x1f800000u) == 1u);
    assert(psx_bus_read_access_cycles(&bus, 0xbf801070u) == 5u);
    assert(psx_bus_read_access_cycles(&bus, 0xbfc00000u) == 27u);
    assert(psx_bus_read_access_cycles(&bus, 0x1f000000u) == 0u);

    /* Region edges: the final byte belongs to the region; the first byte
     * after it must not inherit that region's timing. */
    assert(psx_bus_read_access_cycles(&bus, PSX_RAM_MIRROR_END - 1u) == 7u);
    assert(psx_bus_read_access_cycles(&bus, PSX_RAM_MIRROR_END) == 0u);
    assert(psx_bus_read_access_cycles(&bus, 0x1f800000u) == 1u);
    assert(psx_bus_read_access_cycles(&bus,
           0x1f800000u + PSX_SCRATCH_SIZE - 1u) == 1u);
    assert(psx_bus_read_access_cycles(&bus,
           0x1f800000u + PSX_SCRATCH_SIZE) == 0u);
    assert(psx_bus_read_access_cycles(&bus, 0x1f8003ffu) == 1u);
    assert(psx_bus_read_access_cycles(&bus, 0x1f801000u) == 5u);
    assert(psx_bus_read_access_cycles(&bus, 0x1f801fffu) == 5u);
    assert(psx_bus_read_access_cycles(&bus, 0x1f802000u) == 0u);
    assert(psx_bus_read_access_cycles(&bus, 0x1fc00000u) == 27u);
    assert(psx_bus_read_access_cycles(&bus,
           0x1fc00000u + PSX_BIOS_SIZE - 1u) == 27u);
    assert(psx_bus_read_access_cycles(&bus,
           0x1fc00000u + PSX_BIOS_SIZE) == 0u);
    assert(psx_bus_read_access_cycles(&bus, 0xbfc7ffffu) == 27u);
    assert(psx_bus_read_access_cycles(&bus, 0xbfc80000u) == 0u);
    assert(psx_bus_read_access_cycles(NULL, 0u) == 0u);
    assert(psx_spu_init(&spu));
    bus.spu = &spu;

    /* RAM is visible through physical, cached and uncached segments. */
    assert(psx_bus_write32(&bus, 0x00000100u, 0x12345678u));
    assert(psx_bus_read32(&bus, 0x80000100u, &word));
    assert(word == 0x12345678u);
    assert(psx_bus_write16(&bus, 0xa0000102u, 0xabcd));
    assert(psx_bus_read32(&bus, 0x00000100u, &word));
    assert(word == 0xabcd5678u);

    /* IRQ registers are routed through the same bus, including KSEG1. */
    assert(psx_bus_write16(&bus, 0xbf801074u, 0x0020u));
    psx_irq_set_line(&irq, 5u, true);
    assert(psx_bus_read16(&bus, 0x1f801070u, &half));
    assert((half & 0x0020u) != 0u);
    assert(psx_bus_read32(&bus, 0xbf801070u, &word));
    assert((word & 0xffffu) == half);

    /* I_STAT is write-zero-to-clear: writing zero clears the pending bit. */
    assert(psx_bus_write16(&bus, 0xbf801070u, (uint16_t)~0x0020u));
    assert(psx_bus_read16(&bus, 0x1f801070u, &half));
    assert((half & 0x0020u) == 0u);

    /* DMA completion propagates through DICR to IRQ3 and I_STAT.
     * Acknowledging DICR drops the source line, but I_STAT stays latched. */
    assert(psx_bus_write16(&bus, 0x1f801074u, (uint16_t)(1u << 3u)));
    assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 19u)));
    assert(psx_dma_complete_channel(&dma, 3u));
    assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 19u)));
    assert((irq.source_level & (1u << 3u)) != 0u);
    assert((psx_irq_read_stat(&irq) & (1u << 3u)) != 0u);
    assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR, 1u << 27u));
    assert((irq.source_level & (1u << 3u)) == 0u);
    assert((psx_irq_read_stat(&irq) & (1u << 3u)) != 0u);
    assert(psx_bus_write16(&bus, 0x1f801070u, (uint16_t)~(1u << 3u)));
    assert((psx_irq_read_stat(&irq) & (1u << 3u)) == 0u);

    /* GPU GP0/GP1 ports are reachable through the shared CPU bus. */
    assert(psx_bus_write32(&bus, 0x1f801810u, 0x020000ffu));
    assert(psx_bus_write32(&bus, 0x1f801810u, 0u));
    assert(psx_bus_write32(&bus, 0x1f801810u, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 0u, 0u, &half));
    assert(half == 0x001fu);
    assert(psx_bus_read32(&bus, 0x1f801814u, &word));
    assert(word == 0x14802000u);

    /* GP0(1Fh) asserts GPU IRQ1 through the bus; GP1(02h) drops
     * the source line, while I_STAT remains latched until acknowledged. */
    assert(psx_bus_write16(&bus, 0x1f801074u, (uint16_t)(1u << 1u)));
    assert(psx_bus_write32(&bus, 0x1f801810u, 0x1f000000u));
    assert(psx_gpu_irq_output(&gpu));
    assert((irq.source_level & (1u << 1u)) != 0u);
    assert((psx_irq_read_stat(&irq) & (1u << 1u)) != 0u);
    assert(psx_bus_read32(&bus, 0x1f801814u, &word));
    assert((word & (1u << 24u)) != 0u);
    assert(psx_bus_write32(&bus, 0x1f801814u, 0x02000000u));
    assert(!psx_gpu_irq_output(&gpu));
    assert((irq.source_level & (1u << 1u)) == 0u);
    assert((psx_irq_read_stat(&irq) & (1u << 1u)) != 0u);
    assert(psx_bus_write16(&bus, 0x1f801070u,
                           (uint16_t)~(1u << 1u)));
    assert((psx_irq_read_stat(&irq) & (1u << 1u)) == 0u);

    /* GP0 A0 upload and C0 readback are exposed through GP0/GPUREAD MMIO. */
    assert(psx_bus_write32(&bus, 0xbf801810u, 0xa0000000u));
    assert(psx_bus_write32(&bus, 0xbf801810u, 8u | (9u << 16u)));
    assert(psx_bus_write32(&bus, 0xbf801810u, 2u | (1u << 16u)));
    assert(psx_bus_write32(&bus, 0xbf801810u, 0x56781234u));
    assert(psx_bus_write32(&bus, 0x1f801810u, 0xc0000000u));
    assert(psx_bus_write32(&bus, 0x1f801810u, 8u | (9u << 16u)));
    assert(psx_bus_write32(&bus, 0x1f801810u, 2u | (1u << 16u)));
    assert(psx_bus_read32(&bus, 0xbf801810u, &word));
    assert(word == 0x56781234u);

    /* SPU registers and transfer RAM share the CPU bus mapping. */
    assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR + 0x0e0u, 0x4567u));
    assert(psx_bus_read16(&bus, PSX_SPU_BASE_ADDR + 0x0e0u, &half));
    assert(half == 0x4567u);
    assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
    assert(psx_bus_write32(&bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x89abcdefu));
    assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
    assert(psx_bus_read32(&bus, PSX_SPU_BASE_ADDR +
                          PSX_SPU_TRANSFER_DATA_OFFSET, &word));
    assert(word == 0x89abcdefu);
    assert(spu.transfer_address == 0x104u);
    assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_ON_LOW_OFFSET, 0x0005u));
    assert(psx_spu_active_voice_mask(&spu) == 0x00000005u);
    assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_KEY_OFF_LOW_OFFSET, 0x0001u));
    assert(psx_spu_active_voice_mask(&spu) == 0x00000004u);

    /* Unknown hardware registers and invalid alignments are rejected. */
    assert(psx_bus_read32(&bus, 0x1f801080u, &word));
    assert(word == 0u);
    assert(!psx_bus_read32(&bus, 0x1f8010f8u, &word));
    assert(!psx_bus_read16(&bus, 0x00000101u, &half));
    assert(!psx_bus_write32(&bus, 0x1f801072u, 0u));
    assert(!psx_bus_read32(NULL, 0u, &word));

    /* Chopped-DMA CPU write queue preserves byte/halfword/word widths.
     * Invalid alignment must be rejected before it can poison the queue. */
    {
        PsxDmaController dma = {0};
        psx_bus_attach_dma(&bus, &dma);
        dma.chopping_in_progress = true;
        dma.chopping_dma_cycles_remaining = 1u;
        assert(psx_bus_write8(&bus, 0x300u, 0xaau));
        assert(psx_bus_write16(&bus, 0x302u, 0xbeefu));
        assert(psx_bus_write32(&bus, 0x304u, 0x12345678u));
        assert(psx_bus_write_queue_drain_cycles(&bus) == 8u);
        assert(psx_bus_write32(&bus, 0x308u, 0x87654321u));
        assert(psx_bus_write_queue_drain_cycles(&bus) == 10u);
        assert(!psx_bus_write16(&bus, 0x305u, 0x9999u));
        assert(!psx_bus_write32(&bus, 0x306u, 0xabcdef01u));
        assert(bus.write_queue_count == 4u);
        assert(bus.write_queue[0].width == 1u);
        assert(bus.write_queue[1].width == 2u);
        assert(bus.write_queue[2].width == 4u);
        assert(psx_bus_read32(&bus, 0x300u, &word));
        assert(word == 0u); /* Writes remain deferred while DMA owns RAM. */
        dma.chopping_dma_cycles_remaining = 0u;
        assert(psx_bus_drain_write_queue(&bus));
        assert(bus.write_queue_count == 0u);
        assert(psx_bus_read32(&bus, 0x300u, &word));
        assert(word == 0xbeef00aau);
        assert(psx_bus_read32(&bus, 0x304u, &word));
        assert(word == 0x12345678u);
        assert(psx_bus_read32(&bus, 0x308u, &word));
        assert(word == 0x87654321u);
        assert(psx_bus_write_queue_drain_cycles(&bus) == 0u);
        /* Crossing a 1 KiB DRAM page starts a new four-cycle write burst. */
        dma.chopping_dma_cycles_remaining = 1u;
        assert(psx_bus_write8(&bus, 0x3ffu, 0x5au));
        assert(psx_bus_write8(&bus, 0x400u, 0xa5u));
        assert(psx_bus_write_queue_drain_cycles(&bus) == 8u);
        dma.chopping_dma_cycles_remaining = 0u;
        assert(psx_bus_drain_write_queue(&bus));
        assert(psx_bus_read8(&bus, 0x3ffu, &byte));
        assert(byte == 0x5au);
        assert(psx_bus_read8(&bus, 0x400u, &byte));
        assert(byte == 0xa5u);
        dma.chopping_in_progress = false;
        psx_bus_attach_dma(&bus, NULL);
    }

    /* All unimplemented DMA endpoints remain queued without blocking
     * the lower-priority GPU channel that can actually service the bus. */
    {
        static const unsigned unsupported_channels[] = {0u, 1u, 5u};
        PsxDmaController dma = {0};
        const uint64_t before = 0u;
        uint32_t dpcr = 0x900u; /* GPU channel 2: priority 1, enabled. */

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_memory_write32(&memory, 0x380u, 0xe1001234u));
        for (unsigned i = 0u;
             i < sizeof(unsupported_channels) / sizeof(unsupported_channels[0]);
             ++i) {
            const unsigned channel = unsupported_channels[i];
            const uint32_t base = PSX_DMA_BASE_ADDR + channel * 0x10u;
            dpcr |= (1u << (channel * 4u + 3u)); /* Enable, priority 0. */
            assert(psx_bus_write32(&bus, base, 0x380u));
            assert(psx_bus_write32(&bus, base + 4u, 1u));
            assert(psx_bus_write32(&bus, base + 8u,
                                   (1u << 24u) | (1u << 28u)));
        }
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR, dpcr));
        assert((psx_dma_queued_mask(&dma) &
                ((1u << 0u) | (1u << 1u) | (1u << 5u))) ==
               ((1u << 0u) | (1u << 1u) | (1u << 5u)));
        assert(psx_dma_manual_words_transferred(&dma) == before);

        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x380u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u) | 1u));
        assert(psx_dma_manual_words_transferred(&dma) == before + 1u);
        assert((psx_dma_queued_mask(&dma) &
                ((1u << 0u) | (1u << 1u) | (1u << 5u))) ==
               ((1u << 0u) | (1u << 1u) | (1u << 5u)));
        for (unsigned i = 0u;
             i < sizeof(unsupported_channels) / sizeof(unsupported_channels[0]);
             ++i) {
            const unsigned channel = unsupported_channels[i];
            assert((dma.channel[channel].chcr & (1u << 24u)) != 0u);
        }
        assert((dma.channel[2].chcr & (1u << 24u)) == 0u);

        /* Consume the probe word so the following GPU fixture starts clean. */
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 1u);
        }
        /* Restore the GPU endpoint direction expected by the next fixture. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000000u));
        psx_bus_attach_dma(&bus, NULL);
    }

    /* Channel 6 OTC is dispatched through the shared bus arbiter. */
    {
        PsxDmaController dma = {0};
        uint32_t node = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 27u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x60u, 0x1200u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x64u, 3u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x68u,
                               0x11000002u));
        assert(psx_bus_read32(&bus, 0x1200u, &node));
        assert(node == 0x11fcu);
        assert(psx_bus_read32(&bus, 0x11fcu, &node));
        assert(node == 0x11f8u);
        assert(psx_bus_read32(&bus, 0x11f8u, &node));
        assert(node == 0x00ffffffu);
        assert(dma.channel[6].madr == 0x11f4u);
        assert((dma.channel[6].bcr & 0xffffu) == 0u);
        assert((dma.channel[6].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 30u)) != 0u);
        assert(psx_dma_data_words_transferred(&dma) == 3u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* Simultaneous ready requests obey DPCR priority, then the waiting
     * channel gets a fresh arbitration opportunity after the winner retires. */
    {
        PsxDmaController dma = {0};
        uint32_t node = 0u;
        const uint32_t dpcr = (9u << 8u) | (8u << 24u);

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_memory_write32(&memory, 0x500u, 0u));

        /* Queue GPU2 (priority 1) and OTC6 (priority 0) while disabled. */
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x500u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               0x11000001u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x60u, 0x1400u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x64u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x68u,
                               0x11000002u));
        assert((psx_dma_queued_mask(&dma) & ((1u << 2u) | (1u << 6u))) ==
               ((1u << 2u) | (1u << 6u)));

        /* Enabling both at once must service OTC6 first, despite its higher
         * channel number, because priority zero outranks GPU2 priority one. */
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR, dpcr));
        assert(psx_bus_read32(&bus, 0x1400u, &node));
        assert(node == 0x00ffffffu);
        assert((dma.channel[6].chcr & (1u << 24u)) == 0u);
        assert((dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);
        assert(psx_dma_data_words_transferred(&dma) == 1u);

        /* A new arbitration pass must now service the still-pending GPU. */
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR, dpcr));
        assert((dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) == 0u);
        assert(psx_dma_data_words_transferred(&dma) == 2u);
        psx_bus_attach_dma(&bus, NULL);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000000u));
    }

    /* A high-priority CD-ROM request with an empty FIFO must yield the
     * bus to a lower-priority ready OTC request instead of blocking it. */
    {
        PsxDmaController dma = {0};
        uint32_t node = 0u;
        const uint32_t dpcr = (8u << 12u) | (9u << 24u);

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        /* DMA3 is priority 0; OTC6 is priority 1. No CD-ROM FIFO is attached. */
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x1600u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               0x11000001u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x60u, 0x1800u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x64u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x68u,
                               0x11000002u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR, dpcr));

        assert(psx_bus_read32(&bus, 0x1800u, &node));
        assert(node == 0x00ffffffu);
        assert((dma.channel[6].chcr & (1u << 24u)) == 0u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 3u)) != 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 0u);
        assert(psx_dma_data_words_transferred(&dma) == 1u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* GPU DMA2 manual mode: RAM command packet -> GP0 -> VRAM, with
     * completion reported through DICR and the shared DMA IRQ source. */
    {
        PsxDmaController dma = {0};
        PsxDmaTransferEvent event = {0};
        uint32_t dicr = 0u;
        uint16_t pixel = 0u;
        uint16_t stat = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write16(&bus, PSX_IRQ_MASK_ADDR,
                               (uint16_t)(1u << 3u)));
        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u) | (1u << 22u)));

        /* Prepare a 2x1 red rectangle command packet in RAM. */
        assert(psx_bus_write32(&bus, 0x400u, 0x020000ffu));
        assert(psx_bus_write32(&bus, 0x404u, 20u | (30u << 16u)));
        assert(psx_bus_write32(&bus, 0x408u, 2u | (1u << 16u)));

        /* Enable DMA2, then deliberately arm it before selecting GP0 as
         * the GPU DMA endpoint. The failed attempt must release arbitration
         * and preserve the request so software can retry after GP1(04h). */
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x400u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 3u));
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 28u) | 1u));
        assert(psx_dma_active_mask(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);
        assert(psx_dma_data_words_transferred(&dma) == 0u);
        assert((dma.channel[2].chcr & (1u << 24u)) != 0u);

        /* GP1(04h) now routes DMA writes to GP0; the queued request
         * must resume automatically without rewriting CHCR. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            /* The service API accepts a bounded word budget, not a
             * packet-count budget; packet parsing and VRAM assertions below
             * validate the endpoint's actual progress. */
            assert(serviced <= 16u);
        }
        assert(psx_gpu_advance_cycles_x100(&gpu, 1628u));

        assert(psx_gpu_vram_read(&gpu, 20u, 30u, &pixel));
        assert(pixel == 0x001fu);
        assert(psx_gpu_vram_read(&gpu, 21u, 30u, &pixel));
        assert(pixel == 0x001fu);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &word));
        assert(word == 0x400u); /* SyncMode 0 retains the programmed MADR. */
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x24u, &word));
        assert((word & 0xffffu) == 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &word));
        assert((word & ((1u << 24u) | (1u << 28u))) == 0u);
        assert(psx_dma_data_words_transferred(&dma) == 3u);
        assert(psx_dma_manual_words_transferred(&dma) == 3u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u);
        assert(event.sync_mode == 0u);
        assert(event.ram_to_device);
        assert(event.payload_words == 3u);
        assert(event.completed);

        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 26u)) != 0u);
        assert((dicr & (1u << 31u)) != 0u);
        assert((irq.source_level & (1u << 3u)) != 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) != 0u);

        /* A second DMA channel completes while GPU's completion flag is
         * still pending. Acknowledging only GPU must keep the shared line
         * asserted until the OTC channel is acknowledged as well. */
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 27u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x60u, 0x500u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x64u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x68u,
                               0x11000002u));
        assert((dma.dicr & (1u << 26u)) != 0u);
        assert((dma.dicr & (1u << 30u)) != 0u);
        assert((irq.source_level & (1u << 3u)) != 0u);

        /* DICR acknowledgement clears only GPU's flag; OTC keeps IRQ live. */
        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u) | (1u << 22u) |
                               (1u << 26u)));
        assert((irq.source_level & (1u << 3u)) != 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) != 0u);

        /* Clearing the final channel flag drops DMA's live line, but I_STAT
         * remains latched until the CPU acknowledges that separate latch. */
        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u) | (1u << 22u) |
                               (1u << 30u)));
        assert((irq.source_level & (1u << 3u)) == 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) != 0u);
        assert(psx_bus_write16(&bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 3u)));
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) == 0u);

        /* Request/block mode uses BCR's block count and block size,
         * and does not use the manual-mode trigger bit. Draw a second
         * rectangle from a distinct RAM packet through the same bus path. */
        assert(psx_bus_write32(&bus, 0x420u, 0x0200ff00u));
        assert(psx_bus_write32(&bus, 0x424u, 24u | (30u << 16u)));
        assert(psx_bus_write32(&bus, 0x428u, 2u | (1u << 16u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x420u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (1u << 16u) | 3u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 9u) | 1u));

        /* Request-mode GP0 writes are accepted into the FIFO; this direct
         * bus test services that FIFO explicitly before inspecting VRAM. */
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 3u);
        }
        assert(psx_gpu_advance_cycles_x100(&gpu, 1628u));
        assert(psx_gpu_vram_read(&gpu, 24u, 30u, &pixel));
        assert(pixel == 0x03e0u);
        assert(psx_gpu_vram_read(&gpu, 25u, 30u, &pixel));
        assert(pixel == 0x03e0u);
        assert(psx_dma_request_words_transferred(&dma) == 3u);
        /* The global payload counter also includes the OTC channel's one word. */
        assert(psx_dma_data_words_transferred(&dma) == 7u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u);
        assert(event.sync_mode == 1u);
        assert(event.ram_to_device);
        assert(event.payload_words == 3u);
        assert(event.completed);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &word));
        assert(word == 0x42cu);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x24u, &word));
        assert(word == 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 26u)) != 0u);
        assert((dicr & (1u << 31u)) != 0u);

        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u) | (1u << 26u)));
        assert((irq.source_level & (1u << 3u)) == 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) != 0u);
        assert(psx_bus_write16(&bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 3u)));
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) == 0u);

        /* Linked-list mode: two packet headers, each with three GP0
         * payload words. Headers must be consumed by DMA but never sent
         * to GP0; the second header carries the 0xffffff terminator. */
        assert(psx_bus_write32(&bus, 0x440u, (3u << 24u) | 0x450u));
        assert(psx_bus_write32(&bus, 0x444u, 0x020000ffu));
        assert(psx_bus_write32(&bus, 0x448u, 28u | (30u << 16u)));
        assert(psx_bus_write32(&bus, 0x44cu, 2u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x450u, (3u << 24u) | 0x00ffffffu));
        assert(psx_bus_write32(&bus, 0x454u, 0x02000000u));
        assert(psx_bus_write32(&bus, 0x458u, 32u | (30u << 16u)));
        assert(psx_bus_write32(&bus, 0x45cu, 2u | (1u << 16u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x440u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 0u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));

        /* Linked-list payload now enters GP0 FIFO; this bus-level test
         * drains it explicitly before checking the rendered pixels. */
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 3u);
            assert(psx_gpu_advance_cycles_x100(&gpu, 1628u));
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 3u);
            assert(psx_gpu_advance_cycles_x100(&gpu, 1628u));
        }
        assert(psx_gpu_vram_read(&gpu, 28u, 30u, &pixel));
        assert(pixel == 0x001fu);
        assert(psx_gpu_vram_read(&gpu, 29u, 30u, &pixel));
        assert(pixel == 0x001fu);
        assert(psx_gpu_vram_read(&gpu, 32u, 30u, &pixel));
        assert(pixel == 0u);
        assert(psx_gpu_vram_read(&gpu, 33u, 30u, &pixel));
        assert(pixel == 0u);
        assert(psx_dma_linked_list_words_transferred(&dma) == 6u);
        /* 3 manual + 1 OTC + 3 request + 6 linked-list payload words. */
        assert(psx_dma_data_words_transferred(&dma) == 13u);
        assert(psx_dma_linked_list_headers_read(&dma) == 2u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u);
        assert(event.sync_mode == 2u);
        assert(event.ram_to_device);
        assert(event.payload_words == 6u);
        assert(event.packet_headers == 2u);
        assert(event.completed);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &word));
        assert(word == 0x00ffffffu);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &word));
        assert((word & (1u << 24u)) == 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 26u)) != 0u);
        assert((dicr & (1u << 31u)) != 0u);
        assert((irq.source_level & (1u << 3u)) != 0u);

        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u) | (1u << 26u)));
        assert((irq.source_level & (1u << 3u)) == 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) != 0u);
        assert(psx_bus_write16(&bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 3u)));
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) == 0u);

        /* Failure path: a valid payload followed by an unaligned next
         * pointer must be recorded as incomplete by bus arbitration. It
         * must not raise the DMA completion IRQ or clear CHCR START. */
        assert(psx_bus_write32(&bus, 0x460u, (1u << 24u) | 0x461u));
        /* The first payload starts a three-word GP0 fill command. The
         * malformed next pointer aborts DMA before its two parameters arrive. */
        assert(psx_bus_write32(&bus, 0x464u, 0x020000ffu));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x460u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 0u));
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (2u << 9u) | 1u));
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u);
        assert(event.sync_mode == 2u);
        assert(event.ram_to_device);
        assert(event.payload_words == 1u);
        assert(event.packet_headers == 1u);
        assert(!event.completed);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &word));
        assert(word == 0x460u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &word));
        assert((word & (1u << 24u)) != 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 26u)) == 0u);
        assert((irq.source_level & (1u << 3u)) == 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) == 0u);
        /* Linked-list DMA stages accepted payload in GP0 FIFO; execute
         * its first word before inspecting the parser's partial command. */
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
            assert(serviced == 1u);
        }
        assert(gpu.parameter_expected == 2u);
        assert(gpu.parameter_count == 0u);
        assert(psx_bus_read32(&bus, 0x1f801814u, &word));
        assert((word & (1u << 26u)) == 0u);
        assert((word & (1u << 28u)) == 0u);

        /* Cancel the stalled DMA request, reset only the GP0 command
         * parser, then prove a fresh command can be accepted and drawn. */
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u, 0u));

        /* A later DMA packet may finish the still-pending GP0 command.
         * The two parameters arrive in a separate, valid linked-list burst. */
        assert(psx_bus_write32(&bus, 0x480u, 0x02ffffffu));
        assert(psx_bus_write32(&bus, 0x484u, 42u | (31u << 16u)));
        assert(psx_bus_write32(&bus, 0x488u, 1u | (1u << 16u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x480u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (2u << 9u) | 1u));
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 2u, &serviced));
            assert(serviced == 2u);
        }
        assert(psx_gpu_advance_cycles_x100(&gpu, 1628u));
        assert(gpu.parameter_expected == 0u);
        assert(gpu.parameter_count == 0u);
        assert(psx_bus_read32(&bus, 0x1f801814u, &word));
        assert((word & (1u << 26u)) != 0u);
        assert((word & (1u << 28u)) != 0u);
        assert(psx_gpu_vram_read(&gpu, 42u, 31u, &pixel));
        assert(pixel == 0x001fu);

        /* GP1 command-buffer reset also discards a separately incomplete
         * command; then prove a fresh CPU-written command still works. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x01000000u));
        assert(gpu.parameter_expected == 0u);
        assert(gpu.parameter_count == 0u);
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x020000ffu));
        assert(psx_bus_write32(&bus, 0x1f801810u, 40u | (30u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 1u | (1u << 16u)));
        assert(psx_gpu_vram_read(&gpu, 40u, 30u, &pixel));
        assert(pixel == 0x001fu);

        psx_bus_attach_dma(&bus, NULL);
    }

    /* CD-ROM DMA3 completion reaches the PS1 interrupt controller through
     * the CPU bus, not merely the DMA controller's private DICR flag. */
    {
        PsxDmaController dma = {0};
        PsxCdrom cdrom = {0};
        PsxDmaTransferEvent event = {0};
        static uint8_t iso[PSX_CDROM_SECTOR_SIZE];
        uint16_t stat = 0u;
        uint32_t dicr = 0u;

        for (unsigned i = 0u; i < sizeof(iso); ++i)
            iso[i] = (uint8_t)(i * 7u + 3u);
        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        /* Prior traffic on other DMA channels must not contaminate the
         * channel-local DMA3 payload count reported by its completion event. */
        dma.data_words_transferred = 17u;
        assert(psx_cdrom_init(&cdrom));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
        psx_bus_attach_dma(&bus, &dma);
        psx_bus_attach_cdrom(&bus, &cdrom);

        /* Unmask IRQ source 3 (DMA), and enable DICR master + channel 3. */
        assert(psx_bus_write16(&bus, PSX_IRQ_MASK_ADDR,
                               (uint16_t)(1u << 3u)));
        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 19u)));

        /* Issue ReadN for LBA 0, then enable the CD-ROM data request. */
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));

        /* Arm DMA3 via MMIO. The CHCR write triggers arbitration and copy. */
        /* DMA3 is priority 0; OTC6 is priority 1. Both are enabled so
         * a suspended CD-ROM request must yield to the ready OTC channel. */
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               (8u << 12u) | (9u << 24u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x300u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 512u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));

        /* The first bounded window is copied, but channel 3 remains
         * active and DICR completion/IRQ stay clear until its bus interval
         * and every subsequent window have elapsed. */
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 128u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 32u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert((irq.source_level & (1u << 3u)) == 0u);
        assert(psx_bus_advance_dma_cycles(&bus, 31u));
        assert(psx_dma_cdrom_words_transferred(&dma) == 32u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert(psx_bus_advance_dma_cycles(&bus, 1u));
        assert(psx_dma_cdrom_words_transferred(&dma) == 64u);
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 256u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        /* Advance the remaining DMA3 bus time in irregular CPU-sized
         * slices. The transfer must reach the same endpoint state without
         * losing or replaying a FIFO window at any slice boundary. */
        {
            static const uint32_t chunks[] = {
                13u, 1u, 29u, 2u, 61u, 3u, 101u, 5u, 127u, 7u, 131u
            };
            uint32_t advanced = 0u;
            for (size_t i = 0u;
                 i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
                assert(psx_bus_advance_dma_cycles(&bus, chunks[i]));
                advanced += chunks[i];
            }
            assert(advanced == 480u);
        }
        assert(cdrom.data_count == 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 512u);
        assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert(psx_bus_read32(&bus, 0x300u, &word));
        assert(word == ((uint32_t)iso[0] | ((uint32_t)iso[1] << 8u) |
                        ((uint32_t)iso[2] << 16u) |
                        ((uint32_t)iso[3] << 24u)));
        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 27u)) != 0u);
        assert((dicr & (1u << 31u)) != 0u);
        assert((irq.source_level & (1u << 3u)) != 0u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 3u);
        assert(event.payload_words == 512u);
        assert(event.completed);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) != 0u);

        /* Clearing the DICR completion flag drops the live source line;
         * I_STAT remains latched until software acknowledges it. */
        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 19u) | (1u << 27u)));
        assert((irq.source_level & (1u << 3u)) == 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) != 0u);
        assert(psx_bus_write16(&bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 3u)));
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 3u)) == 0u);

        /* Start this isolated check with a clear DMA3 completion latch;
         * the preceding MMIO integration case intentionally completed DMA3. */
        dma.dicr &= ~(1u << 27u);
        /* A deferred final window copies its payload but must not retire
         * CHCR or latch DICR until the bus scheduler accounts for its time. */
        cdrom.data_index = 0u;
        cdrom.data_count = 4u;
        dma.channel[3].madr = 0x480u;
        dma.channel[3].bcr = 1u;
        dma.channel[3].chcr = (1u << 24u) | (1u << 28u);
        {
            bool completed = false;
            assert(psx_dma_execute_cdrom_window_deferred(
                &dma, &memory, &cdrom, 1u, &completed));
            assert(completed);
            assert(dma.channel[3].madr == 0x484u);
            assert(dma.channel[3].bcr == 0u);
            assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
            assert((dma.dicr & (1u << 27u)) == 0u);
            assert(psx_dma_complete_channel(&dma, 3u));
            assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
            assert((dma.dicr & (1u << 27u)) != 0u);
            /* Clear the completion latch before testing the subsequent
             * incomplete-transfer path, which must not raise it. */
            dma.dicr &= ~(1u << 27u);
        }

        /* If the CD-ROM FIFO runs dry mid-burst, bus arbitration records
         * an incomplete transfer and leaves MADR at the next uncommitted
         * word without raising a completion interrupt. */
        cdrom.data_index = 0u;
        cdrom.data_count = 4u;
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x500u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 2u));
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                                (1u << 24u) | (1u << 28u)));
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 3u);
        assert(event.sync_mode == 0u);
        assert(!event.ram_to_device);
        assert(event.payload_words == 1u);
        assert(!event.completed);
        assert(dma.channel[3].madr == 0x504u);
        assert(dma.channel[3].bcr == 1u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert((irq.source_level & (1u << 3u)) == 0u);

        psx_cdrom_unmount(&cdrom);
        psx_bus_attach_cdrom(&bus, NULL);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* A DMA3 request armed while the CD-ROM FIFO is empty stays queued.
     * Once ReadN supplies data, the shared clock scheduler must retry it. */
    {
        PsxDmaController dma = {0};
        PsxCdrom cdrom = {0};
        static uint8_t iso[PSX_CDROM_SECTOR_SIZE];
        for (unsigned i = 0u; i < sizeof(iso); ++i)
            iso[i] = (uint8_t)(i + 0x31u);
        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_cdrom_init(&cdrom));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
        psx_bus_attach_dma(&bus, &dma);
        psx_bus_attach_cdrom(&bus, &cdrom);
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 15u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0xb00u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 512u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert((psx_dma_queued_mask(&dma) & (1u << 3u)) != 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 0u);

        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));

        assert(psx_bus_advance_dma_cycles(&bus, 512u));
        assert(bus.cdrom_dma_in_progress);
        assert(psx_dma_cdrom_words_transferred(&dma) == 32u);
        assert(psx_bus_advance_dma_cycles(&bus, 544u));
        assert(!bus.cdrom_dma_in_progress);
        assert(psx_dma_cdrom_words_transferred(&dma) == 512u);
        assert(cdrom.data_count == 0u);
        assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 27u)) != 0u);
        psx_cdrom_unmount(&cdrom);
        psx_bus_attach_cdrom(&bus, NULL);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* A two-sector DMA3 request must pause at FIFO exhaustion, then resume
     * on the next sector without replaying data or losing transfer state. */
    {
        PsxDmaController dma = {0};
        PsxCdrom cdrom = {0};
        PsxDmaTransferEvent event = {0};
        static uint8_t iso[PSX_CDROM_SECTOR_SIZE * 2u];
        uint32_t first = 0u, boundary = 0u, second = 0u, final = 0u;
        uint64_t gpu_words_before = 0u;

        for (unsigned i = 0u; i < PSX_CDROM_SECTOR_SIZE; ++i) {
            iso[i] = (uint8_t)(i * 3u + 7u);
            iso[PSX_CDROM_SECTOR_SIZE + i] = (uint8_t)(i * 5u + 0x91u);
        }
        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_cdrom_init(&cdrom));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
        psx_bus_attach_dma(&bus, &dma);
        psx_bus_attach_cdrom(&bus, &cdrom);

        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));

        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 15u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x300u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 1024u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(bus.cdrom_dma_in_progress);
        assert(psx_bus_advance_dma_cycles(&bus, 512u));
        assert(!bus.cdrom_dma_in_progress);
        assert(psx_dma_active_mask(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 3u)) != 0u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 512u);
        assert(cdrom.data_count == 0u);
        /* The suspended request must expose the exact next destination and
         * remaining word count: no replay of the first sector on resume. */
        assert(dma.channel[3].madr == 0xb00u);
        /* 1024 requested words minus the 512 words in the first sector. */
        assert((dma.channel[3].bcr & 0xffffu) == 512u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert((irq.source_level & (1u << 3u)) == 0u);

        /* DMA3 is still armed but its FIFO is empty. A ready GPU manual
         * request must use the bus instead of being blocked by DMA3. */
        gpu_words_before = psx_dma_manual_words_transferred(&dma);
        assert(psx_memory_write32(&memory, 0x1900u, 0xe1001234u));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x1900u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u) | 1u));
        assert(psx_dma_manual_words_transferred(&dma) == gpu_words_before + 1u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 512u);
        assert((psx_dma_queued_mask(&dma) & (1u << 3u)) != 0u);
        assert(!bus.cdrom_dma_in_progress);

        assert(psx_cdrom_advance_sector(&cdrom));
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_bus_advance_dma_cycles(&bus, 1u));
        assert(bus.cdrom_dma_in_progress);
        assert(psx_dma_cdrom_words_transferred(&dma) == 544u);
        /* The second sector contributes exactly 512 words. The initial
         * 32-word service window plus the remaining 480 words must retire
         * without replaying or rounding the requested transfer. */
        assert((dma.channel[3].bcr & 0xffffu) == 480u);
        assert(psx_bus_advance_dma_cycles(&bus, 544u));
        assert(!bus.cdrom_dma_in_progress);
        assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert(psx_dma_active_mask(&dma) == 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 1024u);
        assert(psx_bus_read32(&bus, 0x300u, &first));
        assert(psx_bus_read32(&bus, 0xafcu, &boundary));
        assert(psx_bus_read32(&bus, 0xb00u, &second));
        assert(first == ((uint32_t)iso[0] |
                         ((uint32_t)iso[1] << 8u) |
                         ((uint32_t)iso[2] << 16u) |
                         ((uint32_t)iso[3] << 24u)));
        assert(boundary == ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE - 4u] |
                            ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE - 3u] << 8u) |
                            ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE - 2u] << 16u) |
                            ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE - 1u] << 24u)));
        assert(second == ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE] |
                          ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE + 1u] << 8u) |
                          ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE + 2u] << 16u) |
                          ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE + 3u] << 24u)));
        assert(psx_bus_read32(&bus, 0x12fcu, &final));
        assert(final == ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE + 511u * 4u] |
                         ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE + 511u * 4u + 1u] << 8u) |
                         ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE + 511u * 4u + 2u] << 16u) |
                         ((uint32_t)iso[PSX_CDROM_SECTOR_SIZE + 511u * 4u + 3u] << 24u)));
        assert(dma.channel[3].madr == 0x1300u);
        assert((dma.channel[3].bcr & 0xffffu) == 0u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 3u);
        assert(event.payload_words == 1024u);
        assert(event.completed);
        assert((dma.dicr & (1u << 27u)) != 0u);
        /* Retire the one-word GPU packet used to verify arbitration so
         * later bus tests start with an empty GP0 FIFO. */
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 1u);
        }
        psx_cdrom_unmount(&cdrom);
        psx_bus_attach_cdrom(&bus, NULL);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* If a bounded DMA3 window drains the CD-ROM FIFO partway through,
     * preserve the exact cursor and resume when the remaining FIFO payload
     * becomes available. This exercises starvation inside an active window,
     * not merely at a sector boundary. */
    {
        PsxDmaController dma = {0};
        PsxCdrom cdrom = {0};
        PsxDmaTransferEvent event = {0};
        static uint8_t iso[PSX_CDROM_SECTOR_SIZE];
        uint32_t first = 0u, resumed_first = 0u, last = 0u;
        uint32_t otc_node = 0u;

        for (unsigned i = 0u; i < sizeof(iso); ++i)
            iso[i] = (uint8_t)(i * 11u + 5u);
        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_cdrom_init(&cdrom));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
        psx_bus_attach_dma(&bus, &dma);
        psx_bus_attach_cdrom(&bus, &cdrom);

        /* Load a real sector through the CD-ROM command path, then limit
         * the visible FIFO payload to 33 words to force mid-window starvation. */
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));

        /* Start with 33 words available for a 64-word transfer. The first
         * 32-word window is accepted; the next window can accept only one. */
        cdrom.data_index = 0u;
        cdrom.data_count = 33u * 4u;
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 15u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x500u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 64u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(bus.cdrom_dma_in_progress);
        assert(psx_dma_cdrom_words_transferred(&dma) == 32u);
        assert(cdrom.data_count == 4u);

        /* The second window consumes its one remaining word, then suspends
         * cleanly at the next destination instead of losing the partial
         * progress or generating a completion interrupt. */
        assert(psx_bus_advance_dma_cycles(&bus, 32u));
        assert(!bus.cdrom_dma_in_progress);
        assert(bus.cdrom_dma_suspended);
        assert(psx_dma_cdrom_words_transferred(&dma) == 33u);
        assert(cdrom.data_count == 0u);
        assert(dma.channel[3].madr == 0x584u);
        assert((dma.channel[3].bcr & 0xffffu) == 31u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);

        /* A ready OTC6 request must run while DMA3 is suspended. It must
         * not disturb DMA3's destination cursor, remaining count or START. */
        /* Enable OTC6 explicitly so the arbitration check exercises a
         * runnable DMA request rather than a disabled channel fixture. */
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 15u) | (1u << 27u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x60u, 0x700u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x64u, 1u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x68u,
                               0x11000002u));
        assert(psx_bus_read32(&bus, 0x700u, &otc_node));
        assert(otc_node == 0x00ffffffu);
        assert((dma.channel[6].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 30u)) != 0u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 6u);
        assert(event.payload_words == 1u);
        assert(event.completed);
        assert(dma.channel[3].madr == 0x584u);
        assert((dma.channel[3].bcr & 0xffffu) == 31u);
        assert((dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert(bus.cdrom_dma_suspended);
        assert(psx_dma_cdrom_words_transferred(&dma) == 33u);
        assert((dma.dicr & (1u << 27u)) == 0u);

        /* Publish the remaining 31 words from the same sector buffer. Keep
         * data_index intact: the resumed DMA must continue at byte offset
         * 132, not replay the first 33 words. */
        cdrom.data_count = 31u * 4u;
        assert(psx_bus_advance_dma_cycles(&bus, 1u));
        assert(bus.cdrom_dma_in_progress);
        assert(!bus.cdrom_dma_suspended);
        assert(psx_dma_cdrom_words_transferred(&dma) == 64u);
        assert(cdrom.data_count == 0u);
        assert(dma.channel[3].madr == 0x600u);
        assert((dma.channel[3].bcr & 0xffffu) == 0u);
        assert(psx_bus_advance_dma_cycles(&bus, 31u));
        assert(!bus.cdrom_dma_in_progress);
        assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert(psx_bus_read32(&bus, 0x500u, &first));
        /* DMA3 resumes at word 33: destination 0x584, source byte 132. */
        assert(psx_bus_read32(&bus, 0x584u, &resumed_first));
        assert(psx_bus_read32(&bus, 0x5fcu, &last));
        assert(first == ((uint32_t)iso[0] |
                         ((uint32_t)iso[1] << 8u) |
                         ((uint32_t)iso[2] << 16u) |
                         ((uint32_t)iso[3] << 24u)));
        assert(resumed_first == ((uint32_t)iso[132u] |
                                 ((uint32_t)iso[133u] << 8u) |
                                 ((uint32_t)iso[134u] << 16u) |
                                 ((uint32_t)iso[135u] << 24u)));
        assert(last == ((uint32_t)iso[252u] |
                        ((uint32_t)iso[253u] << 8u) |
                        ((uint32_t)iso[254u] << 16u) |
                        ((uint32_t)iso[255u] << 24u)));
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 3u);
        assert(event.payload_words == 64u);
        assert(event.completed);
        assert((dma.dicr & (1u << 27u)) != 0u);
        assert((dma.dicr & (1u << 30u)) != 0u);

        psx_cdrom_unmount(&cdrom);
        psx_bus_attach_cdrom(&bus, NULL);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* Clearing CHCR.START cancels an in-flight CD-ROM DMA3 after the
     * already copied first window. The uncommitted FIFO tail must remain
     * available, and cancellation must not latch the completion IRQ. */
    {
        PsxDmaController dma = {0};
        PsxCdrom cdrom = {0};
        PsxDmaTransferEvent event = {0};
        static uint8_t iso[PSX_CDROM_SECTOR_SIZE];
        for (unsigned i = 0u; i < sizeof(iso); ++i)
            iso[i] = (uint8_t)(i ^ 0x5au);
        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_cdrom_init(&cdrom));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
        psx_bus_attach_dma(&bus, &dma);
        psx_bus_attach_cdrom(&bus, &cdrom);

        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 15u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x900u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 512u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(bus.cdrom_dma_in_progress);
        assert(psx_dma_cdrom_words_transferred(&dma) == 32u);
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u, 0u));
        assert(psx_bus_advance_dma_cycles(&bus, 100u));
        assert(!bus.cdrom_dma_in_progress);
        assert(psx_dma_active_mask(&dma) == 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 32u);
        assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 128u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert((irq.source_level & (1u << 3u)) == 0u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 3u);
        assert(event.payload_words == 32u);
        assert(!event.completed);
        psx_cdrom_unmount(&cdrom);
        psx_bus_attach_cdrom(&bus, NULL);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* Manual RAM->GP0 DMA yields on a full FIFO and resumes its cursor
     * after GPU clock service frees slots, without replaying accepted words. */
    {
        PsxDmaController dma = {0};
        size_t serviced = 0u;
        uint32_t value = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        for (uint32_t i = 0u; i < 20u; ++i)
            assert(psx_bus_write32(&bus, 0xa00u + i * 4u,
                                   0xe1000000u + i));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0xa00u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 20u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u) | 1u));
        assert(psx_gpu_gp0_pending(&gpu) == 16u);
        assert(dma.gpu_manual_fifo_waiting);
        assert(psx_dma_manual_words_transferred(&dma) == 16u);
        assert(dma.channel[2].madr == 0xa40u);
        assert((dma.channel[2].bcr & 0xffffu) == 4u);
        assert((dma.channel[2].chcr & (1u << 24u)) != 0u);

        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 8u);
        assert(psx_bus_advance_dma_cycles(&bus, 1u));
        assert(psx_gpu_gp0_pending(&gpu) == 12u);
        assert(!dma.gpu_manual_fifo_waiting);
        assert(psx_dma_manual_words_transferred(&dma) == 20u);
        assert((dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 26u)) != 0u);
        assert(dma.channel[2].madr == 0xa00u);
        assert((dma.channel[2].bcr & 0xffffu) == 0u);

        for (uint32_t i = 0u; i < 12u; ++i) {
            const unsigned slot = (gpu.gp0_fifo_read + i) & 15u;
            const uint32_t expected = 0xe1000000u + i + 8u;
            assert(gpu.gp0_fifo[slot] == expected);
        }
        assert(psx_bus_read32(&bus, 0xa4cu, &value));
        assert(value == 0xe1000013u);
        assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
        assert(serviced == 12u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* GPU DMA2 request mode: GPUREAD -> RAM for a four-pixel VRAM row. */
    {
        PsxDmaController dma = {0};
        uint32_t dicr = 0u;
        uint32_t first = 0u;
        uint32_t second = 0u;
        uint32_t gpu_status = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write16(&bus, PSX_IRQ_MASK_ADDR,
                               (uint16_t)(1u << 3u)));
        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u)));

        /* Seed four known pixels through GP0(A0h), then request C0h readback. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 100u | (50u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 4u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x22221111u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x44443333u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xc0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 100u | (50u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 4u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000003u));
        assert(psx_bus_read32(&bus, 0x1f801814u, &gpu_status));
        assert((gpu_status & (1u << 27u)) != 0u);
        assert((gpu_status & (1u << 25u)) != 0u);

        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x600u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (1u << 16u) | 2u));
        /* SyncMode 1, device-to-RAM; CHCR bit 28 is not used in request mode. */
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 9u)));
        assert(psx_bus_read32(&bus, 0x600u, &first));
        assert(psx_bus_read32(&bus, 0x604u, &second));
        assert(first == 0x22221111u);
        assert(second == 0x44443333u);
        assert(psx_dma_request_words_transferred(&dma) == 2u);
        assert(psx_bus_read32(&bus, 0x1f801814u, &gpu_status));
        assert((gpu_status & (1u << 27u)) == 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 26u)) != 0u);
        assert((dicr & (1u << 31u)) != 0u);
        assert((irq.source_level & (1u << 3u)) != 0u);

        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u) | (1u << 26u)));
        assert((irq.source_level & (1u << 3u)) == 0u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* GPU DMA2 request mode: RAM -> GP0(A0h), odd pixel count and
     * horizontal VRAM wrap. The unused high halfword must not overwrite
     * the first pixel after the three-pixel transfer. */
    {
        PsxDmaController dma = {0};
        uint16_t p0 = 0u, p1 = 0u, p2 = 0u, untouched = 0u;
        uint32_t gpu_status = 0u;
        PsxDmaTransferEvent event = {0};

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 1023u | (60u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 3u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x700u, 0x22221111u));
        assert(psx_bus_write32(&bus, 0x704u, 0xdead3333u));
        assert(psx_gpu_gp0_pending(&gpu) == 0u);
        assert(gpu.transfer_mode == PSX_GPU_TRANSFER_CPU_TO_VRAM);
        assert(gpu.parameter_expected == 0u);
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x700u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (1u << 16u) | 2u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 9u) | 1u));
        {
            size_t serviced = 0u;
            assert(gpu.gp0_fifo[gpu.gp0_fifo_read] == 0x22221111u);
            assert(gpu.gp0_fifo[(gpu.gp0_fifo_read + 1u) & 15u] ==
                   0xdead3333u);
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 2u);
            assert(gpu.transfer_mode == PSX_GPU_TRANSFER_IDLE);
        }
        assert(psx_gpu_vram_read(&gpu, 1023u, 60u, &p0));
        assert(psx_gpu_vram_read(&gpu, 0u, 60u, &p1));
        assert(psx_gpu_vram_read(&gpu, 1u, 60u, &p2));
        assert(psx_gpu_vram_read(&gpu, 2u, 60u, &untouched));
        assert(p0 == 0x1111u);
        assert(p1 == 0x2222u);
        assert(p2 == 0x3333u);
        assert(untouched == 0u);
        assert(psx_dma_request_words_transferred(&dma) == 2u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u && event.sync_mode == 1u);
        assert(event.ram_to_device && event.completed);
        assert(event.payload_words == 2u);
        assert(psx_bus_read32(&bus, 0x1f801814u, &gpu_status));
        assert((gpu_status & (1u << 28u)) != 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &gpu_status));
        assert(gpu_status == 0x708u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* Request-mode GPU DMA remains queued until GP1 selects RAM-to-GPU,
     * then resumes automatically without rewriting CHCR. */
    {
        PsxDmaController dma = {0};
        uint16_t first = 0u, second = 0u;
        uint32_t value = 0u;
        PsxDmaTransferEvent event = {0};

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 200u | (80u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 2u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000000u));
        assert(psx_bus_write32(&bus, 0x900u, 0x56781234u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x900u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (1u << 16u) | 1u));
        /* GPU direction is still CPU-to-GPU, so DMA must wait. */
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 9u) | 1u));
        assert(psx_dma_active_mask(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &value));
        assert((value & (1u << 24u)) != 0u);
        assert(psx_dma_request_words_transferred(&dma) == 0u);

        /* Unrelated GP1 display commands must not wake the stalled DMA. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x03000001u));
        assert(psx_dma_active_mask(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);
        assert(psx_dma_request_words_transferred(&dma) == 0u);

        /* GP1(04h)=2 changes the endpoint direction and kicks arbitration. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 1u);
        }
        assert(psx_dma_request_words_transferred(&dma) == 1u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u && event.sync_mode == 1u);
        assert(event.ram_to_device && event.completed);
        assert(psx_gpu_vram_read(&gpu, 200u, 80u, &first));
        assert(psx_gpu_vram_read(&gpu, 201u, 80u, &second));
        assert(first == 0x1234u && second == 0x5678u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &value));
        assert((value & (1u << 24u)) == 0u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* A queued GPU->RAM request resumes when GP0(C0h) finishes setting
     * up a VRAM readback stream; no GP1 direction rewrite is required. */
    {
        PsxDmaController dma = {0};
        uint32_t value = 0u;
        uint32_t status = 0u;
        PsxDmaTransferEvent event = {0};

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);

        /* Seed four pixels (two GPUREAD words) using a CPU upload. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 40u | (30u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 4u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x22221111u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x44443333u));

        /* Two one-word BCR blocks must be consumed without losing progress. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000003u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x880u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (2u << 16u) | 1u));
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 9u)));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);

        /* Incomplete C0h setup must not expose stale GPUREAD data. */
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xc0000000u));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);
        assert(psx_bus_write32(&bus, 0x1f801810u, 40u | (30u << 16u)));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);

        /* Final WH starts readback; both blocks must finish in sequence. */
        assert(psx_bus_write32(&bus, 0x1f801810u, 4u | (1u << 16u)));
        assert(psx_bus_read32(&bus, 0x880u, &value));
        assert(value == 0x22221111u);
        assert(psx_bus_read32(&bus, 0x884u, &value));
        assert(value == 0x44443333u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0x888u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0u);
        assert(psx_dma_request_words_transferred(&dma) == 2u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u && event.sync_mode == 1u);
        assert(!event.ram_to_device && event.payload_words == 2u);
        assert(event.completed);
        assert(psx_bus_read32(&bus, 0x1f801814u, &status));
        assert((status & (1u << 27u)) == 0u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* A queued RAM->GPU request remains queued while the DMA direction is wrong, even after GP0(A0h) has all
     * parameters and the CPU-to-VRAM upload stream is actually ready. */
    {
        PsxDmaController dma = {0};
        uint16_t first = 0u, second = 0u;
        PsxDmaTransferEvent event = {0};

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000000u));
        assert(psx_bus_write32(&bus, 0xa00u, 0x56781234u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0xa00u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (1u << 16u) | 1u));
        /* Arm before A0h exists: the request must remain queued. */
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 9u) | 1u));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);

        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        assert(psx_bus_write32(&bus, 0x1f801810u, 300u | (90u << 16u)));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        /* The final WH parameter activates the upload stream and retries DMA2. */
        assert(psx_bus_write32(&bus, 0x1f801810u, 2u | (1u << 16u)));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        /* GP0 has prepared the upload stream; selecting RAM->GPU now
         * wakes the queued request and transfers its pixel word. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 1u);
        }
        assert(psx_dma_request_words_transferred(&dma) == 1u);
        assert(psx_gpu_vram_read(&gpu, 300u, 90u, &first));
        assert(psx_gpu_vram_read(&gpu, 301u, 90u, &second));
        assert(first == 0x1234u && second == 0x5678u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u && event.sync_mode == 1u);
        assert(event.ram_to_device && event.completed);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* A short GPUREAD stream aborts GPU DMA at the first uncommitted
     * destination word and must not signal normal DMA completion. */
    {
        PsxDmaController dma = {0};
        PsxDmaTransferEvent event = {0};
        uint32_t value = 0u;
        uint32_t gpu_status = 0u;
        uint32_t dicr = 0u;
        uint16_t readback_low = 0u;
        uint16_t readback_high = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xc0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 120u | (70u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 1u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000003u));
        assert(psx_bus_write32(&bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 18u)));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x800u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (2u << 16u) | 1u));
        /* Two one-word blocks are requested; only the first has data. */
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 9u)));
        assert(psx_dma_request_words_transferred(&dma) == 1u);
        assert(psx_bus_read32(&bus, 0x800u, &value));
        assert(value == 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0x804u);
        /* BCR now reports the one untransferred word, not the original
         * two-word block, so a later retry cannot overrun the request. */
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0x00010001u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &value));
        assert((value & (1u << 24u)) != 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 26u)) == 0u);
        assert((dicr & (1u << 31u)) == 0u);
        assert(psx_bus_read32(&bus, 0x1f801814u, &gpu_status));
        assert((gpu_status & (1u << 27u)) == 0u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u && event.sync_mode == 1u);
        assert(!event.ram_to_device && !event.completed);
        assert(event.payload_words == 1u);

        /* A fresh C0h readback stream resumes the queued DMA at MADR=0x804.
         * The already committed first word must not be replayed. */
        assert(psx_gpu_vram_read(&gpu, 122u, 70u, &readback_low));
        assert(psx_gpu_vram_read(&gpu, 123u, 70u, &readback_high));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xc0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 122u | (70u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 1u | (1u << 16u)));
        assert(psx_dma_request_words_transferred(&dma) == 2u);
        assert(psx_bus_read32(&bus, 0x804u, &value));
        assert(value == ((uint32_t)readback_low |
                         ((uint32_t)readback_high << 16u)));
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0x808u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &value));
        assert((value & (1u << 24u)) == 0u);
        assert(psx_dma_last_transfer_event(&dma, &event));
        assert(event.channel == 2u && event.sync_mode == 1u);
        assert(!event.ram_to_device && event.completed);
        assert(event.payload_words == 1u);
        assert(psx_bus_read32(&bus, PSX_DMA_DICR_ADDR, &dicr));
        assert((dicr & (1u << 26u)) != 0u);
        assert((dicr & (1u << 31u)) != 0u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* GPU request DMA can be serviced in bounded windows without losing
     * BCR block geometry or completing the channel prematurely. */
    {
        PsxDmaController dma = {0};
        bool completed = false;
        uint32_t value = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 500u | (100u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 8u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x22221111u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x44443333u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x66665555u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0x88887777u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xc0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 500u | (100u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 8u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000003u));

        dma.dpcr |= 1u << 11u;
        assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x20u, 0xb00u));
        assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x24u,
                               (2u << 16u) | 2u));
        assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 9u)));

        assert(psx_dma_execute_gpu_request_window(
            &dma, &memory, &gpu, 1u, &completed));
        assert(!completed);
        assert(psx_dma_request_words_transferred(&dma) == 1u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0xb04u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0x00020001u);

        assert(psx_dma_execute_gpu_request_window(
            &dma, &memory, &gpu, 3u, &completed));
        assert(completed);
        assert(psx_dma_request_words_transferred(&dma) == 4u);
        assert(psx_bus_read32(&bus, 0xb00u, &value));
        assert(value == 0x22221111u);
        assert(psx_bus_read32(&bus, 0xb04u, &value));
        assert(value == 0x44443333u);
        assert(psx_bus_read32(&bus, 0xb08u, &value));
        assert(value == 0x66665555u);
        assert(psx_bus_read32(&bus, 0xb0cu, &value));
        assert(value == 0x88887777u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0u);
    }

    /* GPU request mode is serviced in 16-word bus windows and resumes
     * only after its endpoint re-request delay has elapsed. */
    {
        PsxDmaController dma = {0};
        uint32_t value = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000000u));
        for (uint32_t i = 0u; i < 20u; ++i)
            assert(psx_bus_write32(&bus, 0xc00u + i * 4u,
                                   0x10000000u + i));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0xc00u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                                20u | (1u << 16u)));
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 9u) | 1u));
        assert(psx_dma_request_words_transferred(&dma) == 0u);

        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 600u | (120u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 40u | (1u << 16u)));
        assert(psx_dma_request_words_transferred(&dma) == 0u);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_dma_request_words_transferred(&dma) == 16u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0xc40u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0x00010004u);
        /* A GP1 direction write may re-arbitrate, but cannot skip the
         * endpoint's timed re-request interval. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_dma_request_words_transferred(&dma) == 16u);
        /* Drain the first accepted GP0 window while the DMA endpoint's
         * re-request timer is still active. */
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 16u);
        }

        assert(psx_bus_advance_dma_cycles(&bus,
                                          PSX_DMA_GPU_REQUEST_RETRY_CYCLES - 1u));
        assert(psx_dma_request_words_transferred(&dma) == 16u);
        assert(psx_bus_advance_dma_cycles(&bus, 1u));
        assert(psx_dma_request_words_transferred(&dma) == 20u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x28u, &value));
        assert((value & (1u << 24u)) == 0u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* While GPU request DMA waits for its endpoint re-request interval,
     * a ready SPU request must win arbitration and use the shared bus. */
    {
        PsxDmaController dma = {0};
        PsxSpu test_spu = {0};
        uint32_t value = 0u;
        uint64_t request_words_before_spu = 0u;
        uint64_t data_words_before_spu = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_spu_init(&test_spu));
        bus.spu = &test_spu;
        psx_bus_attach_dma(&bus, &dma);
        {
            size_t serviced = 0u;
            /* The preceding request-window fixture leaves its final four
             * words queued; start this arbitration test with an empty FIFO. */
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 4u);
        }

        /* Prepare a 20-word GPU upload; the first 16-word request window
         * fills GP0 and starts the GPU endpoint retry timer. */
        for (uint32_t i = 0u; i < 20u; ++i)
            assert(psx_bus_write32(&bus, 0x1c00u + i * 4u,
                                   0x21000000u + i));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 620u | (130u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 40u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000000u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x1c00u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               20u | (1u << 16u)));
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 9u) | 1u));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_dma_request_words_transferred(&dma) == 16u);
        assert(dma.gpu_request_delay_cycles_remaining ==
               PSX_DMA_GPU_REQUEST_RETRY_CYCLES);
        assert(psx_gpu_gp0_pending(&gpu) == 16u);

        /* Configure a one-word SPU request. Its channel is enabled after
         * GPU has entered its retry gap; arbitration must not wait for GPU. */
        assert(psx_spu_write16(&test_spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
        assert(psx_spu_write16(&test_spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_bus_write32(&bus, 0x1d00u, 0x89abcdefu));
        request_words_before_spu = psx_dma_request_words_transferred(&dma);
        data_words_before_spu = psx_dma_data_words_transferred(&dma);
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u) | (1u << 19u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x40u, 0x1d00u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x44u, 0x00010001u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000201u));

        assert(psx_dma_request_words_transferred(&dma) ==
               request_words_before_spu + 1u);
        assert(psx_dma_data_words_transferred(&dma) ==
               data_words_before_spu + 1u);
        assert(dma.gpu_request_delay_cycles_remaining ==
               PSX_DMA_GPU_REQUEST_RETRY_CYCLES);
        assert((dma.channel[2].chcr & (1u << 24u)) != 0u);
        assert((dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert(psx_spu_fifo_count(&test_spu) == 2u);
        assert(psx_bus_read32(&bus, 0x1d00u, &value));
        assert(value == 0x89abcdefu);

        /* Finish the GPU request only after its own retry interval. */
        {
            size_t serviced = 0u;
            assert(psx_gpu_gp0_service(&gpu, 16u, &serviced));
            assert(serviced == 16u);
        }
        assert(psx_bus_advance_dma_cycles(
            &bus, PSX_DMA_GPU_REQUEST_RETRY_CYCLES));
        /* Include the one SPU word transferred during the GPU retry gap,
         * then the final four GPU words after its endpoint re-request. */
        assert(psx_dma_request_words_transferred(&dma) ==
               request_words_before_spu + 5u);
        assert((dma.channel[2].chcr & (1u << 24u)) == 0u);
        bus.spu = &spu;
        psx_bus_attach_dma(&bus, NULL);
    }

    /* A resumed GPU request window may cross a BCR block boundary.
     * Three 10-word blocks are serviced as 16 + 14 words, without replay. */
    {
        PsxDmaController dma = {0};
        bool completed = false;
        uint32_t value = 0u;
        uint16_t pixel = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x00000000u));
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 700u | (100u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 60u | (1u << 16u)));
        for (uint32_t i = 0u; i < 30u; ++i)
            assert(psx_memory_write32(&memory, 0x1000u + i * 4u,
                                      0x10000000u + i));
        dma.dpcr |= 1u << 11u;
        assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x20u, 0x1000u));
        assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x24u,
                               (3u << 16u) | 10u));
        assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 9u) | 1u));

        assert(psx_dma_execute_gpu_request_window(
            &dma, &memory, &gpu, 16u, &completed));
        assert(!completed);
        assert(psx_dma_request_words_transferred(&dma) == 16u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0x1040u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0x00020004u);

        assert(psx_dma_execute_gpu_request_window(
            &dma, &memory, &gpu, 16u, &completed));
        assert(completed);
        assert(psx_dma_request_words_transferred(&dma) == 30u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0x1078u);
        assert(psx_dma_read32(&dma, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 0u);
        for (uint32_t i = 0u; i < 60u; ++i) {
            assert(psx_gpu_vram_read(&gpu, 700u + i, 100u, &pixel));
            assert(pixel == (uint16_t)(0x10000000u + i / 2u >> (16u * (i & 1u))));
        }
    }

    /* GPU manual DMA chopping: a four-word A0 upload is split into
     * two-word bursts, yields the bus, then resumes without replaying data. */
    {
        PsxDmaController dma = {0};
        uint32_t value = 0u;
        uint16_t pixel0 = 0u;
        uint16_t pixel1 = 0u;
        uint16_t pixel2 = 0u;
        uint16_t pixel3 = 0u;
        size_t serviced = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 0xa0000000u));
        assert(psx_bus_write32(&bus, 0x1f801810u, 80u | (120u << 16u)));
        assert(psx_bus_write32(&bus, 0x1f801810u, 8u | (1u << 16u)));
        assert(psx_bus_write32(&bus, 0x1000u, 0x22221111u));
        assert(psx_bus_write32(&bus, 0x1004u, 0x44443333u));
        assert(psx_bus_write32(&bus, 0x1008u, 0x66665555u));
        assert(psx_bus_write32(&bus, 0x100cu, 0x88887777u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x1000u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u, 4u));
        /* START + TRIGGER + chopping, with a two-word DMA burst. */
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u) |
                               (1u << 8u) | (1u << 16u) | 1u));
        assert(dma.chopping_in_progress);
        assert(psx_dma_data_words_transferred(&dma) == 2u);
        /* Chopped RAM-to-GP0 now stages the burst; GPU execution is
         * asynchronous and must be serviced before checking rendered VRAM. */
        assert(psx_gpu_gp0_pending(&gpu) == 2u);
        assert(psx_gpu_gp0_service(&gpu, 2u, &serviced));
        assert(serviced == 2u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x20u, &value));
        assert(value == 0x1008u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x24u, &value));
        assert(value == 2u);
        /* Two words in the first burst already contain four 16-bit pixels. */
        assert(psx_gpu_vram_read(&gpu, 80u, 120u, &pixel0));
        assert(psx_gpu_vram_read(&gpu, 81u, 120u, &pixel1));
        assert(psx_gpu_vram_read(&gpu, 82u, 120u, &pixel2));
        assert(psx_gpu_vram_read(&gpu, 83u, 120u, &pixel3));
        assert(pixel0 == 0x1111u);
        assert(pixel1 == 0x2222u);
        assert(pixel2 == 0x3333u);
        assert(pixel3 == 0x4444u);

        /* Enough shared-clock cycles to pass the CPU window and finish. */
        assert(psx_bus_advance_dma_cycles(&bus, 1000u));
        assert(!dma.chopping_in_progress);
        assert(psx_gpu_gp0_pending(&gpu) == 2u);
        assert(psx_gpu_gp0_service(&gpu, 2u, &serviced));
        assert(serviced == 2u);
        assert(psx_dma_data_words_transferred(&dma) == 4u);
        assert(psx_dma_manual_words_transferred(&dma) == 4u);
        assert(psx_gpu_vram_read(&gpu, 84u, 120u, &pixel0));
        assert(psx_gpu_vram_read(&gpu, 85u, 120u, &pixel1));
        assert(psx_gpu_vram_read(&gpu, 86u, 120u, &pixel2));
        assert(psx_gpu_vram_read(&gpu, 87u, 120u, &pixel3));
        assert(pixel0 == 0x5555u);
        assert(pixel1 == 0x6666u);
        assert(pixel2 == 0x7777u);
        assert(pixel3 == 0x8888u);
        assert(psx_bus_read32(&bus, PSX_DMA_BASE_ADDR + 0x28u, &value));
        assert((value & ((1u << 24u) | (1u << 28u))) == 0u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* SPU request-mode DMA yields between 16-word FIFO blocks and
     * resumes only after the modeled shared-clock retry interval. */
    {
        PsxDmaController dma = {0};
        size_t serviced = 0u;
        uint32_t value = 0u;
        uint64_t request_words_before_gpu = 0u;
        uint64_t data_words_before_gpu = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        for (uint32_t i = 0u; i < 32u; ++i)
            assert(psx_memory_write32(&memory, 0x1800u + i * 4u,
                                      0x90000000u + i));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 19u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x40u, 0x1800u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x44u,
                               0x00010020u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000201u));

        assert(psx_dma_data_words_transferred(&dma) == 16u);
        assert(dma.channel[4].madr == 0x1840u);
        assert(dma.spu_request_delay_cycles_remaining ==
               PSX_DMA_SPU_REQUEST_RETRY_CYCLES);
        assert((dma.channel[4].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 28u)) == 0u);
        assert(psx_spu_fifo_count(&spu) == PSX_SPU_FIFO_CAPACITY);
        request_words_before_gpu = psx_dma_request_words_transferred(&dma);
        data_words_before_gpu = psx_dma_data_words_transferred(&dma);

        /* A delayed SPU request must not monopolize arbitration: a ready
         * GPU request can use the bus while SPU DREQ is in its retry gap. */
        assert(psx_memory_write32(&memory, 0x1900u, 0x00001234u));
        /* Queue GPU DMA while its endpoint direction is disabled, then
         * enable RAM-to-GP0 so the normal endpoint wake-up path arbitrates. */
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000000u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x20u, 0x1900u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x24u,
                               (1u << 16u) | 1u));
        assert(!psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x28u,
                                (1u << 24u) | (1u << 9u) | 1u));
        assert((psx_dma_queued_mask(&dma) & (1u << 2u)) != 0u);
        assert(psx_bus_write32(&bus, 0x1f801814u, 0x04000002u));
        assert(psx_dma_request_words_transferred(&dma) ==
               request_words_before_gpu + 1u);
        assert(dma.spu_request_delay_cycles_remaining ==
               PSX_DMA_SPU_REQUEST_RETRY_CYCLES);
        assert(dma.channel[4].madr == 0x1840u);
        assert((dma.channel[2].chcr & (1u << 24u)) == 0u);

        /* The endpoint must consume the first FIFO block before it can
         * accept the next one; elapsed time alone cannot replay samples. */
        assert(psx_spu_fifo_service_block(&spu, &serviced));
        assert(serviced == PSX_SPU_FIFO_CAPACITY);
        /* Consuming the first request block must commit the exact RAM
         * payload, in little-endian halfword order, before DMA resumes. */
        assert(spu.ram[0x800u] == 0x00u && spu.ram[0x801u] == 0x00u);
        assert(spu.ram[0x802u] == 0x00u && spu.ram[0x803u] == 0x90u);
        assert(spu.transfer_address == 0x840u);
        assert(psx_bus_advance_dma_cycles(
            &bus, PSX_DMA_SPU_REQUEST_RETRY_CYCLES - 1u));
        assert(psx_dma_data_words_transferred(&dma) == data_words_before_gpu + 1u);
        assert(dma.spu_request_delay_cycles_remaining == 1u);
        assert(dma.channel[4].madr == 0x1840u);

        assert(psx_bus_advance_dma_cycles(&bus, 1u));
        assert(psx_dma_data_words_transferred(&dma) == data_words_before_gpu + 17u);
        assert(dma.spu_request_delay_cycles_remaining == 0u);
        assert(dma.channel[4].madr == 0x1880u);
        assert((dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((dma.channel[4].bcr >> 16u) == 0u);
        assert((dma.dicr & (1u << 28u)) != 0u);
        assert(psx_bus_read32(&bus, 0x1800u, &value));
        assert(value == 0x90000000u);
        assert(psx_bus_read32(&bus, 0x183cu, &value));
        assert(value == 0x9000000fu);
        assert(psx_spu_fifo_count(&spu) == PSX_SPU_FIFO_CAPACITY);
        assert(psx_spu_fifo_service_block(&spu, &serviced));
        assert(serviced == PSX_SPU_FIFO_CAPACITY);
        assert(spu.ram[0x840u] == 0x10u && spu.ram[0x841u] == 0x00u);
        assert(spu.ram[0x87cu] == 0x1fu && spu.ram[0x87du] == 0x00u);
        assert(spu.ram[0x87eu] == 0x00u && spu.ram[0x87fu] == 0x90u);
        assert(spu.transfer_address == 0x880u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* SPU request-mode DMA read refills the output FIFO from SPU RAM,
     * yields after one 16-word block, then resumes on the retry clock. */
    {
        PsxDmaController dma = {0};
        uint32_t value = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        for (uint32_t i = 0u; i < PSX_SPU_FIFO_CAPACITY * 2u; ++i) {
            spu.ram[0x800u + i * 2u] = (uint8_t)i;
            spu.ram[0x801u + i * 2u] = (uint8_t)(0x80u + i);
        }
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
        assert(psx_spu_write16(&spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 19u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x40u, 0x1a00u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x44u,
                               0x00010020u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000200u));

        assert(psx_dma_data_words_transferred(&dma) == 16u);
        assert(dma.channel[4].madr == 0x1a40u);
        assert(dma.spu_request_delay_cycles_remaining ==
               PSX_DMA_SPU_REQUEST_RETRY_CYCLES);
        assert((dma.channel[4].chcr & (1u << 24u)) != 0u);
        assert((dma.dicr & (1u << 28u)) == 0u);
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(psx_bus_read32(&bus, 0x1a00u, &value));
        assert(value == 0x81018000u);
        assert(psx_bus_read32(&bus, 0x1a3cu, &value));
        assert(value == 0x9f1f9e1eu);

        /* The second FIFO window is not produced early. */
        assert(psx_bus_advance_dma_cycles(
            &bus, PSX_DMA_SPU_REQUEST_RETRY_CYCLES - 1u));
        assert(psx_dma_data_words_transferred(&dma) == 16u);
        assert(dma.spu_request_delay_cycles_remaining == 1u);
        assert(psx_bus_advance_dma_cycles(&bus, 1u));

        assert(psx_dma_data_words_transferred(&dma) == 32u);
        assert(dma.spu_request_delay_cycles_remaining == 0u);
        assert(dma.channel[4].madr == 0x1a80u);
        assert((dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((dma.channel[4].bcr >> 16u) == 0u);
        assert((dma.dicr & (1u << 28u)) != 0u);
        assert(psx_bus_read32(&bus, 0x1a40u, &value));
        assert(value == 0xa121a020u);
        assert(psx_spu_fifo_count(&spu) == 0u);
        assert(spu.transfer_address == 0x0880u);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* SPU manual DMA is exercised end-to-end through the shared bus in
     * both directions: RAM -> SPU RAM, then SPU RAM -> main RAM. */
    {
        PsxDmaController dma = {0};
        PsxSpu dma_spu = {0};
        uint32_t value = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_spu_init(&dma_spu));
        bus.spu = &dma_spu;
        psx_bus_attach_dma(&bus, &dma);
        /* Reuse the same low-RAM fixture as the DMA unit test so this
         * integration case isolates bus arbitration and endpoint routing. */
        assert(psx_bus_write32(&bus, 0x0200u, 0x1234abcdu));
        assert(psx_bus_write32(&bus, 0x0204u, 0x5678def0u));
        assert(psx_bus_read32(&bus, 0x0200u, &value));
        assert(value == 0x1234abcdu);
        assert(psx_bus_read32(&bus, 0x0204u, &value));
        assert(value == 0x5678def0u);
        assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
        assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 19u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x40u, 0x0200u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x44u, 2u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000001u));
        assert(psx_dma_data_words_transferred(&dma) == 2u);
        assert(dma_spu.ram[0x200u] == 0xcdu && dma_spu.ram[0x201u] == 0xabu);
        assert(dma_spu.ram[0x202u] == 0x34u && dma_spu.ram[0x203u] == 0x12u);
        assert(dma_spu.ram[0x204u] == 0xf0u && dma_spu.ram[0x205u] == 0xdeu);
        assert(dma_spu.ram[0x206u] == 0x78u && dma_spu.ram[0x207u] == 0x56u);
        assert(dma_spu.transfer_address == 0x208u);
        assert(dma.channel[4].madr == 0x0208u);
        assert(dma.channel[4].bcr == 0u);
        assert((dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 28u)) != 0u);

        /* Reverse direction: the SPU read FIFO is filled from SPU RAM,
         * then DMA writes the two reconstructed words into main RAM. */
        assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
        assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x40u, 0x0240u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x44u, 2u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000000u));
        assert(psx_dma_data_words_transferred(&dma) == 4u);
        assert(psx_bus_read32(&bus, 0x0240u, &value));
        assert(value == 0x1234abcdu);
        assert(psx_bus_read32(&bus, 0x0244u, &value));
        assert(value == 0x5678def0u);
        assert(dma.channel[4].madr == 0x0248u);
        assert(dma.channel[4].bcr == 0u);
        assert(dma_spu.transfer_address == 0x208u);
        assert((dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 28u)) != 0u);
        psx_bus_attach_dma(&bus, NULL);
        bus.spu = &spu;
    }

    /* SPU IRQA reached through the CPU transfer-data port must pulse
     * IRQ9 once, latch I_STAT, and allow a later address hit to re-arm it. */
    {
        PsxDmaController dma = {0};
        uint16_t irq_status = 0u;

        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        psx_bus_attach_dma(&bus, &dma);
        assert(psx_bus_write16(&bus, PSX_IRQ_MASK_ADDR,
                               (uint16_t)(1u << 9u)));
        assert(psx_bus_write16(&bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 9u)));
        assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0020u));
        assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
        assert(psx_bus_write16(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, PSX_SPU_IRQ_ENABLE));
        assert(psx_bus_write32(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_DATA_OFFSET, 0x12345678u));
        assert((irq.source_level & (1u << 9u)) == 0u);
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &irq_status));
        assert((irq_status & (1u << 9u)) != 0u);

        /* Clear the latched event; the next transfer starts beyond IRQA. */
        assert(psx_bus_write16(&bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 9u)));
        assert(psx_bus_write32(&bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_DATA_OFFSET, 0x9abcdef0u));
        assert(psx_bus_read16(&bus, PSX_IRQ_STAT_ADDR, &irq_status));
        assert((irq_status & (1u << 9u)) == 0u);
        psx_bus_attach_dma(&bus, NULL);
    }


    /* Clearing CHCR.START must also retire a DMA3 request that is suspended
     * at a CD-ROM sector boundary; it must not remain resumable forever. */
    {
        PsxDmaController dma = {0};
        PsxCdrom cdrom = {0};
        static uint8_t iso[2u * PSX_CDROM_SECTOR_SIZE];
        for (unsigned i = 0u; i < sizeof(iso); ++i)
            iso[i] = (uint8_t)(i * 9u + 0x31u);
        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_cdrom_init(&cdrom));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
        psx_bus_attach_dma(&bus, &dma);
        psx_bus_attach_cdrom(&bus, &cdrom);
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 15u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x600u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 1024u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(bus.cdrom_dma_in_progress);
        assert(psx_bus_advance_dma_cycles(&bus, 512u));
        assert(bus.cdrom_dma_suspended);
        assert(!bus.cdrom_dma_in_progress);
        assert(psx_dma_cdrom_words_transferred(&dma) == 512u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u, 0u));
        assert(psx_bus_advance_dma_cycles(&bus, 1u));
        assert(!bus.cdrom_dma_suspended);
        assert(!bus.cdrom_dma_in_progress);
        assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 3u)) == 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) == 512u);
        psx_cdrom_unmount(&cdrom);
        psx_bus_attach_cdrom(&bus, NULL);
        psx_bus_attach_dma(&bus, NULL);
    }

    /* Cancelling during an active timed DMA3 window must discard the
     * remaining window without committing more words or raising completion. */
    {
        PsxDmaController dma = {0};
        PsxCdrom cdrom = {0};
        static uint8_t iso[PSX_CDROM_SECTOR_SIZE];
        for (unsigned i = 0u; i < sizeof(iso); ++i)
            iso[i] = (uint8_t)(i * 13u + 0x47u);
        assert(psx_dma_init(&dma));
        dma.dicr = 0x7fu << 16u;           /* completion flags are only latched for enabled channels */
        assert(psx_cdrom_init(&cdrom));
        assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));
        psx_bus_attach_dma(&bus, &dma);
        psx_bus_attach_cdrom(&bus, &cdrom);
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 2u, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_bus_write8(&bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write32(&bus, PSX_DMA_DPCR_ADDR,
                               dma.dpcr | (1u << 15u)));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x800u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u, 512u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(bus.cdrom_dma_in_progress);
        assert(bus.cdrom_dma_cycles_remaining != 0u);
        const uint64_t transferred_before_cancel =
            psx_dma_cdrom_words_transferred(&dma);
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u, 0u));
        assert(!bus.cdrom_dma_in_progress);
        assert(!bus.cdrom_dma_suspended);
        assert(bus.cdrom_dma_cycles_remaining == 0u);
        assert(psx_bus_advance_dma_cycles(&bus, 4096u));
        assert(psx_dma_cdrom_words_transferred(&dma) ==
               transferred_before_cancel);
        assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 27u)) == 0u);
        assert((psx_dma_queued_mask(&dma) & (1u << 3u)) == 0u);

        /* The cancelled request must not poison the channel: arm a fresh
         * DMA3 request for the unread portion of the sector still in the
         * CD-ROM FIFO and verify that it completes normally. */
        const uint64_t remaining_words =
            (uint64_t)(cdrom.data_count / sizeof(uint32_t));
        assert(remaining_words != 0u);
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x30u, 0x1000u));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x34u,
                               (uint32_t)remaining_words));
        assert(psx_bus_write32(&bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(bus.cdrom_dma_in_progress);
        assert(psx_bus_advance_dma_cycles(&bus, 1024u));
        assert(!bus.cdrom_dma_in_progress);
        assert(!bus.cdrom_dma_suspended);
        assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((dma.dicr & (1u << 27u)) != 0u);
        assert(psx_dma_cdrom_words_transferred(&dma) ==
               transferred_before_cancel + remaining_words);

        /* Check the committed prefix and resumed suffix byte-for-byte.
         * This catches FIFO loss/duplication across cancellation, not just
         * a plausible final transfer counter. */
        for (unsigned word_index = 0u; word_index < 32u; ++word_index) {
            const unsigned offset = word_index * 4u;
            const uint32_t expected =
                (uint32_t)iso[offset] |
                ((uint32_t)iso[offset + 1u] << 8u) |
                ((uint32_t)iso[offset + 2u] << 16u) |
                ((uint32_t)iso[offset + 3u] << 24u);
            assert(psx_memory_read32(&memory, 0x800u + offset, &word));
            assert(word == expected);
        }
        for (uint32_t word_index = 0u;
             word_index < (uint32_t)remaining_words; ++word_index) {
            const unsigned offset = (word_index + 32u) * 4u;
            const uint32_t expected =
                (uint32_t)iso[offset] |
                ((uint32_t)iso[offset + 1u] << 8u) |
                ((uint32_t)iso[offset + 2u] << 16u) |
                ((uint32_t)iso[offset + 3u] << 24u);
            assert(psx_memory_read32(&memory, 0x1000u +
                                     word_index * 4u, &word));
            assert(word == expected);
        }

        psx_cdrom_unmount(&cdrom);
        psx_bus_attach_cdrom(&bus, NULL);
        psx_bus_attach_dma(&bus, NULL);
    }

    puts("bus tests passed");
    return 0;
}

#include "dreampsx/machine.h"
#include "dreampsx/irq.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    PsxMachine machine;
    uint8_t *ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *gpu_vram = (uint16_t *)calloc(PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    uint32_t word = 0u;
    uint16_t half = 0u;
    static uint8_t cdrom_iso[PSX_CDROM_SECTOR_SIZE * 2u];
    unsigned cdrom_i;

    assert(ram && bios && gpu_vram);
    assert(psx_machine_init(&machine, ram, PSX_RAM_SIZE, bios, PSX_BIOS_SIZE,
                            gpu_vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    assert(machine.bus.initialized);
    {
        PsxDmaTransferEvent event;
        assert(!psx_dma_last_transfer_event(&machine.dma, &event));
    }

    /* DMA channel registers are visible through physical and KSEG1 bus
     * addresses; channel 2 is reserved for the GPU transfer path. */
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00102003u));
    assert(psx_bus_write32(&machine.bus, 0xbf8010a4u, 0x00020008u));
    assert(psx_bus_write32(&machine.bus, 0xbf8010a8u, 0x00000201u));
    assert(psx_bus_read32(&machine.bus, 0x1f8010a0u, &word));
    assert(word == 0x00102000u);
    assert(psx_bus_read32(&machine.bus, 0xbf8010a4u, &word));
    assert(word == 0x00020008u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert(word == 0x00000201u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010f0u, &word));
    assert(word == 0x07654321u);

    /* CPU-facing bus reaches RAM and its KSEG aliases. */
    assert(psx_bus_write32(&machine.bus, 0x00000100u, 0x1234abcdu));
    assert(psx_bus_read32(&machine.bus, 0x80000100u, &word));
    assert(word == 0x1234abcdu);
    assert(psx_bus_read32(&machine.bus, 0xa0000100u, &word));
    assert(word == 0x1234abcdu);

    /* The same bus reaches IRQ controller through physical and KSEG1 MMIO. */
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_MASK_ADDR, (uint16_t)(1u << 2)));
    assert(psx_bus_read16(&machine.bus, 0xbf801074u, &half));
    assert(half == (uint16_t)(1u << 2));

    psx_irq_set_line(&machine.irq, 2u, true);
    assert(psx_bus_read16(&machine.bus, 0x1f801070u, &half));
    assert((half & (1u << 2)) != 0u);

    /* I_STAT is write-zero-to-clear through the CPU-facing bus. */
    assert(psx_bus_write16(&machine.bus, 0x1f801070u,
                           (uint16_t)~(1u << 2)));
    assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &half));
    assert((half & (1u << 2)) == 0u);

    /* SPU IRQA is routed through the machine bus to interrupt source 9.
     * The source is pulsed, I_STAT latches it, and a later hit can relatch
     * after software acknowledges the previous event. */
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0020u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, PSX_SPU_IRQ_ENABLE));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x1357u));
    assert((psx_irq_read_stat(&machine.irq) & (1u << 9u)) != 0u);
    assert((machine.irq.source_level & (1u << 9u)) == 0u);
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 9u)));
    assert((psx_irq_read_stat(&machine.irq) & (1u << 9u)) == 0u);
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0020u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_DATA_OFFSET, 0x2468u));
    assert((psx_irq_read_stat(&machine.irq) & (1u << 9u)) != 0u);
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 9u)));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0u));

    /* CD-ROM byte registers use the bank selector and route INT3 to IRQ2. */
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_MASK_ADDR,
                           (uint16_t)(1u << 2u)));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x1fu));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x15u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert((machine.irq.source_level & (1u << 2u)) != 0u);
    assert((psx_irq_read_stat(&machine.irq) & (1u << 2u)) != 0u);
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert((machine.irq.source_level & (1u << 2u)) == 0u);
    assert((psx_irq_read_stat(&machine.irq) & (1u << 2u)) != 0u);
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 2u)));
    assert((psx_irq_read_stat(&machine.irq) & (1u << 2u)) == 0u);

    /* Machine-level timed CD-ROM sector delivery and IRQ2 propagation. */
    for (cdrom_i = 0u; cdrom_i < sizeof(cdrom_iso); ++cdrom_i)
        cdrom_iso[cdrom_i] = (uint8_t)(
            ((cdrom_i / PSX_CDROM_SECTOR_SIZE) * 0x40u) +
            (cdrom_i & 0xffu));
    assert(psx_cdrom_mount_iso(&machine.cdrom, cdrom_iso,
                               sizeof(cdrom_iso)));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x15u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    for (cdrom_i = 0u; cdrom_i < PSX_CDROM_SECTOR_SIZE; ++cdrom_i)
        assert(psx_bus_read8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u,
                             (uint8_t *)&half));
    assert(machine.cdrom.data_count == 0u);
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert((machine.irq.source_level & (1u << 2u)) == 0u);
    assert(psx_machine_cdrom_advance_sector(&machine));
    assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    assert((machine.irq.source_level & (1u << 2u)) != 0u);
    assert(psx_bus_read8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u,
                         (uint8_t *)&word));
    assert((word & 0xffu) == 0x40u);
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x01u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    for (cdrom_i = 1u; cdrom_i < PSX_CDROM_SECTOR_SIZE; ++cdrom_i)
        assert(psx_bus_read8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u,
                             (uint8_t *)&half));
    assert(!psx_machine_cdrom_advance_sector(&machine));
    assert((machine.irq.source_level & (1u << 2u)) != 0u);
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert((machine.irq.source_level & (1u << 2u)) == 0u);

    /* Re-read sector zero through DMA3. CD-ROM DMA is a forced SyncMode-0
     * device-to-RAM burst, with the data FIFO enabled in bank 2. */
    psx_cdrom_reset(&machine.cdrom);
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x80u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x0eu));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x15u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x80u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 2u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR,
                           0x07654321u | (1u << 15u)));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, 1u << 19u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010b0u, 0x00001000u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010b4u, 512u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010b8u, 0x11000000u));
    /* DMA3 now retires after sixteen timed 32-word windows. */
    assert(psx_bus_advance_dma_cycles(
        &machine.bus, PSX_CDROM_SECTOR_SIZE / 4u));
    assert(machine.cdrom.data_count == 0u);
    assert(psx_dma_cdrom_words_transferred(&machine.dma) == 512u);
    assert(psx_bus_read32(&machine.bus, 0x00001000u, &word));
    assert(word == 0x03020100u);
    assert(psx_bus_read32(&machine.bus, 0x00001004u, &word));
    assert(word == 0x07060504u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010b8u, &word));
    assert((word & (1u << 24u)) == 0u);
    assert(psx_bus_read32(&machine.bus, PSX_DMA_DICR_ADDR, &word));
    assert((word & (1u << 27u)) != 0u);
    {
        PsxDmaTransferEvent event;
        assert(psx_dma_last_transfer_event(&machine.dma, &event));
        assert(event.channel == 3u);
        assert(event.sync_mode == 0u);
        assert(!event.ram_to_device);
        assert(event.completed);
        assert(event.payload_words == 512u);
    }

    /* CD-ROM sector cadence is now driven by the PS1 system clock:
     * 150 sectors/s at double speed, independent of cycle-call chunking. */
    assert(psx_machine_advance_system_cycles(
        &machine, PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES / 2u));
    assert(machine.cdrom.data_count == 0u);
    assert(psx_machine_advance_system_cycles(
        &machine, PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES / 2u - 1u));
    assert(machine.cdrom.data_count == 0u);
    assert(machine.cdrom_sector_cycle_phase ==
           PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES - 1u);
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
    assert(machine.cdrom.location[2] == 0x01u);
    {
        uint32_t cd_word = 0u;
        assert(psx_cdrom_read_data32(&machine.cdrom, &cd_word));
        assert(cd_word == 0x43424140u);
    }

    /* If the one-sector buffer is not drained by the next deadline, retain
     * one pending sector event. Once drained, a zero-cycle tick services it. */
    assert(psx_machine_advance_system_cycles(
        &machine, PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES));
    assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE - 4u);
    assert(machine.cdrom_sector_cycle_phase ==
           PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES);
    for (cdrom_i = 4u; cdrom_i < PSX_CDROM_SECTOR_SIZE; ++cdrom_i)
        assert(psx_bus_read8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u,
                             (uint8_t *)&half));
    assert(machine.cdrom.data_count == 0u);
    assert(psx_machine_advance_system_cycles(&machine, 0u));
    assert(!machine.cdrom.read_active);
    assert((machine.cdrom.interrupt_flags & (1u << 4u)) != 0u);
    assert(machine.cdrom_sector_cycle_phase == 0u);

    /* Pause's second response is timed by the machine clock and reaches IRQ2. */
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x17u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
    assert(machine.cdrom.pending_command == 0x09u);
    assert(psx_machine_advance_system_cycles(
        &machine, PSX_CDROM_PAUSE_DOUBLE_CYCLES - 1u));
    assert(machine.cdrom.pending_command == 0x09u);
    assert((machine.cdrom.interrupt_flags & (1u << 1u)) == 0u);
    assert(psx_machine_advance_system_cycles(&machine, 1u));
    assert(machine.cdrom.pending_command == 0u);
    assert((machine.cdrom.interrupt_flags & (1u << 1u)) != 0u);
    assert((machine.irq.source_level & (1u << 2u)) != 0u);
    assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
    assert((machine.irq.source_level & (1u << 2u)) == 0u);

    /* GPU registers share the machine bus and update its VRAM state. */
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 0x0200ff00u));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 0u));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&machine.gpu, 0u, 0u, &half));
    assert(half == 0x03e0u);
    assert(psx_bus_read32(&machine.bus, 0xbf801814u, &word));
    assert(word == 0x14802000u);

    /* Channel 2 manual DMA streams a GP0 fill command from RAM into VRAM. */
    assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000002u));
    assert(psx_bus_write32(&machine.bus, 0x00000400u, 0x0200ff00u));
    assert(psx_bus_write32(&machine.bus, 0x00000404u, 0x00000014u));
    assert(psx_bus_write32(&machine.bus, 0x00000408u, 0x00010002u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010f0u,
                           0x07654321u | (1u << 11u)));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, 1u << 18u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00000400u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 3u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x11000001u));
    {
        size_t serviced = 0u;
        assert(machine.gpu.gp0_fifo[machine.gpu.gp0_fifo_read] ==
               0x0200ff00u);
        assert(machine.gpu.gp0_fifo[(machine.gpu.gp0_fifo_read + 1u) & 15u] ==
               0x00000014u);
        assert(machine.gpu.gp0_fifo[(machine.gpu.gp0_fifo_read + 2u) & 15u] ==
               0x00010002u);
        assert(psx_gpu_gp0_service(&machine.gpu, 16u, &serviced));
        assert(serviced == 3u);
    }
    assert(psx_gpu_advance_cycles_x100(&machine.gpu, 1628u));
    assert(machine.gpu.parameter_expected == 0u);
    assert(psx_gpu_vram_read(&machine.gpu, 20u, 0u, &half));
    assert(half == 0x03e0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a0u, &word));
    assert(word == 0x00000400u); /* SyncMode 0 retains the programmed MADR. */
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert((word & ((1u << 24u) | (1u << 28u))) == 0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010f4u, &word));
    assert((word & (1u << 26u)) != 0u);
    assert(psx_dma_data_words_transferred(&machine.dma) == 515u);
    assert(psx_dma_manual_words_transferred(&machine.dma) == 3u);
    assert(psx_dma_request_words_transferred(&machine.dma) == 0u);
    assert(psx_dma_linked_list_words_transferred(&machine.dma) == 0u);
    assert(psx_dma_linked_list_headers_read(&machine.dma) == 0u);

    /* A channel armed while DPCR disables GPU DMA remains pending. Enabling
     * channel 2 later must launch the already-programmed transfer. */
    assert(psx_bus_write32(&machine.bus, 0x1f8010f0u, 0x07654321u));
    assert(psx_bus_write32(&machine.bus, 0x00000420u, 0x020000ffu));
    assert(psx_bus_write32(&machine.bus, 0x00000424u, 0x00000028u));
    assert(psx_bus_write32(&machine.bus, 0x00000428u, 0x00010010u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00000420u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 3u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x11000001u));
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert((word & (1u << 24u)) != 0u);
    assert(psx_gpu_vram_read(&machine.gpu, 40u, 0u, &half));
    assert(half == 0u);
    assert(psx_bus_write32(&machine.bus, 0x1f8010f0u,
                           0x07654321u | (1u << 11u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&machine.gpu, 16u, &serviced));
        assert(serviced == 3u);
    }
    assert(psx_gpu_advance_cycles_x100(&machine.gpu, 1628u));
    assert(psx_gpu_vram_read(&machine.gpu, 40u, 0u, &half));
    assert(half == 0x001fu);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert((word & (1u << 24u)) == 0u);
    assert(psx_dma_data_words_transferred(&machine.dma) == 518u);
    assert(psx_dma_manual_words_transferred(&machine.dma) == 6u);

    /* GPU readback through channel 2: two VRAM pixels become one RAM word. */
    assert(psx_bus_write32(&machine.bus, 0x1f8010f4u, (1u << 26u) | (1u << 18u)));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 0xc0000000u));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 20u));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 2u | (1u << 16u)));
    assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000003u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00000500u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 1u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x11000000u));
    assert(psx_bus_read32(&machine.bus, 0x00000500u, &word));
    assert(word == 0x03e003e0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a0u, &word));
    assert(word == 0x00000500u); /* Manual readback is also SyncMode 0. */
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert((word & ((1u << 24u) | (1u << 28u))) == 0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010f4u, &word));
    assert((word & (1u << 26u)) != 0u);
    assert(psx_dma_data_words_transferred(&machine.dma) == 519u);
    assert(psx_dma_manual_words_transferred(&machine.dma) == 7u);

    /* Linked-list DMA: a GP0 fill command is deliberately split across
     * two packets; packet headers are metadata, not GP0 command words. */
    assert(psx_bus_write32(&machine.bus, 0x1f8010f4u, (1u << 26u) | (1u << 18u)));
    assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000002u));
    assert(psx_bus_write32(&machine.bus, 0x00000600u, 0x02000610u));
    assert(psx_bus_write32(&machine.bus, 0x00000604u, 0x0200ff00u));
    assert(psx_bus_write32(&machine.bus, 0x00000608u, 0x0000001eu));
    assert(psx_bus_write32(&machine.bus, 0x00000610u, 0x01ffffffu));
    assert(psx_bus_write32(&machine.bus, 0x00000614u, 0x00010002u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00000600u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 0u)); /* ignored in linked-list mode */
    assert(psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x01000401u));
    /* The linked-list transfer is FIFO-backed; drain the three accepted
     * words before inspecting VRAM in this direct machine/bus test. */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&machine.gpu, 16u, &serviced));
        assert(serviced == 3u);
    }
    assert(psx_gpu_advance_cycles_x100(&machine.gpu, 1628u));
    assert(psx_gpu_vram_read(&machine.gpu, 30u, 0u, &half));
    assert(half == 0x03e0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a0u, &word));
    assert(word == 0x00ffffffu);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert((word & (1u << 24u)) == 0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010f4u, &word));
    assert((word & (1u << 26u)) != 0u);
    assert(psx_dma_data_words_transferred(&machine.dma) == 522u);
    assert(psx_dma_linked_list_words_transferred(&machine.dma) == 3u);
    assert(psx_dma_linked_list_headers_read(&machine.dma) == 2u);

    /* Request/block DMA: two three-word blocks carry two GP0 fills. */
    assert(psx_gpu_gp0_pending(&machine.gpu) == 0u);
    assert(machine.gpu.transfer_mode == PSX_GPU_TRANSFER_IDLE);
    assert(machine.gpu.parameter_expected == 0u);
    assert(psx_bus_write32(&machine.bus, 0x1f8010f4u, (1u << 26u) | (1u << 18u)));
    assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000002u));
    assert(psx_bus_write32(&machine.bus, 0x00000700u, 0x0200ff00u));
    assert(psx_bus_write32(&machine.bus, 0x00000704u, 0x00000028u));
    assert(psx_bus_write32(&machine.bus, 0x00000708u, 0x00010002u));
    assert(psx_bus_write32(&machine.bus, 0x0000070cu, 0x020000ffu));
    assert(psx_bus_write32(&machine.bus, 0x00000710u, 0x00000030u));
    assert(psx_bus_write32(&machine.bus, 0x00000714u, 0x00010002u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00000700u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 0x00020003u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x01000201u));
    /* This unit test drives bus MMIO directly rather than advancing the
     * machine clock, so service the accepted GP0 FIFO words explicitly. */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&machine.gpu, 16u, &serviced));
        assert(serviced == 3u);
        assert(psx_gpu_advance_cycles_x100(&machine.gpu, 1628u));
        assert(psx_gpu_gp0_service(&machine.gpu, 16u, &serviced));
        assert(serviced == 3u);
        assert(psx_gpu_advance_cycles_x100(&machine.gpu, 1628u));
    }
    assert(psx_gpu_vram_read(&machine.gpu, 40u, 0u, &half));
    assert(half == 0x03e0u);
    assert(psx_gpu_vram_read(&machine.gpu, 48u, 0u, &half));
    assert(half == 0x001fu);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a0u, &word));
    assert(word == 0x00000718u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a4u, &word));
    assert(word == 0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert((word & (1u << 24u)) == 0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010f4u, &word));
    assert((word & (1u << 26u)) != 0u);
    assert(psx_dma_data_words_transferred(&machine.dma) == 528u);
    assert(psx_dma_request_words_transferred(&machine.dma) == 6u);

    /* Request/block DMA also supports GPUREAD-to-RAM image transfers. */
    assert(psx_bus_write32(&machine.bus, 0x1f8010f4u, (1u << 26u) | (1u << 18u)));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 0xc0000000u));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 40u));
    assert(psx_bus_write32(&machine.bus, 0x1f801810u, 2u | (1u << 16u)));
    assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000003u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00000800u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 0x00010001u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x01000200u));
    assert(psx_bus_read32(&machine.bus, 0x00000800u, &word));
    assert(word == 0x03e003e0u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a0u, &word));
    assert(word == 0x00000804u);
    assert(psx_bus_read32(&machine.bus, 0x1f8010a8u, &word));
    assert((word & (1u << 24u)) == 0u);
    assert(psx_dma_data_words_transferred(&machine.dma) == 529u);
    assert(psx_dma_request_words_transferred(&machine.dma) == 7u);

    /* DMA master interrupt: DICR channel-2 enable plus master enable
     * must raise PS1 interrupt-controller source 3 on transfer completion. */
    assert(psx_bus_write32(&machine.bus, 0x1f8010f4u, (1u << 26u) | (1u << 18u)));
    assert(psx_bus_write32(&machine.bus, 0x1f8010f4u,
                           (1u << 23u) | (1u << 18u)));
    assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000002u));
    assert(psx_bus_write32(&machine.bus, 0x00000900u, 0x0200ff00u));
    assert(psx_bus_write32(&machine.bus, 0x00000904u, 0x00000032u));
    assert(psx_bus_write32(&machine.bus, 0x00000908u, 0x00010002u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00000900u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 3u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x11000001u));
    assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &half));
    assert((half & (1u << 3u)) != 0u);
    assert((machine.irq.source_level & (1u << 3u)) != 0u);
    assert(psx_dma_data_words_transferred(&machine.dma) == 532u);
    {
        PsxDmaTransferEvent event;
        assert(psx_dma_last_transfer_event(&machine.dma, &event));
        assert(event.sequence >= 1u);
        assert(event.channel == 2u);
        assert(event.sync_mode == 0u);
        assert(event.ram_to_device);
        assert(event.completed);
        assert(event.payload_words == 3u);
        assert(event.packet_headers == 0u);
    }
    assert(psx_dma_manual_words_transferred(&machine.dma) == 10u);
    assert(psx_dma_request_words_transferred(&machine.dma) == 7u);
    assert(psx_dma_linked_list_words_transferred(&machine.dma) == 3u);
    assert(psx_dma_manual_words_transferred(&machine.dma) +
           psx_dma_request_words_transferred(&machine.dma) +
           psx_dma_linked_list_words_transferred(&machine.dma) +
           psx_dma_cdrom_words_transferred(&machine.dma) ==
           psx_dma_data_words_transferred(&machine.dma));

    /* Clearing the DMA completion flag drops the source line, while the
     * latched I_STAT request remains until software acknowledges it. */
    assert(psx_bus_write32(&machine.bus, 0x1f8010f4u, (1u << 26u) | (1u << 18u)));
    assert((machine.irq.source_level & (1u << 3u)) == 0u);
    assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &half));
    assert((half & (1u << 3u)) != 0u);
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 3u)));
    assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &half));
    assert((half & (1u << 3u)) == 0u);

    /* DICR force-IRQ is independent of per-channel flags/enables and is
     * delivered through the same DMA source line. */
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, 1u << 15u));
    assert((machine.irq.source_level & (1u << 3u)) != 0u);
    assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &half));
    assert((half & (1u << 3u)) != 0u);
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, 0u));
    assert((machine.irq.source_level & (1u << 3u)) == 0u);
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 3u)));
    assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &half));
    assert((half & (1u << 3u)) == 0u);

    /* A channel completion flag alone must not assert the DMA IRQ when its
     * channel enable bit is clear, even if the master enable is set. */
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
                           (1u << 23u) | (1u << 26u)));
    assert((machine.irq.source_level & (1u << 3u)) == 0u);
    assert(psx_bus_read32(&machine.bus, PSX_DMA_DICR_ADDR, &word));
    assert((word & (1u << 31u)) == 0u);
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, (1u << 26u) | (1u << 18u)));

    /* An out-of-range RAM source must produce a failed DMA event without
     * counting a payload word or clearing the outstanding request. */
    assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000002u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a0u, 0x00800000u));
    assert(psx_bus_write32(&machine.bus, 0x1f8010a4u, 1u));
    assert(!psx_bus_write32(&machine.bus, 0x1f8010a8u, 0x11000001u));
    {
        PsxDmaTransferEvent event;
        assert(psx_dma_last_transfer_event(&machine.dma, &event));
        assert(event.sequence >= 2u);
        assert(event.channel == 2u);
        assert(event.sync_mode == 0u);
        assert(event.ram_to_device);
        assert(!event.completed);
        assert(event.payload_words == 0u);
        assert(event.packet_headers == 0u);
    }
    assert((psx_dma_queued_mask(&machine.dma) & (1u << 2u)) != 0u);

    /* BIOS is readable; unmapped hardware and misaligned words are rejected. */
    assert(psx_bus_read32(&machine.bus, PSX_BIOS_BASE, &word));
    word = 1u;
    assert(psx_bus_read32(&machine.bus, 0x1f801078u, &word));   /* hole in the I/O area: reads as zero */
    assert(word == 0u);
    assert(!psx_bus_read32(&machine.bus, 0x00000101u, &word));

    /* LWC2/SWC2 unmapped accesses become COP0 data-bus exceptions. */
    machine.cop0_status = 0x40000000u; /* CU2 enabled */
    psx_cpu_write_gpr(&machine.cpu, 12u, 0x1f900000u);
    assert(psx_bus_write32(&machine.bus, 0x200u,
                           (0x32u << 26) | (12u << 21))); /* LWC2 D0,0(t4) */
    machine.cpu.pc = 0x200u;
    machine.cpu.next_pc = 0x204u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x200u);
    assert(machine.cop0_badvaddr == 0x1f900000u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_BUS_DATA);

    machine.cop0_status = 0x40000000u;
    machine.cop0_cause = 0u;
    psx_cpu_write_gpr(&machine.cpu, 12u, 0x1f900000u);
    assert(psx_bus_write32(&machine.bus, 0x204u,
                           (0x3au << 26) | (12u << 21))); /* SWC2 D0,0(t4) */
    machine.cpu.pc = 0x204u;
    machine.cpu.next_pc = 0x208u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x204u);
    assert(machine.cop0_badvaddr == 0x1f900000u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_BUS_DATA);

    /* GTE bus faults in a branch delay slot set Cause.BD and branch EPC. */
    machine.cop0_status = 0x40000000u; /* CU2 enabled */
    machine.cop0_cause = 0u;
    psx_cpu_write_gpr(&machine.cpu, 12u, 0x1f900000u);
    assert(psx_bus_write32(&machine.bus, 0x220u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_bus_write32(&machine.bus, 0x224u,
                           (0x32u << 26) | (12u << 21))); /* LWC2 delay slot */
    machine.cpu.pc = 0x220u;
    machine.cpu.next_pc = 0x224u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x220u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert(machine.cop0_badvaddr == 0x1f900000u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_BUS_DATA);

    machine.cop0_status = 0x40000000u;
    machine.cop0_cause = 0u;
    psx_cpu_write_gpr(&machine.cpu, 12u, 0x1f900000u);
    assert(psx_bus_write32(&machine.bus, 0x228u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_bus_write32(&machine.bus, 0x22cu,
                           (0x3au << 26) | (12u << 21))); /* SWC2 delay slot */
    machine.cpu.pc = 0x228u;
    machine.cpu.next_pc = 0x22cu;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x228u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert(machine.cop0_badvaddr == 0x1f900000u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_BUS_DATA);

    /* A not-taken branch still marks its following LWC2 as a delay slot. */
    machine.cop0_status = 0x40000000u;
    machine.cop0_cause = 0u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 7u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 7u);
    psx_cpu_write_gpr(&machine.cpu, 12u, 0x1f900000u);
    assert(psx_bus_write32(&machine.bus, 0x230u,
                           (0x05u << 26) | (8u << 21) | (9u << 16) | 1u)); /* BNE equal: not taken */
    assert(psx_bus_write32(&machine.bus, 0x234u,
                           (0x32u << 26) | (12u << 21))); /* LWC2 delay slot */
    machine.cpu.pc = 0x230u;
    machine.cpu.next_pc = 0x234u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert(machine.cpu.next_pc == 0x238u); /* sequential path, despite delay slot */
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x230u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert(machine.cop0_badvaddr == 0x1f900000u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_BUS_DATA);

    /* Misaligned LWC2 in a branch delay slot reports AdEL with BD/EPC. */
    machine.cop0_status = 0x40000000u;
    machine.cop0_cause = 0u;
    psx_cpu_write_gpr(&machine.cpu, 12u, 0x601u);
    assert(psx_bus_write32(&machine.bus, 0x240u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_bus_write32(&machine.bus, 0x244u,
                           (0x32u << 26) | (12u << 21))); /* LWC2 delay slot */
    machine.cpu.pc = 0x240u;
    machine.cpu.next_pc = 0x244u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x240u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert(machine.cop0_badvaddr == 0x601u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_ADDRESS_LOAD);

    /* Misaligned SWC2 in a branch delay slot reports AdES with BD/EPC. */
    machine.cop0_status = 0x40000000u;
    machine.cop0_cause = 0u;
    psx_cpu_write_gpr(&machine.cpu, 12u, 0x603u);
    assert(psx_bus_write32(&machine.bus, 0x248u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_bus_write32(&machine.bus, 0x24cu,
                           (0x3au << 26) | (12u << 21))); /* SWC2 delay slot */
    machine.cpu.pc = 0x248u;
    machine.cpu.next_pc = 0x24cu;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x248u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert(machine.cop0_badvaddr == 0x603u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_ADDRESS_STORE);

    /* Chopped manual DMA yields to CPU time between one-word windows.
     * The first word moves at start; later windows resume at CPU-window expiry. */
    {
        uint32_t word = 0u;
        psx_dma_reset(&machine.dma);
        psx_gpu_reset(&machine.gpu);
        psx_irq_set_line(&machine.irq, 3u, false);
        /* Keep the arbitration test focused on bus stalls, not a pending
         * interrupt inherited from earlier exception tests. */
        machine.cop0_status = 0u;
        machine.cop0_cause = 0u;
        assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x00000000u));
        assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x04000002u));
        assert(psx_bus_write32(&machine.bus, 0x1000u, 0x0200ff00u));
        assert(psx_bus_write32(&machine.bus, 0x1004u, 0x00000014u));
        assert(psx_bus_write32(&machine.bus, 0x1008u, 0x00010002u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR,
                               machine.dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, 1u << 18u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x20u,
                               0x1000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x24u, 3u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u) | (1u << 8u) |
                               (1u << 20u) | 1u));
        assert(machine.dma.chopping_in_progress);
        assert(machine.dma.channel[2].madr == 0x1004u);
        assert(machine.dma.channel[2].bcr == 2u);
        assert((machine.dma.channel[2].chcr & (1u << 24u)) != 0u);
        /* Scratchpad-resident code can execute while the external bus is
         * owned by DMA; this ADDIU must retire without waiting for the window. */
        assert(psx_bus_write32(&machine.bus, PSX_SCRATCH_BASE,
                               0x24080001u)); /* addiu t0,zero,1 */
        machine.cpu.memory_transaction.active = false;
        machine.cpu.load_delay_pending = false;
        machine.cpu.load_delay_mergeable = false;
        machine.cpu.pc = PSX_SCRATCH_BASE;
        machine.cpu.next_pc = PSX_SCRATCH_BASE + 4u;
        assert(machine.dma.chopping_dma_cycles_remaining == 7u);
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == PSX_SCRATCH_BASE + 4u);
        assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 1u);
        assert(machine.dma.chopping_dma_cycles_remaining == 6u);

        /* Scratchpad data reads also proceed while DMA owns main RAM. */
        assert(psx_bus_write32(&machine.bus, PSX_SCRATCH_BASE + 0x100u,
                               0x12345678u));
        psx_cpu_write_gpr(&machine.cpu, 9u, PSX_SCRATCH_BASE + 0x100u);
        assert(psx_bus_write32(&machine.bus, PSX_SCRATCH_BASE + 4u,
                               (0x23u << 26u) | (9u << 21u) |
                               (8u << 16u))); /* lw t0,0(t1) */
        machine.cpu.next_pc = PSX_SCRATCH_BASE + 8u;
        assert(psx_machine_step(&machine));
        assert(machine.cpu.load_delay_pending);
        assert(machine.cpu.load_delay_value == 0x12345678u);
        assert(machine.dma.chopping_dma_cycles_remaining == 5u);

        /* A scratchpad SW to main RAM retires into the four-entry write
         * queue; main RAM must not change until the DMA releases the bus. */
        psx_cpu_write_gpr(&machine.cpu, 10u, 0x2000u);
        psx_cpu_write_gpr(&machine.cpu, 11u, 0xdeadbeefu);
        assert(psx_bus_write32(&machine.bus, PSX_SCRATCH_BASE + 8u,
                               (0x2bu << 26u) | (10u << 21u) |
                               (11u << 16u))); /* sw t3,0(t2) */
        machine.cpu.next_pc = PSX_SCRATCH_BASE + 12u;
        assert(psx_machine_step(&machine));
        assert(machine.bus.write_queue_count == 1u);
        assert(machine.dma.chopping_dma_cycles_remaining == 4u);
        assert(psx_bus_read32(&machine.bus, 0x2000u, &word));
        assert(word == 0u);

        /* Fill the remaining three queue slots in order. A fifth CPU store
         * must wait rather than overrun the hardware-sized queue. */
        assert(psx_bus_write32(&machine.bus, 0x2004u, 0x11111111u));
        assert(psx_bus_write32(&machine.bus, 0x2008u, 0x22222222u));
        assert(psx_bus_write32(&machine.bus, 0x200cu, 0x33333333u));
        assert(psx_bus_write_queue_full(&machine.bus));
        /* Four stores in one 1 KiB page require a ten-cycle W-buffer flush. */
        assert(psx_bus_write_queue_drain_cycles(&machine.bus) == 10u);
        assert(machine.bus.write_queue_drain_cycles_remaining == 0u);
        psx_cpu_write_gpr(&machine.cpu, 10u, 0x2010u);
        psx_cpu_write_gpr(&machine.cpu, 11u, 0x44444444u);
        assert(psx_bus_write32(&machine.bus, PSX_SCRATCH_BASE + 12u,
                               (0x2bu << 26u) | (10u << 21u) |
                               (11u << 16u)));
        machine.cpu.next_pc = PSX_SCRATCH_BASE + 16u;
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == PSX_SCRATCH_BASE + 12u);
        assert(machine.bus.write_queue_drain_cycles_remaining == 0u);
        assert(machine.bus.write_queue_count == 0u);
        assert(psx_bus_read32(&machine.bus, 0x2000u, &word));
        assert(word == 0xdeadbeefu);
        assert(psx_bus_read32(&machine.bus, 0x2004u, &word));
        assert(word == 0x11111111u);
        assert(psx_bus_read32(&machine.bus, 0x2008u, &word));
        assert(word == 0x22222222u);
        assert(psx_bus_read32(&machine.bus, 0x200cu, &word));
        assert(word == 0x33333333u);
        /* Bus is now in the CPU window; the waiting fifth store can retire. */
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == PSX_SCRATCH_BASE + 16u);
        assert(psx_bus_read32(&machine.bus, 0x2010u, &word));
        assert(word == 0x44444444u);

        /* A CPU read from main RAM must wait for the next DMA burst and
         * observe the queued stores only after their buffer flush. */
        assert(psx_machine_advance_system_cycles(&machine, 1u));
        assert(machine.dma.chopping_dma_cycles_remaining == 7u);
        psx_cpu_write_gpr(&machine.cpu, 10u, 0x2000u);
        assert(psx_bus_write32(&machine.bus, PSX_SCRATCH_BASE + 20u,
                               (0x23u << 26u) | (10u << 21u) |
                               (12u << 16u))); /* lw t4,0(t2) */
        machine.cpu.pc = PSX_SCRATCH_BASE + 20u;
        machine.cpu.next_pc = PSX_SCRATCH_BASE + 24u;
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == PSX_SCRATCH_BASE + 20u);
        assert(machine.dma.chopping_dma_cycles_remaining == 0u);
        assert(machine.dma.chopping_cpu_cycles_remaining == 2u);
        assert(psx_machine_step(&machine));
        assert(machine.cpu.load_delay_pending);
        assert(machine.cpu.load_delay_value == 0xdeadbeefu);

        /* Continue from main RAM. The scratchpad LW costs two CPU cycles,
         * so its completion has already launched the next DMA burst. */
        machine.cpu.memory_transaction.active = false;
        machine.cpu.load_delay_pending = false;
        machine.cpu.load_delay_mergeable = false;
        machine.cpu.delay_slot_pending = false;
        assert(psx_bus_write32(&machine.bus, 0x200u, 0u)); /* NOP */
        assert(psx_bus_write32(&machine.bus, 0x204u, 0u));
        assert(psx_bus_write32(&machine.bus, 0x208u, 0u));
        assert(psx_bus_write32(&machine.bus, 0x20cu, 0u));
        machine.cpu.pc = 0x200u;
        machine.cpu.next_pc = 0x204u;
        assert(machine.dma.channel[2].madr == 0x1008u);
        assert(machine.dma.channel[2].bcr == 1u);
        /* The scratchpad load uses one cycle, leaving one CPU-window
         * cycle for a main-RAM instruction fetch. */
        assert(machine.dma.chopping_dma_cycles_remaining == 0u);
        assert(machine.dma.chopping_cpu_cycles_remaining == 1u);
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == 0x204u);
        /* The NOP consumes the remaining CPU-window cycle and the
         * final one-word DMA burst starts before the next instruction. */
        assert(machine.dma.channel[2].madr == 0x100cu);
        assert(machine.dma.channel[2].bcr == 0u);
        assert(machine.dma.chopping_dma_cycles_remaining == 7u);
        /* The final DMA burst completes before the waiting main-RAM
         * fetch resumes; the CPU then retires two ordinary RAM instructions. */
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == 0x204u);
        assert(!machine.dma.chopping_in_progress);
        assert(machine.dma.chopping_dma_cycles_remaining == 0u);
        assert(machine.dma.chopping_cpu_cycles_remaining == 0u);
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == 0x208u);
        assert(psx_machine_step(&machine));
        assert(machine.cpu.pc == 0x20cu);
        assert(machine.dma.channel[2].madr == 0x100cu);
        assert(machine.dma.channel[2].bcr == 0u);
        assert(machine.dma.channel[2].madr == 0x100cu);
        assert(machine.dma.channel[2].bcr == 0u);
        assert((machine.dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert(psx_bus_read32(&machine.bus, PSX_DMA_DICR_ADDR, &word));
        assert((word & (1u << 26u)) != 0u);
        {
            PsxDmaTransferEvent event = {0};
            assert(psx_dma_last_transfer_event(&machine.dma, &event));
            assert(event.channel == 2u && event.sync_mode == 0u);
            assert(event.completed && event.payload_words == 3u);
        }
    }

    /* OTC channel 6 is discovered and executed by the shared bus
     * arbiter, not only by its standalone DMA helper.
     */
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR,
                           machine.dma.dpcr | (1u << 27u)));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, 0x7fu << 16u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x60u,
                           0x1300u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x64u, 3u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x68u,
                           0x11000002u));
    assert(psx_bus_read32(&machine.bus, 0x1300u, &word));
    assert(word == 0x12fcu);
    assert(psx_bus_read32(&machine.bus, 0x12fcu, &word));
    assert(word == 0x12f8u);
    assert(psx_bus_read32(&machine.bus, 0x12f8u, &word));
    assert(word == 0x00ffffffu);
    assert((machine.dma.channel[6].chcr & (1u << 24u)) == 0u);
    assert(psx_bus_read32(&machine.bus, PSX_DMA_DICR_ADDR, &word));
    assert((word & (1u << 30u)) != 0u);
    {
        PsxDmaTransferEvent event = {0};
        assert(psx_dma_last_transfer_event(&machine.dma, &event));
        assert(event.channel == 6u && event.sync_mode == 0u);
        assert(!event.ram_to_device && event.completed);
        assert(event.payload_words == 3u);
    }


    /* SPU DMA channel 4 moves two 16-bit SPU RAM cells per DMA word.
     * Exercise both directions through the bus arbiter and its IRQ path. */
    assert(psx_bus_write32(&machine.bus, 0x1400u, 0x1234abcdu));
    assert(psx_bus_write32(&machine.bus, 0x1404u, 0x5678def0u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0x0020u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR,
                           machine.dma.dpcr | (1u << 19u)));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x1400u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x44u, 2u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           0x11000001u));
    assert(machine.spu.ram[0x800u] == 0xcdu);
    assert(machine.spu.ram[0x801u] == 0xabu);
    assert(machine.spu.ram[0x802u] == 0x34u);
    assert(machine.spu.ram[0x803u] == 0x12u);
    assert(machine.spu.ram[0x804u] == 0xf0u);
    assert(machine.spu.ram[0x805u] == 0xdeu);
    assert(machine.spu.ram[0x806u] == 0x78u);
    assert(machine.spu.ram[0x807u] == 0x56u);
    assert((machine.dma.channel[4].chcr & (1u << 24u)) == 0u);
    assert((machine.dma.dicr & (1u << 28u)) != 0u);

    /* A channel-4 manual RAM-to-SPU transfer crossing IRQA must pulse
     * source 9 through the bus arbiter, not merely set an SPU-local flag. */
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 9u)));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0100u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET,
                           PSX_SPU_IRQ_ENABLE | 0x0020u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x1400u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x44u, 2u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           0x11000001u));
    assert((psx_irq_read_stat(&machine.irq) & (1u << 9u)) != 0u);
    assert((machine.irq.source_level & (1u << 9u)) == 0u);
    assert((machine.dma.channel[4].chcr & (1u << 24u)) == 0u);
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 9u)));
    assert((psx_irq_read_stat(&machine.irq) & (1u << 9u)) == 0u);
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0u));
    /* Discard the partial FIFO payload from the preceding manual DMA case. */
    {
        uint16_t discarded;
        while (psx_spu_fifo_pop(&machine.spu, &discarded)) { }
    }

    /* Request-mode RAM-to-SPU: servicing a full FIFO block crosses IRQA.
     * The IRQ must be routed even though the DMA yields between FIFO slices. */
    assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                           (uint16_t)~(1u << 9u)));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_IRQ_ADDRESS_OFFSET, 0x0040u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0040u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET,
                           PSX_SPU_IRQ_ENABLE | 0x0020u));
    for (uint32_t i = 0u; i < 32u; ++i)
        assert(psx_bus_write32(&machine.bus, 0x1600u + i * 4u,
                               0x5a000000u + i));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x1600u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x44u,
                           0x00010020u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           0x11000201u));
    assert(psx_spu_fifo_count(&machine.spu) == PSX_SPU_FIFO_CAPACITY);
    {
        uint16_t status;
        size_t serviced = 0u;
        /* The SPU consumes the full DMA FIFO block independently of DMA.
         * Its IRQA hit is then observed by the next bus register access. */
        assert(psx_spu_fifo_service_block(&machine.spu, &serviced));
        assert(serviced == PSX_SPU_FIFO_BLOCK_WORDS);
        assert(psx_bus_read16(&machine.bus, PSX_SPU_BASE_ADDR +
                              PSX_SPU_STATUS_OFFSET, &status));
        assert((psx_irq_read_stat(&machine.irq) & (1u << 9u)) != 0u);
        assert((machine.irq.source_level & (1u << 9u)) == 0u);
        assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 9u)));
        assert((psx_irq_read_stat(&machine.irq) & (1u << 9u)) == 0u);
    }
    assert(psx_bus_advance_dma_cycles(
        &machine.bus, PSX_DMA_SPU_REQUEST_RETRY_CYCLES));
    /* The 32-word request transfer spans two 16-word FIFO slices. The
     * second slice must also be consumed before the DMA can be considered
     * fully drained by the SPU. */
    assert(psx_spu_fifo_count(&machine.spu) == PSX_SPU_FIFO_CAPACITY);
    {
        size_t second_serviced = 0u;
        assert(psx_spu_fifo_service_block(&machine.spu, &second_serviced));
        assert(second_serviced == PSX_SPU_FIFO_CAPACITY);
    }
    assert((machine.dma.channel[4].chcr & (1u << 24u)) == 0u);
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0u));

    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
    assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                           PSX_SPU_CONTROL_OFFSET, 0x0030u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                           0x1500u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x44u, 2u));
    assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                           0x11000000u));
    assert(psx_bus_read32(&machine.bus, 0x1500u, &word));
    assert(word == 0x1234abcdu);
    assert(psx_bus_read32(&machine.bus, 0x1504u, &word));
    assert(word == 0x5678def0u);
    assert((machine.dma.channel[4].chcr & (1u << 24u)) == 0u);
    assert((machine.dma.dicr & (1u << 28u)) != 0u);
    {
        PsxDmaTransferEvent event = {0};
        assert(psx_dma_last_transfer_event(&machine.dma, &event));
        assert(event.channel == 4u && event.sync_mode == 0u);
        assert(!event.ram_to_device && event.completed);
        assert(event.payload_words == 2u);
    }

    /* Request-mode SPU DMA is now dispatched by the shared bus arbiter.
     * A 32-word block fills one 16-word FIFO slice, yields, then resumes
     * after the next bus transaction services the full FIFO. */
    {
        uint32_t value;
        size_t serviced = 0u;
        for (uint32_t i = 0u; i < 32u; ++i)
            assert(psx_bus_write32(&machine.bus, 0x1800u + i * 4u,
                                   0xa5000000u + i));
        assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0100u));
        assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0020u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                               0x1800u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x44u,
                               0x00010020u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000201u));
        assert(machine.dma.channel[4].madr == 0x1840u);
        assert(machine.dma.spu_request_block_words_remaining == 16u);
        assert(psx_spu_fifo_count(&machine.spu) == PSX_SPU_FIFO_CAPACITY);
        /* The SPU buffer re-request delay is clocked: it must remain
         * paused for 999 cycles, then resume at the 1000-cycle boundary. */
        assert(machine.dma.spu_request_delay_cycles_remaining ==
               PSX_DMA_SPU_REQUEST_RETRY_CYCLES);
        assert(psx_bus_advance_dma_cycles(
            &machine.bus, PSX_DMA_SPU_REQUEST_RETRY_CYCLES - 1u));
        assert(machine.dma.channel[4].madr == 0x1840u);
        assert(machine.dma.spu_request_delay_cycles_remaining == 1u);
        assert(psx_bus_advance_dma_cycles(&machine.bus, 1u));
        assert(psx_bus_read32(&machine.bus, 0x1800u, &value));
        assert(value == 0xa5000000u);
        assert(machine.dma.channel[4].madr == 0x1880u);
        assert(machine.dma.spu_request_block_words_remaining == 0u);
        assert((machine.dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((machine.dma.dicr & (1u << 28u)) != 0u);
        /* DMA completion means the last block reached the SPU FIFO; the
         * SPU consumes that final buffer into its RAM on its own service. */
        assert(psx_spu_fifo_service_block(&machine.spu, &serviced));
        assert(serviced == PSX_SPU_FIFO_CAPACITY);
        assert(machine.spu.ram[0x800u] == 0x00u);
        assert(machine.spu.ram[0x801u] == 0x00u);
        assert(machine.spu.ram[0x802u] == 0x00u);
        assert(machine.spu.ram[0x803u] == 0xa5u);
        assert(machine.spu.ram[0x87cu] == 0x1fu);
        assert(machine.spu.ram[0x87du] == 0x00u);
        assert(machine.spu.ram[0x87eu] == 0x00u);
        assert(machine.spu.ram[0x87fu] == 0xa5u);
    }

    /* Request-mode SPU-to-RAM: two full FIFO blocks are read from SPU RAM.
     * The channel must pause for the re-request delay between the blocks. */
    {
        uint32_t value;
        for (uint32_t i = 0u; i < 2u * PSX_SPU_FIFO_CAPACITY; ++i) {
            const uint16_t sample = (uint16_t)(0x4100u + i);
            machine.spu.ram[0x1000u + i * 2u] = (uint8_t)sample;
            machine.spu.ram[0x1001u + i * 2u] = (uint8_t)(sample >> 8u);
        }
        assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_TRANSFER_ADDR_OFFSET, 0x0200u));
        assert(psx_bus_write16(&machine.bus, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x0030u));
        /* Clear the earlier channel-4 completion latch before this transfer. */
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR, (1u << 28u) | (0x7fu << 16u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x40u,
                               0x1900u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x44u,
                               0x00020010u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x48u,
                               0x11000200u));
        for (uint32_t i = 0u; i < 16u; ++i) {
            assert(psx_bus_read32(&machine.bus, 0x1900u + i * 4u, &value));
            assert(value == (((uint32_t)(0x4101u + i * 2u) << 16u) |
                             (uint32_t)(0x4100u + i * 2u)));
        }
        assert(machine.dma.channel[4].madr == 0x1940u);
        assert(machine.dma.channel[4].bcr == 0x00010010u);
        assert(machine.dma.spu_request_delay_cycles_remaining ==
               PSX_DMA_SPU_REQUEST_RETRY_CYCLES);
        assert((machine.dma.channel[4].chcr & (1u << 24u)) != 0u);
        assert((machine.dma.dicr & (1u << 28u)) == 0u);
        assert(psx_bus_advance_dma_cycles(
            &machine.bus, PSX_DMA_SPU_REQUEST_RETRY_CYCLES - 1u));
        assert(machine.dma.channel[4].madr == 0x1940u);
        assert(machine.dma.spu_request_delay_cycles_remaining == 1u);
        assert(psx_bus_advance_dma_cycles(&machine.bus, 1u));
        for (uint32_t i = 16u; i < 32u; ++i) {
            assert(psx_bus_read32(&machine.bus, 0x1900u + i * 4u, &value));
            assert(value == (((uint32_t)(0x4101u + i * 2u) << 16u) |
                             (uint32_t)(0x4100u + i * 2u)));
        }
        assert(machine.dma.channel[4].madr == 0x1980u);
        assert(machine.dma.channel[4].bcr == 0x0010u);
        assert((machine.dma.channel[4].chcr & (1u << 24u)) == 0u);
        assert((machine.dma.dicr & (1u << 28u)) != 0u);
        assert(psx_spu_fifo_count(&machine.spu) == 0u);
        {
            PsxDmaTransferEvent event = {0};
            assert(psx_dma_last_transfer_event(&machine.dma, &event));
            assert(event.channel == 4u && event.sync_mode == 1u);
            assert(!event.ram_to_device && event.completed);
            assert(event.payload_words == 16u); /* final FIFO slice */
        }
    }

    /* A chopped RAM-to-GP0 burst larger than the hardware FIFO must
     * pause mid-window, resume at the first unaccepted source word, and
     * start its DMA timing only after the complete burst is staged. */
    {
        static uint8_t chop_ram[PSX_RAM_SIZE];
        static uint8_t chop_bios[PSX_BIOS_SIZE];
        static uint16_t chop_vram[
            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
        PsxMachine chop_machine;
        size_t serviced = 0u;
        assert(psx_machine_init(
            &chop_machine, chop_ram, sizeof(chop_ram),
            chop_bios, sizeof(chop_bios), chop_vram,
            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
        chop_machine.dma.dicr = 0x7fu << 16u;
        assert(psx_bus_write32(&chop_machine.bus, 0x1f801814u,
                               0x04000002u));
        for (uint32_t i = 0u; i < 20u; ++i)
            assert(psx_bus_write32(&chop_machine.bus, 0x1000u + i * 4u,
                                   0xe6000000u));
        assert(psx_bus_write32(&chop_machine.bus, PSX_DMA_DPCR_ADDR,
                               chop_machine.dma.dpcr | (1u << 11u)));
        assert(psx_bus_write32(&chop_machine.bus, PSX_DMA_BASE_ADDR + 0x20u,
                               0x1000u));
        assert(psx_bus_write32(&chop_machine.bus, PSX_DMA_BASE_ADDR + 0x24u,
                               20u));
        assert(psx_bus_write32(&chop_machine.bus, PSX_DMA_BASE_ADDR + 0x28u,
                               (1u << 24u) | (1u << 28u) | (1u << 8u) |
                               (5u << 16u) | 1u));
        assert(chop_machine.dma.chopping_in_progress);
        assert(chop_machine.dma.chopping_window_words_total == 20u);
        assert(chop_machine.dma.chopping_window_words_remaining == 4u);
        assert(chop_machine.dma.chopping_dma_cycles_remaining == 0u);
        assert(chop_machine.dma.gpu_manual_fifo_waiting);
        assert(psx_gpu_gp0_pending(&chop_machine.gpu) == 16u);
        assert(chop_machine.dma.manual_words_transferred == 16u);
        assert(chop_machine.dma.channel[2].madr == 0x1040u);
        assert(chop_machine.dma.channel[2].bcr == 4u);

        assert(psx_gpu_gp0_service(&chop_machine.gpu, 16u, &serviced));
        assert(serviced == 16u);
        assert(psx_bus_advance_dma_cycles(&chop_machine.bus, 1u));
        assert(chop_machine.dma.chopping_window_words_remaining == 0u);
        assert(chop_machine.dma.chopping_dma_cycles_remaining == 25u);
        assert(!chop_machine.dma.gpu_manual_fifo_waiting);
        assert(chop_machine.dma.manual_words_transferred == 20u);
        assert(chop_machine.dma.channel[2].madr == 0x1050u);
        assert(chop_machine.dma.channel[2].bcr == 0u);
        assert((chop_machine.dma.channel[2].chcr & (1u << 24u)) != 0u);

        assert(psx_bus_advance_dma_cycles(&chop_machine.bus, 25u));
        assert(!chop_machine.dma.chopping_in_progress);
        assert(chop_machine.dma.chopping_dma_cycles_remaining == 0u);
        assert((chop_machine.dma.channel[2].chcr & (1u << 24u)) == 0u);
        assert((chop_machine.dma.dicr & (1u << 26u)) != 0u);
        assert(psx_gpu_gp0_pending(&chop_machine.gpu) == 4u);
    }

    free(gpu_vram);
    free(bios);
    free(ram);
    puts("DreamPSX machine-bus integration tests: OK");
    return 0;
}

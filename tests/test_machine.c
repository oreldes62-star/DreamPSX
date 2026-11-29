#include "dreampsx/machine.h"
#include "dreampsx/cop0_irq.h"
#include "dreampsx/dreamcast_audio_stream.h"
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>

int main(void)
{
    PsxMachine machine;
    uint8_t *ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *gpu_vram = (uint16_t *)calloc(PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    assert(ram && bios && gpu_vram);
    assert(psx_machine_init(&machine, ram, PSX_RAM_SIZE, bios, PSX_BIOS_SIZE,
                            gpu_vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    /* CD-ROM sectors become visible only at their master-clock deadline.
     * The same machine scheduler must honor normal and double-speed periods
     * and raise the CD-ROM interrupt when a new sector is loaded.
     */
    {
        static uint8_t disc_image[3u * PSX_CDROM_SECTOR_SIZE];
        memset(disc_image, 0x5au, sizeof(disc_image));
        psx_machine_reset(&machine);
        assert(psx_cdrom_mount_iso(&machine.cdrom, disc_image,
                                   sizeof(disc_image)));
        machine.cdrom.location[0] = 0x00u;
        machine.cdrom.location[1] = 0x02u;
        machine.cdrom.location[2] = 0x00u;
        machine.cdrom.read_active = true;
        machine.cdrom_sector_cycle_phase = 0u;
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES - 1u));
        assert(machine.cdrom.data_count == 0u);
        assert(machine.cdrom.location[2] == 0x00u);
        assert(machine.cdrom_sector_cycle_phase ==
               PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES - 1u);
        assert(psx_machine_advance_system_cycles(&machine, 1u));
        assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(machine.cdrom.location[2] == 0x01u);
        assert(psx_cdrom_irq_output(&machine.cdrom));
        assert((psx_irq_read_stat(&machine.irq) & (1u << 2)) != 0u);

        /* Once the current sector is consumed, double speed uses half the
         * normal sector period without carrying the previous interval.
         */
        machine.cdrom.data_index = 0u;
        machine.cdrom.data_count = 0u;
        machine.cdrom.mode = 0x80u;
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_DOUBLE_SPEED_SECTOR_CYCLES - 1u));
        assert(machine.cdrom.data_count == 0u);
        assert(machine.cdrom.location[2] == 0x01u);
        assert(psx_machine_advance_system_cycles(&machine, 1u));
        assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(machine.cdrom.location[2] == 0x02u);
    }

    /* A DMA3 request armed before the first sector must remain queued,
     * then resume automatically when the machine scheduler delivers data.
     * Two consecutive sectors are copied and completion raises IRQ3.
     */
    {
        static uint8_t disc_image[3u * PSX_CDROM_SECTOR_SIZE];
        uint32_t first_word = 0u, last_word = 0u;
        memset(disc_image, 0x00, sizeof(disc_image));
        for (size_t i = PSX_CDROM_SECTOR_SIZE;
             i < sizeof(disc_image); ++i)
            disc_image[i] = (uint8_t)(i * 13u + 7u);

        psx_machine_reset(&machine);
        assert(psx_cdrom_mount_iso(&machine.cdrom, disc_image,
                                   sizeof(disc_image)));
        machine.cdrom.location[0] = 0x00u;
        machine.cdrom.location[1] = 0x02u;
        machine.cdrom.location[2] = 0x00u;
        machine.cdrom.read_active = true;
        machine.cdrom.request |= 0x80u; /* enable DMA data requests */
        machine.cdrom_sector_cycle_phase = 0u;

        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR, 0x00008000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 19u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00001000u)); /* DMA3 MADR */
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               1024u)); /* two sectors = 4096 bytes */
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               0x11000000u)); /* start + manual trigger */
        assert((psx_dma_queued_mask(&machine.dma) & (1u << 3u)) != 0u);
        assert(machine.dma.cdrom_words_transferred == 0u);
        assert(machine.cdrom.data_count == 0u);

        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(machine.cdrom.data_count == 0u); /* first sector DMA'd */
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 512u);
        assert(machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((psx_dma_queued_mask(&machine.dma) & (1u << 3u)) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);

        /* The unfinished DMA3 request sleeps between sectors, then resumes
         * at the next RAM address without restarting its block count.
         */
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(machine.cdrom.data_count == 0u); /* second sector DMA'd */
        assert(machine.dma.cdrom_words_transferred == 1024u);
        assert(machine.dma.cdrom_words_remaining == 0u);
        assert(!machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((psx_dma_queued_mask(&machine.dma) & (1u << 3u)) == 0u);
        assert(psx_memory_read32(&machine.memory, 0x1000u, &first_word));
        assert(psx_memory_read32(&machine.memory, 0x1ffcu, &last_word));
        assert(first_word == ((uint32_t)disc_image[PSX_CDROM_SECTOR_SIZE] |
               ((uint32_t)disc_image[PSX_CDROM_SECTOR_SIZE + 1u] << 8u) |
               ((uint32_t)disc_image[PSX_CDROM_SECTOR_SIZE + 2u] << 16u) |
               ((uint32_t)disc_image[PSX_CDROM_SECTOR_SIZE + 3u] << 24u)));
        {
            const size_t last = 3u * PSX_CDROM_SECTOR_SIZE - 4u;
            const uint32_t expected_last =
                (uint32_t)disc_image[last] |
                ((uint32_t)disc_image[last + 1u] << 8u) |
                ((uint32_t)disc_image[last + 2u] << 16u) |
                ((uint32_t)disc_image[last + 3u] << 24u);
            assert(last_word == expected_last);
        }
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) != 0u);
    }

    /* A single large master-clock batch can span several sector
     * deadlines. If DMA3 drains each FIFO immediately, the scheduler must
     * deliver every elapsed sector rather than dropping the excess phase.
     */
    {
        static uint8_t disc_image[4u * PSX_CDROM_SECTOR_SIZE];
        uint32_t first_word = 0u, last_word = 0u;
        memset(disc_image, 0, sizeof(disc_image));
        for (size_t i = 0u; i < sizeof(disc_image); ++i)
            disc_image[i] = (uint8_t)(i * 37u + 19u);

        psx_machine_reset(&machine);
        assert(psx_cdrom_mount_iso(&machine.cdrom, disc_image,
                                   sizeof(disc_image)));
        /* 01:74 advances to LBA 0 on the first sector deadline. */
        machine.cdrom.location[0] = 0x00u;
        machine.cdrom.location[1] = 0x01u;
        machine.cdrom.location[2] = 0x74u;
        machine.cdrom.read_active = true;
        machine.cdrom.request |= 0x80u;
        machine.cdrom_sector_cycle_phase = 0u;

        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR, 0x00008000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 19u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00006000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               1536u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               0x11000000u));

        assert(psx_machine_advance_system_cycles(
            &machine, 3u * PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(machine.dma.cdrom_words_transferred == 1536u);
        assert(machine.dma.cdrom_words_remaining == 0u);
        assert(!machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert(machine.cdrom.data_count == 0u);
        assert(machine.cdrom.location[0] == 0x00u);
        assert(machine.cdrom.location[1] == 0x02u);
        assert(machine.cdrom.location[2] == 0x02u);
        assert(machine.cdrom_sector_cycle_phase == 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) != 0u);

        assert(psx_memory_read32(&machine.memory, 0x6000u, &first_word));
        assert(psx_memory_read32(&machine.memory, 0x77fcu, &last_word));
        {
            const size_t last = 3u * PSX_CDROM_SECTOR_SIZE - 4u;
            const uint32_t expected_first =
                (uint32_t)disc_image[0] |
                ((uint32_t)disc_image[1] << 8u) |
                ((uint32_t)disc_image[2] << 16u) |
                ((uint32_t)disc_image[3] << 24u);
            const uint32_t expected_last =
                (uint32_t)disc_image[last] |
                ((uint32_t)disc_image[last + 1u] << 8u) |
                ((uint32_t)disc_image[last + 2u] << 16u) |
                ((uint32_t)disc_image[last + 3u] << 24u);
            assert(first_word == expected_first);
            assert(last_word == expected_last);
        }
    }

    /* A CPU can consume part of a sector before DMA3 is armed. DMA must
     * start at the current FIFO byte, leave a sub-word tail untouched, and
     * continue from the next sector without replaying or skipping DMA words.
     */
    {
        static uint8_t two_sectors[2u * PSX_CDROM_SECTOR_SIZE];
        uint32_t first_dma_word = 0u, last_dma_word = 0u;
        uint8_t tail_byte = 0u;
        memset(two_sectors, 0, sizeof(two_sectors));
        for (size_t i = 0u; i < sizeof(two_sectors); ++i)
            two_sectors[i] = (uint8_t)(i * 29u + 11u);

        psx_machine_reset(&machine);
        assert(psx_cdrom_mount_iso(&machine.cdrom, two_sectors,
                                   sizeof(two_sectors)));
        /* 01:74 advances to LBA 0 (absolute 02:00). */
        machine.cdrom.location[0] = 0x00u;
        machine.cdrom.location[1] = 0x01u;
        machine.cdrom.location[2] = 0x74u;
        machine.cdrom.read_active = true;
        machine.cdrom.request |= 0x80u;
        assert(psx_cdrom_advance_sector(&machine.cdrom));
        assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);

        /* The CPU consumes bytes 0..2; DMA starts at byte offset 3. */
        for (unsigned i = 0u; i < 3u; ++i) {
            uint8_t value = 0u;
            assert(psx_cdrom_read8(&machine.cdrom,
                                   PSX_CDROM_BASE_ADDR + 2u, &value));
            assert(value == two_sectors[i]);
        }

        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR, 0x00008000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00003000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               512u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               0x11000000u));

        /* 2045 bytes remain: DMA transfers 511 complete words and preserves
         * the final byte rather than reading beyond the FIFO.
         */
        assert(machine.dma.cdrom_words_transferred == 511u);
        assert(machine.dma.cdrom_words_remaining == 1u);
        assert(machine.cdrom.data_count == 1u);
        assert(machine.cdrom.data_index == PSX_CDROM_SECTOR_SIZE - 1u);
        assert(psx_memory_read32(&machine.memory, 0x3000u, &first_dma_word));
        {
            const uint32_t expected =
                (uint32_t)two_sectors[3u] |
                ((uint32_t)two_sectors[4u] << 8u) |
                ((uint32_t)two_sectors[5u] << 16u) |
                ((uint32_t)two_sectors[6u] << 24u);
            assert(first_dma_word == expected);
        }
        assert(psx_memory_read32(&machine.memory, 0x37f8u, &last_dma_word));
        {
            const size_t last = PSX_CDROM_SECTOR_SIZE - 5u;
            const uint32_t expected =
                (uint32_t)two_sectors[last] |
                ((uint32_t)two_sectors[last + 1u] << 8u) |
                ((uint32_t)two_sectors[last + 2u] << 16u) |
                ((uint32_t)two_sectors[last + 3u] << 24u);
            assert(last_dma_word == expected);
        }

        /* CPU drains the one-byte tail. On the next sector deadline DMA3
         * resumes at MADR+511*4 and consumes exactly one word from LBA 1.
         */
        assert(psx_cdrom_read8(&machine.cdrom,
                               PSX_CDROM_BASE_ADDR + 2u, &tail_byte));
        assert(tail_byte == two_sectors[PSX_CDROM_SECTOR_SIZE - 1u]);
        assert(machine.cdrom.data_count == 0u);
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 0u);
        assert(machine.cdrom.data_count == 0u);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert(psx_memory_read32(&machine.memory, 0x37fcu, &last_dma_word));
        {
            const size_t start = PSX_CDROM_SECTOR_SIZE;
            const uint32_t expected =
                (uint32_t)two_sectors[start] |
                ((uint32_t)two_sectors[start + 1u] << 8u) |
                ((uint32_t)two_sectors[start + 2u] << 16u) |
                ((uint32_t)two_sectors[start + 3u] << 24u);
            assert(last_dma_word == expected);
        }
    }

    /* A paused ReadN stream keeps the unfinished DMA3 request alive.
     * ReadN then fetches the next sector and re-triggers DMA without resetting
     * its word count or RAM destination.
     */
    {
        static uint8_t two_sectors[2u * PSX_CDROM_SECTOR_SIZE];
        uint32_t first_word = 0u, resumed_word = 0u;
        memset(two_sectors, 0, sizeof(two_sectors));
        for (size_t i = 0u; i < sizeof(two_sectors); ++i)
            two_sectors[i] = (uint8_t)(i * 17u + 3u);

        psx_machine_reset(&machine);
        assert(psx_cdrom_mount_iso(&machine.cdrom, two_sectors,
                                   sizeof(two_sectors)));
        /* The sector scheduler increments MSF before loading: 01:74
         * therefore selects the first sector at absolute 02:00.
         */
        machine.cdrom.location[0] = 0x00u;
        machine.cdrom.location[1] = 0x01u;
        machine.cdrom.location[2] = 0x74u;
        machine.cdrom.read_active = true;
        machine.cdrom.request |= 0x80u;
        machine.cdrom_sector_cycle_phase = 0u;

        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR, 0x00008000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 19u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00004000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               1024u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               0x11000000u));
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 512u);
        assert(machine.cdrom.data_count == 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);

        /* Pause: INT3 acknowledges the command; INT2 marks its completion.
         * No further sector may be delivered while the drive is paused.
         */
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
        assert((machine.cdrom.interrupt_flags & (1u << 2u)) != 0u);
        assert(machine.cdrom.pending_command == 0x09u);
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_PAUSE_NORMAL_CYCLES));
        assert(!machine.cdrom.read_active);
        assert((machine.cdrom.drive_status & 0x02u) != 0u);
        assert((machine.cdrom.interrupt_flags & (1u << 1u)) != 0u);
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 512u);
        assert(machine.dma.cdrom_request_active);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);

        /* Resume with ReadN. The paused FIFO is empty, so the drive advances
         * once to LBA 1; the bus retries DMA3 as soon as the sector is loaded.
         */
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(machine.cdrom.read_active);
        assert(machine.cdrom.location[2] == 0x01u);
        assert(machine.cdrom.data_count == 0u);
        assert(machine.dma.cdrom_words_transferred == 1024u);
        assert(machine.dma.cdrom_words_remaining == 0u);
        assert(!machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) != 0u);
        {
            uint32_t dicr = 0u;
            /* DMA3 completion sets DICR flag 27 and raises its master IRQ. */
            assert(psx_bus_read32(&machine.bus, PSX_DMA_DICR_ADDR, &dicr));
            assert((dicr & (1u << 27u)) != 0u);
            assert((dicr & (1u << 31u)) != 0u);
            /* Acknowledge the DMA controller first: I_STAT remains latched. */
            assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
                                   (1u << 23u) | (1u << 19u) | (1u << 27u)));
            assert(!psx_dma_irq_output(&machine.dma));
            assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) != 0u);
            /* Then acknowledge IRQ3 at the interrupt controller (W0C). */
            assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                                   (uint16_t)~(1u << 3u)));
            assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);
        }
        assert(psx_memory_read32(&machine.memory, 0x4000u, &first_word));
        assert(psx_memory_read32(&machine.memory, 0x47fcu, &resumed_word));
        {
            const uint32_t expected_first =
                (uint32_t)two_sectors[0] |
                ((uint32_t)two_sectors[1] << 8u) |
                ((uint32_t)two_sectors[2] << 16u) |
                ((uint32_t)two_sectors[3] << 24u);
            const size_t second = PSX_CDROM_SECTOR_SIZE;
            const uint32_t expected_resumed =
                (uint32_t)two_sectors[second] |
                ((uint32_t)two_sectors[second + 1u] << 8u) |
                ((uint32_t)two_sectors[second + 2u] << 16u) |
                ((uint32_t)two_sectors[second + 3u] << 24u);
            assert(first_word == expected_first);
            assert(resumed_word == expected_resumed);
        }
    }

    /* If the disc ends while ReadN is resumed after Pause, CD-ROM must
     * raise INT5 while DMA3 remains pending; it must not fake DMA completion.
     */
    {
        static uint8_t one_sector[PSX_CDROM_SECTOR_SIZE];
        psx_machine_reset(&machine);
        memset(one_sector, 0x6bu, sizeof(one_sector));
        assert(psx_cdrom_mount_iso(&machine.cdrom, one_sector,
                                   sizeof(one_sector)));
        machine.cdrom.location[0] = 0x00u;
        machine.cdrom.location[1] = 0x01u;
        machine.cdrom.location[2] = 0x74u;
        machine.cdrom.read_active = true;
        machine.cdrom.request |= 0x80u;
        machine.cdrom_sector_cycle_phase = 0u;

        /* Enable only CD-ROM INT5 so the error must reach IRQ source 2. */
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x10u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));

        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR, 0x00008000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 19u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00005000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               1024u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               0x11000000u));
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 512u);
        assert(machine.dma.cdrom_request_active);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);

        /* Pause the stream and wait for its asynchronous completion. */
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x09u));
        assert((machine.cdrom.interrupt_flags & (1u << 2u)) != 0u);
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_PAUSE_NORMAL_CYCLES));
        assert(!machine.cdrom.read_active);
        assert((machine.cdrom.interrupt_flags & (1u << 1u)) != 0u);

        /* Resume attempts LBA 1, which is outside this one-sector image. */
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(!machine.cdrom.read_active);
        assert((machine.cdrom.drive_status & 0x01u) != 0u);
        assert((machine.cdrom.interrupt_flags & (1u << 4u)) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 2u)) != 0u);
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 512u);
        assert(machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);

        /* Acknowledge INT5 through the CD-ROM W1C register; IRQ2 must drop. */
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x10u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
        assert((machine.cdrom.interrupt_flags & (1u << 4u)) == 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 2u)) == 0u);

        /* Recover the drive by selecting the valid first sector again.
         * Setloc completes with INT3; acknowledge it before ReadN. The
         * still-pending DMA3 request must then consume this sector and finish.
         */
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert((machine.cdrom.interrupt_flags & (1u << 2u)) != 0u);
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 3u, 0x04u));
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR, 0u));
        assert((machine.cdrom.interrupt_flags & (1u << 2u)) == 0u);
        assert(psx_bus_write8(&machine.bus, PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(machine.cdrom.read_active);
        assert(machine.cdrom.data_count == 0u);
        assert(machine.dma.cdrom_words_transferred == 1024u);
        assert(machine.dma.cdrom_words_remaining == 0u);
        assert(!machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) != 0u);
        {
            uint32_t recovered_word = 0u;
            const uint32_t expected =
                (uint32_t)one_sector[0] |
                ((uint32_t)one_sector[1] << 8u) |
                ((uint32_t)one_sector[2] << 16u) |
                ((uint32_t)one_sector[3] << 24u);
            assert(psx_memory_read32(&machine.memory, 0x5800u,
                                     &recovered_word));
            assert(recovered_word == expected);
        }
    }

    /* End-of-image after a partial DMA3 transfer must report the CD error
     * without fabricating DMA completion or discarding the remaining count.
     */
    {
        static uint8_t one_sector[PSX_CDROM_SECTOR_SIZE];
        psx_machine_reset(&machine);
        memset(one_sector, 0x5au, sizeof(one_sector));
        assert(psx_cdrom_mount_iso(&machine.cdrom, one_sector,
                                   sizeof(one_sector)));
        machine.cdrom.location[0] = 0x00u;
        machine.cdrom.location[1] = 0x02u;
        machine.cdrom.location[2] = 0x00u;
        machine.cdrom.read_active = true;
        machine.cdrom.request |= 0x80u;
        machine.cdrom_sector_cycle_phase = 0u;

        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR, 0x00008000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
                               (1u << 23u) | (1u << 19u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00002000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               1024u)); /* request two sectors */
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               0x11000000u));
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 512u);
        assert(machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);

        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
        assert(!machine.cdrom.read_active);
        assert(machine.cdrom.data_count == 0u);
        assert(machine.dma.cdrom_words_transferred == 512u);
        assert(machine.dma.cdrom_words_remaining == 512u);
        assert(machine.dma.cdrom_request_active);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) == 0u);
        assert((machine.cdrom.interrupt_flags & (1u << 4u)) != 0u);

        /* Software cancellation must retire the stalled DMA request. */
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u, 0u));
        assert(!machine.dma.cdrom_request_active);
        assert(machine.dma.cdrom_words_remaining == 0u);
        assert((psx_dma_queued_mask(&machine.dma) & (1u << 3u)) == 0u);
    }

    /* Timer 0 receives a rational GPU video clock, then the selected
     * horizontal-resolution divider. Both fractional phases survive batching.
     */
    {
        const uint32_t chunks[] = {3u, 7u, 1u, 14u};
        uint16_t counter = 0u;

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u,
            (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
        assert(psx_machine_advance_system_cycles(&machine, 25u));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &counter));
        assert(counter == 3u);
        assert(machine.timer0_dot_phase == 9u);
        assert(machine.gpu_video_clock_phase == 285949u);

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u,
            (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
            assert(psx_machine_advance_system_cycles(&machine, chunks[i]));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &counter));
        assert(counter == 3u);
        assert(machine.timer0_dot_phase == 9u);
        assert(machine.gpu_video_clock_phase == 285949u);

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u,
            (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
        assert(psx_machine_advance_system_cycles(&machine, 9u));
        assert(machine.timer0_dot_phase == 4u);
        assert(psx_gpu_gp1_write(&machine.gpu, 0x08000001u)); /* 320 / 8 */
        assert(psx_machine_advance_system_cycles(&machine, 8u));
        assert(machine.timer0_dot_phase == 4u);
        assert(machine.gpu_video_clock_phase == 429269u);
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &counter));
        assert(counter == 2u); /* one dot tick before the mode switch, one after */

        /* All five supported horizontal modes feed their own dot divisor. */
        {
            static const unsigned modes[] = {0u, 1u, 2u, 3u, 0x40u};
            static const unsigned divisors[] = {10u, 8u, 5u, 4u, 7u};
            for (size_t i = 0u; i < sizeof(modes) / sizeof(modes[0]); ++i) {
                psx_machine_reset(&machine);
                assert(psx_gpu_gp1_write(&machine.gpu,
                    0x08000000u | modes[i]));
                assert(psx_timers_write16(&machine.timers,
                    PSX_TIMER_BASE_ADDR + 4u,
                    (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
                assert(psx_machine_advance_system_cycles(
                    &machine, divisors[i] * 4u - 1u));
                assert(psx_timers_read16(&machine.timers,
                    PSX_TIMER_BASE_ADDR, &counter));
                {
                    const uint64_t accumulated =
                        (uint64_t)(divisors[i] * 4u - 1u) * 715909u;
                    const uint32_t video_ticks =
                        (uint32_t)(accumulated / 451584u);
                    assert(counter == video_ticks / divisors[i]);
                    assert(machine.timer0_dot_phase ==
                           video_ticks % divisors[i]);
                    assert(machine.gpu_video_clock_phase ==
                           accumulated % 451584u);
                }
            }
        }
    }

    /* Long-run Timer 0 dot-clock phase must remain exact in both
     * emulated video-clock modes, independent of CPU-cycle batching.
     */
    {
        static const unsigned output_modes[] = {8u, 0u}; /* deliberately cross-region */
        const uint32_t total_cycles = 1000003u;
        for (size_t i = 0u; i < sizeof(output_modes) / sizeof(output_modes[0]); ++i) {
            uint16_t bulk_counter = 0u;
            uint32_t bulk_dot_phase = 0u;
            uint32_t bulk_video_phase = 0u;

            const PsxVideoClockRegion region =
                i == 0u ? PSX_VIDEO_CLOCK_NTSC : PSX_VIDEO_CLOCK_PAL;
            const uint32_t numerator =
                region == PSX_VIDEO_CLOCK_PAL ? 709379u : 715909u;
            const uint64_t expected_video =
                (uint64_t)total_cycles * numerator;
            const uint32_t expected_video_ticks =
                (uint32_t)(expected_video / 451584u);
            const uint32_t expected_video_phase =
                (uint32_t)(expected_video % 451584u);

            psx_machine_reset(&machine);
            assert(psx_gpu_gp1_write(&machine.gpu,
                0x08000000u | output_modes[i]));
            assert(psx_machine_set_video_clock_region(&machine, region));
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + 4u,
                (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
            assert(psx_machine_advance_system_cycles(&machine, total_cycles));
            assert(psx_timers_read16(&machine.timers,
                PSX_TIMER_BASE_ADDR, &bulk_counter));
            bulk_dot_phase = machine.timer0_dot_phase;
            bulk_video_phase = machine.gpu_video_clock_phase;
            assert(bulk_video_phase == expected_video_phase);
            assert(bulk_dot_phase == expected_video_ticks % 10u);
            assert(bulk_counter == (uint16_t)(expected_video_ticks / 10u));

            psx_machine_reset(&machine);
            assert(machine.gpu_video_clock_region == region);
            assert(psx_gpu_gp1_write(&machine.gpu,
                0x08000000u | output_modes[i]));
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + 4u,
                (uint16_t)(1u << PSX_TIMER_MODE_CLOCK_SHIFT)));
            for (uint32_t elapsed = 0u; elapsed < total_cycles;) {
                const uint32_t step =
                    (total_cycles - elapsed > 9973u) ?
                    9973u : total_cycles - elapsed;
                assert(psx_machine_advance_system_cycles(&machine, step));
                elapsed += step;
            }
            {
                uint16_t chunk_counter = 0u;
                assert(psx_timers_read16(&machine.timers,
                    PSX_TIMER_BASE_ADDR, &chunk_counter));
                assert(chunk_counter == bulk_counter);
                assert(machine.timer0_dot_phase == bulk_dot_phase);
                assert(machine.gpu_video_clock_phase == bulk_video_phase);
            }
        }
    }

    /* Scanline duration is a rational CPU/GPU clock conversion. Verify
     * the accumulated line remainder for both physical oscillator regions.
     */
    {
        const uint32_t line_count = 100u;
        static const PsxVideoClockRegion regions[] = {
            PSX_VIDEO_CLOCK_NTSC, PSX_VIDEO_CLOCK_PAL
        };
        for (size_t i = 0u; i < sizeof(regions) / sizeof(regions[0]); ++i) {
            const uint32_t numerator =
                regions[i] == PSX_VIDEO_CLOCK_PAL ? 709379u : 715909u;
            const uint32_t line_clocks =
                regions[i] == PSX_VIDEO_CLOCK_PAL ? 3406u : 3413u;
            const uint64_t accumulated =
                (uint64_t)line_count * line_clocks * 451584u;
            const uint32_t expected_cycles =
                (uint32_t)((accumulated + numerator - 1u) / numerator);
            const uint32_t expected_remainder =
                (uint32_t)(accumulated % numerator);

            psx_machine_reset(&machine);
            assert(psx_machine_set_video_clock_region(&machine, regions[i]));
            assert(psx_machine_advance_system_cycles(&machine, expected_cycles));
            assert(machine.gpu.display.video_scanline == line_count);
            assert(machine.gpu_scanline_cycle_phase == 0u);
            assert(machine.gpu_scanline_cycle_remainder == expected_remainder);
        }
    }

    assert(psx_machine_set_video_clock_region(
        &machine, PSX_VIDEO_CLOCK_NTSC));

    /* Machine-level GPU raster timing must be invariant to cycle batching. */
    {
        const uint32_t total_cycles = 2153u * 3u + 517u;
        const uint32_t chunks[] = {1u, 37u, 211u, 1024u, 3000u, 669u};
        unsigned remaining;
        uint32_t scanline;
        uint32_t phase;
        uint64_t frames;
        bool vblank;

        psx_machine_reset(&machine);
        assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
        assert(psx_machine_advance_system_cycles(&machine, total_cycles));
        scanline = machine.gpu.display.video_scanline;
        phase = machine.gpu_scanline_cycle_phase;
        frames = machine.gpu.display.video_frame_counter;
        vblank = machine.gpu.display.video_vblank;

        psx_machine_reset(&machine);
        assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
        remaining = total_cycles;
        for (unsigned i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
            const uint32_t step = chunks[i] < remaining ?
                                  chunks[i] : remaining;
            if (step != 0u) {
                assert(psx_machine_advance_system_cycles(&machine, step));
                remaining -= step;
            }
        }
        if (remaining != 0u)
            assert(psx_machine_advance_system_cycles(&machine, remaining));
        assert(machine.gpu.display.video_scanline == scanline);
        assert(machine.gpu_scanline_cycle_phase == phase);
        assert(machine.gpu.display.video_frame_counter == frames);
        assert(machine.gpu.display.video_vblank == vblank);
    }
    /* Timer 1 receives exactly one HBlank clock per completed scanline,
     * independent of how the master-clock interval is batched. */
    {
        const uint32_t total_cycles = 2153u * 5u + 123u;
        const uint32_t chunks[] = {17u, 1000u, 3001u, 2048u, 3000u, 2100u};
        uint32_t expected_counter;
        uint16_t expected_irq_status;
        uint32_t remaining = total_cycles;
        uint16_t counter = 0u;
        const uint16_t timer1_mode =
            (uint16_t)((1u << PSX_TIMER_MODE_CLOCK_SHIFT) |
                       PSX_TIMER_MODE_IRQ_TARGET);

        psx_machine_reset(&machine);
        assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 8u, 3u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u, timer1_mode));
        assert(psx_machine_advance_system_cycles(&machine, total_cycles));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &counter));
        expected_counter = counter;
        expected_irq_status = psx_irq_read_stat(&machine.irq);
        assert(expected_counter == 5u);
        assert((expected_irq_status & (1u << 5u)) != 0u);

        psx_machine_reset(&machine);
        assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 8u, 3u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u, timer1_mode));
        for (unsigned i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
            const uint32_t step = chunks[i] < remaining ? chunks[i] : remaining;
            if (step != 0u) {
                assert(psx_machine_advance_system_cycles(&machine, step));
                remaining -= step;
            }
        }
        if (remaining != 0u)
            assert(psx_machine_advance_system_cycles(&machine, remaining));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &counter));
        assert(counter == expected_counter);
        assert(psx_irq_read_stat(&machine.irq) == expected_irq_status);
        assert((expected_irq_status & (1u << 5u)) != 0u);

        /* Reset-at-target must restart the counter on HBlank target hits. */
        psx_machine_reset(&machine);
        assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 8u, 3u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
            (uint16_t)(timer1_mode | PSX_TIMER_MODE_RESET_AT_TARGET)));
        assert(psx_machine_advance_system_cycles(&machine, total_cycles));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &counter));
        assert(counter == 2u);
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u, &expected_irq_status));
        assert((expected_irq_status & PSX_TIMER_MODE_REACHED_TARGET) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 5u)) != 0u);

        /* The reset-at-target path must also be invariant to cycle batching. */
        {
            const uint32_t reset_chunks[] = {1u, 2152u, 1u, 17u, 2000u,
                                             2153u, 19u};
            uint16_t bulk_reset_counter = 0u;
            uint16_t bulk_reset_mode = 0u;
            uint16_t bulk_reset_irq = 0u;
            uint16_t chunk_reset_counter = 0u;
            uint32_t reset_remaining = 2153u * 2u + 19u;

            psx_machine_reset(&machine);
            assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 8u, 3u));
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
                (uint16_t)(timer1_mode | PSX_TIMER_MODE_RESET_AT_TARGET)));
            assert(psx_machine_advance_system_cycles(&machine,
                                                      reset_remaining));
            assert(psx_timers_read16(&machine.timers,
                PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE,
                &bulk_reset_counter));
            bulk_reset_mode = machine.timers.timer[1].mode;
            bulk_reset_irq = psx_irq_read_stat(&machine.irq);

            psx_machine_reset(&machine);
            assert(psx_gpu_gp1_write(&machine.gpu, 0x08000000u));
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 8u, 3u));
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u,
                (uint16_t)(timer1_mode | PSX_TIMER_MODE_RESET_AT_TARGET)));
            for (size_t i = 0u;
                 i < sizeof(reset_chunks) / sizeof(reset_chunks[0]); ++i) {
                const uint32_t step = reset_chunks[i] < reset_remaining ?
                                      reset_chunks[i] : reset_remaining;
                if (step != 0u) {
                    assert(psx_machine_advance_system_cycles(&machine, step));
                    reset_remaining -= step;
                }
            }
            if (reset_remaining != 0u)
                assert(psx_machine_advance_system_cycles(&machine,
                                                          reset_remaining));
            assert(psx_timers_read16(&machine.timers,
                PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE,
                &chunk_reset_counter));
            assert(chunk_reset_counter == bulk_reset_counter);
            assert(machine.timers.timer[1].mode == bulk_reset_mode);
            assert(psx_irq_read_stat(&machine.irq) == bulk_reset_irq);
        }
    }
    /* Timer 1 VBlank synchronization is wired to the GPU raster.
     * With sync mode 2 it counts HBlank ticks during VBlank only. The
     * default visible range starts at scanline 16: lines 1..15 are blank,
     * then line 16 leaves VBlank and must stop the counter.
     */
    {
        uint16_t counter = 0u;
        const uint16_t mode = (uint16_t)(
            PSX_TIMER_MODE_SYNC_ENABLE |
            (2u << PSX_TIMER_MODE_SYNC_SHIFT) |
            (1u << PSX_TIMER_MODE_CLOCK_SHIFT));

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE + 4u, mode));
        assert(psx_machine_advance_system_cycles(&machine, 34446u));
        assert(machine.gpu.display.video_scanline == 16u);
        assert(!machine.gpu.display.video_vblank);
        assert(!machine.timers.timer[1].sync_signal_active);
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR + PSX_TIMER_STRIDE, &counter));
        assert(counter == 15u);
    }

    /* GP1(06h) positions are video-clock counts, not pixel or
     * normalized line fractions. Verify the resulting visible interval
     * against the exact rational CPU/GPU conversion in both regions.
     */
    {
        static const PsxVideoClockRegion regions[] = {
            PSX_VIDEO_CLOCK_NTSC, PSX_VIDEO_CLOCK_PAL
        };
        for (size_t i = 0u; i < sizeof(regions) / sizeof(regions[0]); ++i) {
            const uint32_t numerator =
                regions[i] == PSX_VIDEO_CLOCK_PAL ? 709379u : 715909u;
            const uint32_t line_clocks =
                regions[i] == PSX_VIDEO_CLOCK_PAL ? 3406u : 3413u;
            const uint32_t line_cycles = (uint32_t)(
                ((uint64_t)line_clocks * 451584u + numerator - 1u) /
                numerator);
            const uint32_t h_start_cycles = (uint32_t)(
                ((uint64_t)1000u * 451584u + numerator - 1u) /
                numerator);
            const uint32_t h_end_cycles = (uint32_t)(
                ((uint64_t)2000u * 451584u + numerator - 1u) /
                numerator);
            uint16_t counter = 0u;

            psx_machine_reset(&machine);
            assert(psx_machine_set_video_clock_region(&machine, regions[i]));
            assert(psx_gpu_gp1_write(&machine.gpu,
                0x06000000u | 1000u | (2000u << 12u)));
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + 4u, PSX_TIMER_MODE_SYNC_ENABLE));
            assert(psx_machine_advance_system_cycles(&machine, line_cycles));
            assert(psx_timers_read16(&machine.timers,
                PSX_TIMER_BASE_ADDR, &counter));
            assert(counter == h_end_cycles - h_start_cycles);
            assert(machine.gpu_scanline_cycle_phase == 0u);
        }
    }

    /* Timer 0 mode 1 resets on the end-of-display HBlank edge, then
     * continues counting through blanking and the next visible interval.
     */
    {
        uint16_t counter = 0u;
        const uint16_t mode = (uint16_t)(
            PSX_TIMER_MODE_SYNC_ENABLE |
            (1u << PSX_TIMER_MODE_SYNC_SHIFT));

        psx_machine_reset(&machine);
        assert(psx_machine_set_video_clock_region(
            &machine, PSX_VIDEO_CLOCK_NTSC));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u, mode));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR, 77u));
        assert(psx_machine_advance_system_cycles(&machine, 2153u * 2u + 10u));
        assert(machine.timers.timer[0].sync_started);
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &counter));
        assert(counter == 225u);
    }

    /* Timer 0 modes 0 and 2 must gate system-clock ticks over the
     * horizontal blanking interval, independent of CPU batch boundaries.
     * With the default GP1(06h) range, the modeled visible interval is
     * 1611 cycles and the two blanking portions total 537 cycles per line.
     */
    {
        const uint32_t chunks[] = {
            322u, 1614u, 216u, 322u, 1615u, 227u
        };
        const uint16_t modes[] = {
            PSX_TIMER_MODE_SYNC_ENABLE,
            (uint16_t)(PSX_TIMER_MODE_SYNC_ENABLE |
                       (2u << PSX_TIMER_MODE_SYNC_SHIFT))
        };
        const uint16_t expected_mode0 = 3230u;

        for (size_t mode_index = 0u; mode_index < 2u; ++mode_index) {
            uint16_t bulk_counter = 0u;
            uint16_t chunk_counter = 0u;
            psx_machine_reset(&machine);
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + 4u, modes[mode_index]));
            assert(psx_machine_advance_system_cycles(
                &machine, 2153u * 2u + 10u));
            assert(psx_timers_read16(&machine.timers,
                PSX_TIMER_BASE_ADDR, &bulk_counter));
            if (mode_index == 0u)
                assert(bulk_counter == expected_mode0);
            else
                /* Mode 2 resets at each HBlank rising edge, so the final
                 * partial blanking interval determines the residual count. */
                assert(bulk_counter > 0u && bulk_counter < 4316u);

            psx_machine_reset(&machine);
            assert(psx_timers_write16(&machine.timers,
                PSX_TIMER_BASE_ADDR + 4u, modes[mode_index]));
            for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
                assert(psx_machine_advance_system_cycles(&machine, chunks[i]));
            assert(psx_timers_read16(&machine.timers,
                PSX_TIMER_BASE_ADDR, &chunk_counter));
            assert(chunk_counter == bulk_counter);
            assert(machine.gpu_scanline_cycle_phase == 10u);
        }
    }

    /* HBlank synchronization must remain batch-invariant in every
     * supported GPU horizontal mode, including changes to the dot divisor.
     * The modeled GP1(06h) interval is shared, but dot-clock phase must not
     * leak into the system-clock Timer 0 tests.
     */
    {
        static const unsigned gpu_modes[] = {0u, 1u, 2u, 3u, 0x40u};
        static const unsigned sync_modes[] = {0u, 2u};
        const uint32_t chunks[] = {322u, 1614u, 216u, 322u, 1615u, 227u};
        const uint32_t total_cycles = 2153u * 2u + 10u;

        for (size_t g = 0u; g < sizeof(gpu_modes) / sizeof(gpu_modes[0]); ++g) {
            for (size_t s = 0u; s < sizeof(sync_modes) / sizeof(sync_modes[0]); ++s) {
                uint16_t bulk_counter = 0u;
                uint16_t chunk_counter = 0u;
                const uint16_t timer_mode = (uint16_t)(
                    PSX_TIMER_MODE_SYNC_ENABLE |
                    (sync_modes[s] << PSX_TIMER_MODE_SYNC_SHIFT));

                psx_machine_reset(&machine);
                assert(psx_gpu_gp1_write(&machine.gpu,
                    0x08000000u | gpu_modes[g]));
                assert(psx_timers_write16(&machine.timers,
                    PSX_TIMER_BASE_ADDR + 4u, timer_mode));
                assert(psx_machine_advance_system_cycles(&machine, total_cycles));
                assert(psx_timers_read16(&machine.timers,
                    PSX_TIMER_BASE_ADDR, &bulk_counter));

                psx_machine_reset(&machine);
                assert(psx_gpu_gp1_write(&machine.gpu,
                    0x08000000u | gpu_modes[g]));
                assert(psx_timers_write16(&machine.timers,
                    PSX_TIMER_BASE_ADDR + 4u, timer_mode));
                for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
                    assert(psx_machine_advance_system_cycles(&machine, chunks[i]));
                assert(psx_timers_read16(&machine.timers,
                    PSX_TIMER_BASE_ADDR, &chunk_counter));
                assert(chunk_counter == bulk_counter);
                assert(machine.gpu_scanline_cycle_phase == 10u);
                assert(machine.timers.timer[0].sync_signal_active);
            }
        }
    }

    /* Timer 0 mode 3 starts on the first sampled HBlank level and
     * then free-runs; the initial raster position is already blanking.
     */
    {
        const uint16_t mode = (uint16_t)(
            PSX_TIMER_MODE_SYNC_ENABLE |
            (3u << PSX_TIMER_MODE_SYNC_SHIFT));

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u, mode));
        assert(psx_machine_advance_system_cycles(&machine, 5u));
        assert(machine.timers.timer[0].sync_started);
        assert(machine.timers.timer[0].counter == 5u);
        assert(psx_machine_advance_system_cycles(&machine, 3u));
        assert(machine.timers.timer[0].counter == 8u);
    }

    /* Timer 0 mode 1 must reset at each raster HBlank edge, after the
     * system clocks preceding that edge have elapsed. The counter reports elapsed system ticks since the second
     * rising HBlank edge.
     */
    {
        const uint16_t mode = (uint16_t)(
            PSX_TIMER_MODE_SYNC_ENABLE |
            (1u << PSX_TIMER_MODE_SYNC_SHIFT));

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u, mode));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR, 77u));
        assert(psx_machine_advance_system_cycles(&machine,
                                                   2153u * 2u + 10u));
        assert(machine.timers.timer[0].sync_started);
        assert(machine.timers.timer[0].counter == 225u);
    }

    /* Timer 0 raster synchronization must be invariant to how the CPU
     * batches elapsed master-clock cycles around HBlank boundaries.
     */
    {
        const uint16_t mode = (uint16_t)(
            PSX_TIMER_MODE_SYNC_ENABLE |
            (1u << PSX_TIMER_MODE_SYNC_SHIFT));
        const uint32_t chunks[] = {1u, 2152u, 2u, 2153u, 8u};
        const uint32_t total_cycles = 2153u * 2u + 10u;
        uint16_t bulk_counter = 0u;
        uint16_t chunk_counter = 0u;
        uint16_t bulk_irq = 0u;
        uint32_t bulk_phase;
        uint32_t bulk_scanline;
        uint32_t bulk_frames;

        psx_machine_reset(&machine);
        assert(psx_machine_set_video_clock_region(
            &machine, PSX_VIDEO_CLOCK_NTSC));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u, mode));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR, 77u));
        assert(psx_machine_advance_system_cycles(&machine, total_cycles));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &bulk_counter));
        bulk_irq = psx_irq_read_stat(&machine.irq);
        bulk_phase = machine.gpu_scanline_cycle_phase;
        bulk_scanline = machine.gpu.display.video_scanline;
        bulk_frames = machine.gpu.display.video_frame_counter;

        psx_machine_reset(&machine);
        assert(psx_machine_set_video_clock_region(
            &machine, PSX_VIDEO_CLOCK_NTSC));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u, mode));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR, 77u));
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
            assert(psx_machine_advance_system_cycles(&machine, chunks[i]));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &chunk_counter));
        assert(chunk_counter == bulk_counter);
        assert(psx_irq_read_stat(&machine.irq) == bulk_irq);
        assert(machine.gpu_scanline_cycle_phase == bulk_phase);
        assert(machine.gpu.display.video_scanline == bulk_scanline);
        assert(machine.gpu.display.video_frame_counter == bulk_frames);
        assert(machine.timers.timer[0].sync_started);
        assert(machine.timers.timer[0].sync_signal_active);
    }

    /* Timer 0 target IRQ/reset behavior must remain deterministic when
     * master-clock batches straddle HBlank boundaries. The target is reached
     * five clocks after each HBlank reset; 222 clocks after the second
     * reset, the counter must read two and IRQ4 must be pending.
     */
    {
        const uint16_t mode = (uint16_t)(
            PSX_TIMER_MODE_SYNC_ENABLE |
            (1u << PSX_TIMER_MODE_SYNC_SHIFT) |
            PSX_TIMER_MODE_RESET_AT_TARGET |
            PSX_TIMER_MODE_IRQ_TARGET);
        const uint32_t chunks[] = {2152u, 1u, 3u, 2145u, 5u, 7u};
        uint16_t bulk_counter = 0u;
        uint16_t chunk_counter = 0u;
        uint16_t bulk_irq = 0u;
        uint16_t bulk_mode;

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 8u, 5u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u, mode));
        assert(psx_machine_advance_system_cycles(&machine, 2153u * 2u + 7u));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &bulk_counter));
        bulk_irq = psx_irq_read_stat(&machine.irq);
        bulk_mode = machine.timers.timer[0].mode;
        assert(bulk_counter == 2u);
        assert((bulk_irq & (1u << 4u)) != 0u);
        assert((bulk_mode & PSX_TIMER_MODE_REACHED_TARGET) != 0u);

        psx_machine_reset(&machine);
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 8u, 5u));
        assert(psx_timers_write16(&machine.timers,
            PSX_TIMER_BASE_ADDR + 4u, mode));
        for (size_t i = 0u; i < sizeof(chunks) / sizeof(chunks[0]); ++i)
            assert(psx_machine_advance_system_cycles(&machine, chunks[i]));
        assert(psx_timers_read16(&machine.timers,
            PSX_TIMER_BASE_ADDR, &chunk_counter));
        assert(chunk_counter == bulk_counter);
        assert(psx_irq_read_stat(&machine.irq) == bulk_irq);
        assert(machine.timers.timer[0].mode == bulk_mode);
        assert(machine.timers.timer[0].irq_fired);
    }

    psx_machine_reset(&machine);
    /* SPU output cadence is clocked at 44.1 kHz: 768 master cycles/frame. */
    {
        int16_t frame[2] = {1, 1};
        assert(psx_machine_advance_system_cycles(&machine, 767u));
        assert(machine.spu_audio_cycle_phase == 767u);
        assert(machine.audio_output.frame_count == 0u);
        assert(psx_machine_advance_system_cycles(&machine, 1u));
        assert(machine.spu_audio_cycle_phase == 0u);
        assert(machine.audio_output.frame_count == 1u);
        assert(psx_machine_read_audio(&machine, frame, 1u) == 1u);
        assert(frame[0] == 0 && frame[1] == 0);

        psx_machine_reset(&machine);
        assert(psx_machine_advance_system_cycles(&machine, 1537u));
        assert(machine.audio_output.frame_count == 2u);
        assert(machine.spu_audio_cycle_phase == 1u);
        psx_machine_reset(&machine);
        assert(psx_machine_advance_system_cycles(&machine, 768u));
        assert(psx_machine_advance_system_cycles(&machine, 769u));
        assert(machine.audio_output.frame_count == 2u);
        assert(machine.spu_audio_cycle_phase == 1u);
    }
    psx_machine_reset(&machine);
    /* Machine-level SPU rendering feeds the bounded stereo output queue. */
    {
        int16_t output[PSX_AUDIO_BUFFER_CAPACITY_FRAMES * 2u] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
        size_t queued = 0u;
        assert(psx_machine_render_audio(&machine, 4u, &queued));
        assert(queued == 4u);
        assert(psx_machine_read_audio(&machine, output, 6u) == 4u);
        for (unsigned i = 0u; i < 12u; ++i) assert(output[i] == 0);
        assert(machine.audio_output.underrun_frames == 2u);
        assert(psx_machine_render_audio(
            &machine, PSX_AUDIO_BUFFER_CAPACITY_FRAMES + 8u, &queued));
        assert(queued == PSX_AUDIO_BUFFER_CAPACITY_FRAMES);
        assert(machine.audio_output.dropped_frames == 8u);
        assert(psx_machine_read_audio(&machine, output,
                                      PSX_AUDIO_BUFFER_CAPACITY_FRAMES) ==
               PSX_AUDIO_BUFFER_CAPACITY_FRAMES);
        psx_machine_reset(&machine);
        assert(machine.audio_output.frame_count == 0u);
        assert(machine.audio_output.dropped_frames == 0u);
    }
    /* End-to-end host path: machine SPU render -> machine PCM queue ->
     * KallistiOS-compatible byte-count callback, preserving stereo frames. */
    {
        PsxDreamcastAudioStream stream;
        int received = 0;
        int16_t *pcm;
        size_t queued = 0u;
        PsxSpuVoice *voice = &machine.spu.voices[0];

        psx_machine_reset(&machine);
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR,
                               0x3fffu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + 0x002u,
                               0x3fffu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_MAIN_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_MAIN_VOLUME_RIGHT_OFFSET, 0x3fffu));
        voice->adsr2 = 0x1fc0u; /* Frozen sustain rate for deterministic PCM. */
        voice->envelope_level = PSX_SPU_ENVELOPE_MAX;
        voice->envelope_phase = PSX_SPU_ADSR_SUSTAIN;
        voice->current_sample = 12000;
        voice->current_sample_valid = true;
        machine.spu.active_voices = 1u;

        assert(psx_machine_render_audio(&machine, 4u, &queued));
        assert(queued == 4u);
        assert(psx_dreamcast_audio_stream_init(&stream,
                                               &machine.audio_output));
        pcm = (int16_t *)psx_dreamcast_audio_stream_callback(
            &stream, 4 * (int)sizeof(int16_t) * 2, &received);
        assert(pcm != NULL && received == 16);
        assert(pcm[0] > 0 && pcm[1] > 0);
        assert(pcm[2] == pcm[0] && pcm[3] == pcm[1]);
        assert(machine.audio_output.frame_count == 0u);
        assert(stream.silence_frames == 0u);
    }
    /* A new XA source rate must reset interpolation history rather than
     * blending the final sample of the old stream into the new stream.
     */
    {
        int16_t output[2] = {0};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.cdrom.xa_pcm_sample_rate = 18900u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_audio_due_frames = 2u;
        machine.cdrom.xa_pcm_left[0] = 1000;
        machine.cdrom.xa_pcm_left[1] = 2000;
        machine.cdrom.xa_pcm_right[0] = -1000;
        machine.cdrom.xa_pcm_right[1] = -2000;
        assert(psx_machine_render_audio(&machine, 1u, &queued));
        assert(psx_machine_read_audio(&machine, output, 1u) == 1u);
        assert(output[0] == 1000 && output[1] == -1000);
        assert(machine.xa_resample_rate_hz == 18900u);

        machine.cdrom.xa_pcm_sample_rate = 37800u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_audio_due_frames = 2u;
        machine.cdrom.xa_pcm_left[0] = 4000;
        machine.cdrom.xa_pcm_left[1] = 8000;
        machine.cdrom.xa_pcm_right[0] = -4000;
        machine.cdrom.xa_pcm_right[1] = -8000;
        assert(psx_machine_render_audio(&machine, 1u, &queued));
        assert(psx_machine_read_audio(&machine, output, 1u) == 1u);
        assert(output[0] == 4000 && output[1] == -4000);
        assert(machine.xa_resample_rate_hz == 37800u);
        assert(machine.xa_resample_phase == 37800u);
    }

    /* A new XA coding rate can arrive after the previous staging block
     * has drained within the same render call. It must not be interpolated
     * against the previous format or use the previous source clock.
     */
    {
        int16_t output[6] = {0};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.xa_resample_count = 1u;
        machine.xa_resample_index = 0u;
        machine.xa_resample_stage_rate_hz = 18900u;
        machine.xa_resample_rate_hz = 18900u;
        machine.xa_resample_last_valid = true;
        machine.xa_resample_last_left = 1000;
        machine.xa_resample_last_right = -1000;
        machine.xa_resample_left[0] = 2000;
        machine.xa_resample_right[0] = -2000;
        machine.cdrom.xa_pcm_sample_rate = 37800u;
        machine.cdrom.xa_audio_clock_rate_hz = 37800u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_audio_due_frames = 2u;
        machine.cdrom.xa_pcm_left[0] = 4000;
        machine.cdrom.xa_pcm_left[1] = 8000;
        machine.cdrom.xa_pcm_right[0] = -4000;
        machine.cdrom.xa_pcm_right[1] = -8000;
        assert(psx_machine_render_audio(&machine, 3u, &queued));
        assert(queued == 3u);
        assert(psx_machine_read_audio(&machine, output, 3u) == 3u);
        assert(output[0] == 1000 && output[1] == -1000);
        assert(output[2] == 1428 && output[3] == -1428);
        assert(output[4] == 4000 && output[5] == -4000);
        assert(machine.xa_resample_rate_hz == 37800u);
        assert(machine.xa_resample_phase == 0u);
        assert(machine.xa_resample_stage_rate_hz == 37800u);
    }

    assert(psx_memory_write32(&machine.memory, 0u, 0xdecafbad));
    uint32_t memory_probe = 0u;
    assert(psx_memory_read32(&machine.memory, 0x80000000u, &memory_probe));
    assert(memory_probe == 0xdecafbad);

    /* Reset establishes a clean IRQ/COP0 state. */
    assert(psx_irq_read_stat(&machine.irq) == 0u);
    assert(psx_irq_read_mask(&machine.irq) == 0u);
    assert(machine.cop0_status == 0u);
    assert(machine.cop0_cause == 0u);
    {
        uint32_t gte_value = 1u;
        assert(psx_gte_read_data(&machine.gte, 0u, &gte_value));
        assert(gte_value == 0u);
    }
    assert(!psx_machine_interrupt_eligible(&machine));

    /* Raise a source while masked: Cause.IP2 stays low. */
    psx_irq_set_line(&machine.irq, 2u, true);
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);

    /* Enable the source and CPU mask/global enable. */
    psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 2));
    machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
    assert(psx_machine_interrupt_eligible(&machine));

    /* Disable CPU global enable: pending remains, delivery is inhibited. */
    machine.cop0_status &= ~PSX_COP0_STATUS_IEC;
    assert(!psx_machine_interrupt_eligible(&machine));
    assert((psx_irq_read_stat(&machine.irq) & (1u << 2)) != 0u);

    /* Acknowledge source; refresh deasserts IP2. */
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2));
    psx_irq_set_line(&machine.irq, 2u, false);
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);

    /* An eligible hardware IRQ is dispatched automatically at a safe
     * instruction boundary and redirects to the general exception vector.
     */
    machine.cpu.pc = 0x80000000u;
    machine.cpu.next_pc = 0x80000004u;
    psx_irq_set_line(&machine.irq, 2u, true);
    psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 2));
    machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x80000000u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_INTERRUPT << PSX_COP0_CAUSE_EXCCODE_SHIFT));
    assert(machine.cpu.pc == 0x80000080u);
    assert(machine.cpu.next_pc == 0x80000084u);
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) == 0u);
    assert(!psx_machine_interrupt_eligible(&machine));

    /* A minimal R3000A IRQ handler reads EPC, then returns through JR/RFE.
     * RFE is deliberately placed in the JR delay slot, as on a real handler.
     */
    assert(psx_memory_write32(&machine.memory, 0x80u, 0x40087000u)); /* MFC0 t0,EPC */
    assert(psx_memory_write32(&machine.memory, 0x84u, 0x00000000u)); /* NOP: retire MFC0 */
    assert(psx_memory_write32(&machine.memory, 0x88u, 0x01000008u)); /* JR t0 */
    assert(psx_memory_write32(&machine.memory, 0x8cu, 0x42000010u)); /* RFE delay slot */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0u); /* MFC0 load delay */
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x80000000u);
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) == 0u);

    /* GPU (IRQ1) and DMA (IRQ3) arrive while the CD-ROM handler has CPU
     * interrupts disabled. PS1 routes all enabled I_STAT sources through
     * the single hardware IP2 input; acknowledging one source must not
     * discard the others.
     */
    psx_irq_set_line(&machine.irq, 2u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2));
    psx_irq_set_line(&machine.irq, 1u, true);
    psx_irq_set_line(&machine.irq, 3u, true);
    psx_irq_write_mask(&machine.irq,
                       (uint16_t)((1u << 1) | (1u << 3)));
    psx_machine_refresh_interrupts(&machine);
    assert((psx_irq_read_stat(&machine.irq) &
            (uint16_t)((1u << 1) | (1u << 3))) ==
           (uint16_t)((1u << 1) | (1u << 3)));
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
    assert(!psx_machine_interrupt_eligible(&machine));
    /* Execute RFE in the branch delay slot; the pending sources survive. */
    assert(psx_machine_step(&machine));
    assert(machine.cpu.pc == 0x80000000u);
    assert(!machine.cpu.delay_slot_pending);
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) != 0u);
    assert((machine.cop0_status & PSX_COP0_STATUS_KUC) == 0u);
    /* Pending GPU/DMA sources are sampled before the resumed instruction. */
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x80000000u);
    assert(machine.cpu.pc == 0x80000080u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
    assert((psx_irq_read_stat(&machine.irq) &
            (uint16_t)((1u << 1) | (1u << 3))) ==
           (uint16_t)((1u << 1) | (1u << 3)));

    /* Service GPU alone: its W0C acknowledgement must leave DMA pending
     * and keep the shared IP2 request asserted.
     */
    psx_irq_set_line(&machine.irq, 1u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 1));
    psx_machine_refresh_interrupts(&machine);
    assert((psx_irq_read_stat(&machine.irq) & (1u << 1)) == 0u);
    assert((psx_irq_read_stat(&machine.irq) & (1u << 3)) != 0u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
    assert(!psx_machine_interrupt_eligible(&machine));

    /* Return from the GPU service; the still-pending DMA request is
     * delivered again at the first instruction boundary after RFE.
     */
    for (unsigned step = 0u; step < 4u; ++step)
        assert(psx_machine_step(&machine));
    assert(machine.cpu.pc == 0x80000000u);
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) != 0u);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x80000000u);
    assert(machine.cpu.pc == 0x80000080u);
    assert((psx_irq_read_stat(&machine.irq) & (1u << 3)) != 0u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);

    /* Clear the latched sources before testing unrelated synchronous faults. */
    psx_irq_set_line(&machine.irq, 3u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 3));
    psx_irq_write_mask(&machine.irq, 0u);
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);

    /* Drive the GPU's real GP0/GP1 MMIO path and verify both layers of
     * acknowledgement: GP1 clears GPUSTAT/IRQ1 output, then I_STAT W0C
     * clears the latched interrupt-controller request.
     */
    psx_machine_reset(&machine);
    {
        uint16_t stat = 0u;
        uint32_t gpu_status = 0u;
        assert(psx_bus_write16(&machine.bus, PSX_IRQ_MASK_ADDR,
                               (uint16_t)(1u << 1)));
        machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
        assert(psx_bus_write32(&machine.bus, 0x1f801810u, 0x1f000000u));
        assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 1)) != 0u);
        psx_machine_refresh_interrupts(&machine);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
        assert(psx_machine_interrupt_eligible(&machine));
        assert(psx_bus_write32(&machine.bus, 0x1f801814u, 0x02000000u));
        assert(psx_bus_read32(&machine.bus, 0x1f801814u, &gpu_status));
        assert((gpu_status & (1u << 24u)) == 0u);
        assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 1)) != 0u);
        psx_machine_refresh_interrupts(&machine);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
        assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 1)));
        psx_machine_refresh_interrupts(&machine);
        assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 1)) == 0u);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);
        assert(!psx_machine_interrupt_eligible(&machine));
    }

    /* A software interrupt requested while servicing a hardware IRQ must
     * remain deferred until RFE restores IEc. Then it enters the same
     * exception vector as a distinct nested exception.
     */
    machine.cop0_status |= (1u << 8u); /* enable software IP0 */
    machine.cop0_cause |= (1u << 8u);  /* request software IP0 */
    assert(!psx_machine_interrupt_eligible(&machine));
    for (unsigned step = 0u; step < 4u; ++step)
        assert(psx_machine_step(&machine)); /* MFC0/NOP/JR/RFE */
    assert(machine.cpu.pc == 0x80000000u);
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) != 0u);
    assert(psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x80000000u);
    assert(machine.cpu.pc == 0x80000080u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);
    assert((machine.cop0_cause & (1u << 8u)) != 0u);
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) == 0u);

    /* Exercise I_STAT/I_MASK through the CPU bus mapping, not only the
     * IRQ controller helpers. Two sources share COP0 IP2; W0C of GPU must
     * leave DMA pending and asserted until its own acknowledgement.
     */
    psx_machine_reset(&machine);
    {
        uint16_t stat = 0u;
        uint16_t mask = 0u;
        const uint16_t gpu_dma_mask = (uint16_t)((1u << 1) | (1u << 3));
        psx_irq_set_line(&machine.irq, 1u, true);
        psx_irq_set_line(&machine.irq, 3u, true);
        psx_machine_refresh_interrupts(&machine);
        assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & gpu_dma_mask) == gpu_dma_mask);
        machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
        psx_machine_refresh_interrupts(&machine);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);
        assert(!psx_machine_interrupt_eligible(&machine));

        /* I_STAT latches masked events; enabling them later asserts IP2. */
        assert(psx_bus_write16(&machine.bus, PSX_IRQ_MASK_ADDR,
                               gpu_dma_mask));
        assert(psx_bus_read16(&machine.bus, PSX_IRQ_MASK_ADDR, &mask));
        assert(mask == gpu_dma_mask);
        psx_machine_refresh_interrupts(&machine);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
        assert(psx_machine_interrupt_eligible(&machine));

        assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 1)));
        psx_irq_set_line(&machine.irq, 1u, false);
        psx_machine_refresh_interrupts(&machine);
        assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & (1u << 1)) == 0u);
        assert((stat & (1u << 3)) != 0u);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
        assert(psx_machine_interrupt_eligible(&machine));

        assert(psx_bus_write16(&machine.bus, PSX_IRQ_STAT_ADDR,
                               (uint16_t)~(1u << 3)));
        psx_irq_set_line(&machine.irq, 3u, false);
        psx_machine_refresh_interrupts(&machine);
        assert(psx_bus_read16(&machine.bus, PSX_IRQ_STAT_ADDR, &stat));
        assert((stat & gpu_dma_mask) == 0u);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);
        assert(!psx_machine_interrupt_eligible(&machine));
        assert(psx_bus_write16(&machine.bus, PSX_IRQ_MASK_ADDR, 0u));
    }

    /* Start the synchronous-fault suite from a clean CPU/COP0/IRQ state. */
    psx_machine_reset(&machine);

    /* XA PCM sample deadlines advance through the machine's shared clock. */
    {
        int16_t left[2] = {0, 0};
        int16_t right[2] = {0, 0};
        size_t frames = 0u;
        uint16_t rate = 0u;
        machine.cdrom.xa_audio_clock_rate_hz = 18900u;
        machine.cdrom.xa_pcm_sample_rate = 18900u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_pcm_left[0] = 123;
        machine.cdrom.xa_pcm_right[0] = -123;
        machine.cdrom.xa_pcm_left[1] = 456;
        machine.cdrom.xa_pcm_right[1] = -456;
        assert(psx_machine_advance_system_cycles(&machine, 1791u));
        assert(machine.cdrom.xa_audio_due_frames == 0u);
        assert(psx_machine_advance_system_cycles(&machine, 1u));
        assert(machine.cdrom.xa_audio_due_frames == 1u);
        assert(psx_cdrom_read_xa_audio_timed(
            &machine.cdrom, left, right, 2u, &frames, &rate));
        assert(frames == 1u && rate == 18900u);
        assert(left[0] == 123 && right[0] == -123);
        assert(machine.cdrom.xa_pcm_count == 1u);
    }
    psx_machine_reset(&machine);

    /* Synchronous CPU faults are translated into architectural exceptions. */
    assert(psx_memory_write32(&machine.memory, 0x100u, 0x21280001u)); /* ADDI t0,t1,1 */
    machine.cpu.pc = 0x100u;
    machine.cpu.next_pc = 0x104u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x7fffffffu);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x100u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_OVERFLOW << PSX_COP0_CAUSE_EXCCODE_SHIFT));
    assert(machine.cpu.pc == 0x80000080u);

    /* SYSCALL and BREAK use distinct architectural exception codes. */
    assert(psx_memory_write32(&machine.memory, 0x110u, 0x0000000cu));
    machine.cpu.pc = 0x110u;
    machine.cpu.next_pc = 0x114u;
    machine.cpu.delay_slot_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x110u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_SYSCALL << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    assert(psx_memory_write32(&machine.memory, 0x114u, 0x0000000du));
    machine.cpu.pc = 0x114u;
    machine.cpu.next_pc = 0x118u;
    machine.cpu.delay_slot_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x114u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_BREAKPOINT << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* Invalid fixed fields in an otherwise known SPECIAL opcode are reserved. */
    assert(psx_memory_write32(&machine.memory, 0x118u, 0x00284000u)); /* malformed SLL: rs != 0 */
    machine.cpu.pc = 0x118u;
    machine.cpu.next_pc = 0x11cu;
    machine.cpu.delay_slot_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_RESERVED_INSTRUCTION <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* A reserved instruction is no longer a silent boolean failure. */
    assert(psx_memory_write32(&machine.memory, 0x120u, 0xffffffffu));
    machine.cpu.pc = 0x120u;
    machine.cpu.next_pc = 0x124u;
    machine.cpu.delay_slot_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x120u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_RESERVED_INSTRUCTION << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* A data bus fault records the effective address in BadVAddr. */
    assert(psx_memory_write32(&machine.memory, 0x140u, 0x8d280000u)); /* LW t0,0(t1) */
    machine.cpu.pc = 0x140u;
    machine.cpu.next_pc = 0x144u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x1f000000u);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_badvaddr == 0x1f000000u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_BUS_DATA << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* Misaligned word loads produce Address Error Load, not Bus Error. */
    machine.cpu.pc = 0x140u;
    machine.cpu.next_pc = 0x144u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x181u);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_badvaddr == 0x181u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_ADDRESS_LOAD << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* COP0 access in user mode produces Coprocessor Unusable. */
    assert(psx_memory_write32(&machine.memory, 0x180u, 0x40096000u)); /* MFC0 t1,Status */
    machine.cpu.pc = 0x180u;
    machine.cpu.next_pc = 0x184u;
    machine.cpu.delay_slot_pending = false;
    machine.cop0_status = PSX_COP0_STATUS_KUC;
    assert(psx_machine_step(&machine));
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_COPROCESSOR_UNUSABLE << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* Overflow in a branch delay slot must report EPC=branch PC and Cause.BD. */
    assert(psx_memory_write32(&machine.memory, 0x160u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_memory_write32(&machine.memory, 0x164u, 0x21280001u)); /* ADDI delay slot */
    machine.cpu.pc = 0x160u;
    machine.cpu.next_pc = 0x164u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x7fffffffu);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x160u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_OVERFLOW << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* A REGIMM control transfer in a branch delay slot is rejected and
     * retains the original branch PC in EPC with Cause.BD set.
     */
    assert(psx_memory_write32(&machine.memory, 0x190u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_memory_write32(&machine.memory, 0x194u,
                              (0x01u << 26) | (8u << 21) | 1u)); /* BLTZ t0,+1 */
    machine.cpu.pc = 0x190u;
    machine.cpu.next_pc = 0x194u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0xffffffffu);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x190u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_RESERVED_INSTRUCTION <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* A pending load is retired before a synchronous exception enters
     * the handler; the faulting instruction itself is not retired.
     */
    assert(psx_memory_write32(&machine.memory, 0x300u, 0xa5a55a5au));
    assert(psx_memory_write32(&machine.memory, 0x1a0u, 0x8d280000u)); /* LW t0,0(t1) */
    assert(psx_memory_write32(&machine.memory, 0x1a4u, 0x0000000cu)); /* SYSCALL */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x11111111u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x300u);
    machine.cpu.pc = 0x1a0u;
    machine.cpu.next_pc = 0x1a4u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.load_delay_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x11111111u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0xa5a55a5au);
    assert(!machine.cpu.load_delay_pending);
    assert(machine.cop0_epc == 0x1a4u);

    /* A data-bus fault immediately after a load must retire the older
     * load, while leaving the faulting load's destination untouched.
     */
    assert(psx_memory_write32(&machine.memory, 0x304u, 0x13579bdfu));
    assert(psx_memory_write32(&machine.memory, 0x1b0u, 0x8d280000u)); /* LW t0,0(t1) */
    assert(psx_memory_write32(&machine.memory, 0x1b4u, 0x8d6a0000u)); /* LW t2,0(t3) */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x11111111u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x304u);
    psx_cpu_write_gpr(&machine.cpu, 10u, 0x22222222u);
    psx_cpu_write_gpr(&machine.cpu, 11u, 0x1f000000u);
    machine.cpu.pc = 0x1b0u;
    machine.cpu.next_pc = 0x1b4u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.load_delay_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x11111111u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x13579bdfu);
    assert(psx_cpu_read_gpr(&machine.cpu, 10u) == 0x22222222u);
    assert(!machine.cpu.load_delay_pending);
    assert(machine.cop0_epc == 0x1b4u);
    assert(machine.cop0_badvaddr == 0x1f000000u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_BUS_DATA <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* A hardware interrupt at the instruction boundary also retires
     * the pending load before entering the exception handler.
     */
    psx_irq_set_line(&machine.irq, 2u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2));
    psx_irq_write_mask(&machine.irq, 0u);
    psx_machine_refresh_interrupts(&machine);
    assert(psx_memory_write32(&machine.memory, 0x308u, 0x2468ace0u));
    assert(psx_memory_write32(&machine.memory, 0x1c0u, 0x8d280000u)); /* LW t0,0(t1) */
    assert(psx_memory_write32(&machine.memory, 0x1c4u, 0x240c0001u)); /* ADDIU t4,zero,1 */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x33333333u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x308u);
    machine.cpu.pc = 0x1c0u;
    machine.cpu.next_pc = 0x1c4u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.load_delay_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x33333333u);
    psx_irq_set_line(&machine.irq, 2u, true);
    psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 2));
    machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x2468ace0u);
    assert(!machine.cpu.load_delay_pending);
    assert(machine.cop0_epc == 0x1c4u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_INTERRUPT <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));
    /* Acknowledge the source so later tests start with a clean controller. */
    psx_irq_set_line(&machine.irq, 2u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2));
    psx_irq_write_mask(&machine.irq, 0u);
    psx_machine_refresh_interrupts(&machine);

    /* An IRQ must wait until a branch delay-slot load has executed.
     * Once the slot completes, the pending load retires before IRQ entry;
     * EPC then identifies the branch target, not the delay-slot address.
     */
    assert(psx_memory_write32(&machine.memory, 0x30cu, 0xcafebabeu));
    assert(psx_memory_write32(&machine.memory, 0x1d0u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_memory_write32(&machine.memory, 0x1d4u, 0x8d280000u)); /* LW t0,0(t1), delay slot */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x44444444u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x30cu);
    machine.cpu.pc = 0x1d0u;
    machine.cpu.next_pc = 0x1d4u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    psx_irq_set_line(&machine.irq, 2u, true);
    psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 2));
    machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
    assert(psx_machine_step(&machine)); /* IRQ deferred; execute delay slot */
    assert(!machine.cpu.delay_slot_pending);
    assert(machine.cpu.load_delay_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x44444444u);
    assert(psx_machine_step(&machine)); /* IRQ now accepted */
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0xcafebabeu);
    assert(!machine.cpu.load_delay_pending);
    assert(machine.cop0_epc == 0x1d8u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) == 0u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_INTERRUPT <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));
    psx_irq_set_line(&machine.irq, 2u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2));
    psx_irq_write_mask(&machine.irq, 0u);
    psx_machine_refresh_interrupts(&machine);

    /* A synchronous overflow immediately after a delay-slot LW must
     * retire that load, report EPC at the branch target, and clear Cause.BD.
     */
    assert(psx_memory_write32(&machine.memory, 0x310u, 0xfacec0deu));
    assert(psx_memory_write32(&machine.memory, 0x1e0u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_memory_write32(&machine.memory, 0x1e4u, 0x8d480000u)); /* LW t0,0(t2), delay slot */
    assert(psx_memory_write32(&machine.memory, 0x1e8u, 0x21280001u)); /* ADDI t0,t1,1 */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x55555555u);
    psx_cpu_write_gpr(&machine.cpu, 10u, 0x310u);
    machine.cpu.pc = 0x1e0u;
    machine.cpu.next_pc = 0x1e4u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x7fffffffu);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine)); /* branch */
    assert(psx_machine_step(&machine)); /* delay-slot load */
    assert(machine.cpu.load_delay_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x55555555u);
    assert(psx_machine_step(&machine)); /* target ADDI overflows */
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0xfacec0deu);
    assert(!machine.cpu.load_delay_pending);
    assert(machine.cop0_epc == 0x1e8u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) == 0u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_OVERFLOW <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* MFC0 is a delayed GPR load: the immediately following ADDIU reads
     * the old destination value, then the COP0 result becomes visible.
     */
    assert(psx_memory_write32(&machine.memory, 0x200u, 0x40086000u)); /* MFC0 t0,Status */
    assert(psx_memory_write32(&machine.memory, 0x204u, 0x25090001u)); /* ADDIU t1,t0,1 */
    machine.cop0_status = 0x00001234u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 5u);
    machine.cpu.pc = 0x200u;
    machine.cpu.next_pc = 0x204u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.load_delay_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 5u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x1234u);
    assert(psx_cpu_read_gpr(&machine.cpu, 9u) == 6u);

    /* MTC0 reads the old GPR value when it immediately follows LW. The load
     * retires after the COP0 write, so EPC receives the pre-load value.
     */
    assert(psx_memory_write32(&machine.memory, 0x320u, 0xabcdef01u));
    assert(psx_memory_write32(&machine.memory, 0x210u, 0x8d280000u)); /* LW t0,0(t1) */
    assert(psx_memory_write32(&machine.memory, 0x214u, 0x40887000u)); /* MTC0 t0,EPC */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x11112222u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x320u);
    machine.cpu.pc = 0x210u;
    machine.cpu.next_pc = 0x214u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.load_delay_pending);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x11112222u);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0xabcdef01u);
    assert(!machine.cpu.load_delay_pending);

    /* An IRQ between MFC0 and its consumer must retire the delayed COP0
     * transfer before exception entry, just like a memory load.
     */
    machine.cop0_epc = 0x13572468u;
    assert(psx_memory_write32(&machine.memory, 0x218u, 0x40087000u)); /* MFC0 t0,EPC */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0xdeadbeefu);
    machine.cpu.pc = 0x218u;
    machine.cpu.next_pc = 0x21cu;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.load_delay_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0xdeadbeefu);
    psx_irq_set_line(&machine.irq, 2u, true);
    psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 2));
    machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x13572468u);
    assert(!machine.cpu.load_delay_pending);
    assert(machine.cop0_epc == 0x21cu);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_INTERRUPT <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));
    psx_irq_set_line(&machine.irq, 2u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2));
    psx_irq_write_mask(&machine.irq, 0u);
    psx_machine_refresh_interrupts(&machine);

    /* Halfword loads/stores and word stores report alignment faults with
     * the original effective address in BadVAddr.
     */
    assert(psx_memory_write32(&machine.memory, 0x340u,
                              (0x21u << 26) | (9u << 21) | (8u << 16)));
    machine.cpu.pc = 0x340u;
    machine.cpu.next_pc = 0x344u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x401u);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_badvaddr == 0x401u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_ADDRESS_LOAD <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    assert(psx_memory_write32(&machine.memory, 0x344u,
                              (0x29u << 26) | (9u << 21) | (8u << 16)));
    machine.cpu.pc = 0x344u;
    machine.cpu.next_pc = 0x348u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x401u);
    psx_cpu_write_gpr(&machine.cpu, 8u, 0xbeefu);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_badvaddr == 0x401u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_ADDRESS_STORE <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    assert(psx_memory_write32(&machine.memory, 0x348u,
                              (0x2bu << 26) | (9u << 21) | (8u << 16)));
    machine.cpu.pc = 0x348u;
    machine.cpu.next_pc = 0x34cu;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x402u);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_badvaddr == 0x402u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_ADDRESS_STORE <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* An aligned store to an unmapped device region is a Bus Data exception,
     * not an Address Error Store.
     */
    assert(psx_memory_write32(&machine.memory, 0x34cu,
                              (0x2bu << 26) | (9u << 21) | (8u << 16)));
    machine.cpu.pc = 0x34cu;
    machine.cpu.next_pc = 0x350u;
    machine.cpu.delay_slot_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x1f000000u);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert(machine.cop0_badvaddr == 0x1f000000u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_BUS_DATA <<
            PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* R3000A trap instructions raise exception code 13 only when true. */
    assert(psx_memory_write32(&machine.memory, 0x350u,
                              (8u << 21) | (9u << 16) | 0x34u)); /* TEQ t0,t1 */
    machine.cpu.pc = 0x350u;
    machine.cpu.next_pc = 0x354u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x12345678u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x12345678u);
    machine.cop0_status = 0u;
    assert(psx_machine_step(&machine));
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_TRAP << PSX_COP0_CAUSE_EXCCODE_SHIFT));
    assert(machine.cop0_epc == 0x350u);

    /* A false TNEI condition does not trap and advances normally. */
    assert(psx_memory_write32(&machine.memory, 0x354u,
                              (0x01u << 26) | (8u << 21) | (14u << 16) | 7u));
    machine.cpu.pc = 0x354u;
    machine.cpu.next_pc = 0x358u;
    machine.cpu.delay_slot_pending = false;
    machine.cop0_status = 0u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 7u);
    assert(psx_machine_step(&machine));
    assert(machine.cpu.pc == 0x358u);

    /* Signed TLTI compares against the sign-extended immediate. */
    assert(psx_memory_write32(&machine.memory, 0x358u,
                              (0x01u << 26) | (8u << 21) | (10u << 16) | 0xffffu));
    machine.cpu.pc = 0x358u;
    machine.cpu.next_pc = 0x35cu;
    machine.cpu.delay_slot_pending = false;
    machine.cop0_status = 0u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0xfffffffeu); /* -2 */
    assert(psx_machine_step(&machine));
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_TRAP << PSX_COP0_CAUSE_EXCCODE_SHIFT));
    assert(machine.cop0_epc == 0x358u);

    /* A true conditional trap in a branch delay slot must report the
     * branch address in EPC and set Cause.BD.
     */
    assert(psx_memory_write32(&machine.memory, 0x360u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_memory_write32(&machine.memory, 0x364u,
                              (8u << 21) | (9u << 16) | 0x34u)); /* TEQ t0,t1 */
    machine.cpu.pc = 0x360u;
    machine.cpu.next_pc = 0x364u;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    machine.cop0_status = 0u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x55u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0x55u);
    assert(psx_machine_step(&machine)); /* branch */
    assert(machine.cpu.delay_slot_pending);
    assert(psx_machine_step(&machine)); /* trap in delay slot */
    assert(machine.cop0_epc == 0x360u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) != 0u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           ((uint32_t)PSX_EXCEPTION_TRAP << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* A false trap in a delay slot retires normally and preserves the
     * already-selected branch target without manufacturing another slot.
     */
    assert(psx_memory_write32(&machine.memory, 0x368u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_memory_write32(&machine.memory, 0x36cu,
                              (8u << 21) | (9u << 16) | 0x34u)); /* TEQ t0,t1 */
    machine.cpu.pc = 0x368u;
    machine.cpu.next_pc = 0x36cu;
    machine.cpu.delay_slot_pending = false;
    machine.cpu.load_delay_pending = false;
    machine.cop0_status = 0u;
    machine.cop0_cause = 0u; /* Do not inherit the previous trap's ExcCode. */
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x55u);
    psx_cpu_write_gpr(&machine.cpu, 9u, 0xaau);
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert(psx_machine_step(&machine));
    assert(machine.cpu.pc == 0x370u);
    assert(!machine.cpu.delay_slot_pending);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) !=
           ((uint32_t)PSX_EXCEPTION_TRAP << PSX_COP0_CAUSE_EXCCODE_SHIFT));

    /* CD-DA samples are consumed by the machine mixer and reach the
     * same output queue as SPU voices, even when the SPU itself is silent. */
    {
        int16_t output[4] = {0, 0, 0, 0};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.cdrom.cdda_pcm[0] = 0x1234;
        machine.cdrom.cdda_pcm[1] = (int16_t)0xedccu;
        machine.cdrom.cdda_pcm[2] = -1200;
        machine.cdrom.cdda_pcm[3] = 2400;
        machine.cdrom.cdda_pcm_head = 0u;
        machine.cdrom.cdda_pcm_count = 2u;
        assert(psx_machine_render_audio(&machine, 2u, &queued));
        assert(queued == 2u);
        assert(psx_machine_read_audio(&machine, output, 2u) == 2u);
        assert(output[0] == 0x1234);
        assert(output[1] == (int16_t)0xedccu);
        assert(output[2] == -1200);
        assert(output[3] == 2400);
        assert(machine.cdrom.cdda_pcm_count == 0u);
    }

    /* CD-DA passes through the active CD-ROM attenuation matrix. */
    {
        int16_t output[2] = {0, 0};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.cdrom.audio_volume[0] = 0x40u; /* left -> left at half */
        machine.cdrom.audio_volume[1] = 0u;
        machine.cdrom.audio_volume[2] = 0u;
        machine.cdrom.audio_volume[3] = 0u;
        machine.cdrom.cdda_pcm[0] = 12000;
        machine.cdrom.cdda_pcm[1] = -8000;
        machine.cdrom.cdda_pcm_count = 1u;
        assert(psx_machine_render_audio(&machine, 1u, &queued));
        assert(queued == 1u);
        assert(psx_machine_read_audio(&machine, output, 1u) == 1u);
        assert(output[0] == 6000);
        assert(output[1] == 0);
    }

    /* The CD-ROM Mute command's state silences both CD audio paths
     * while the CD-DA queue continues to drain.
     */
    {
        int16_t output[2] = {1, 1};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.cdrom.audio_muted = true;
        machine.cdrom.cdda_pcm[0] = 9000;
        machine.cdrom.cdda_pcm[1] = -9000;
        machine.cdrom.cdda_pcm_count = 1u;
        assert(psx_machine_render_audio(&machine, 1u, &queued));
        assert(queued == 1u);
        assert(psx_machine_read_audio(&machine, output, 1u) == 1u);
        assert(output[0] == 0 && output[1] == 0);
        assert(machine.cdrom.cdda_pcm_count == 0u);
    }

    /* ADPCTL.ADPMUTE silences XA only; it does not stop source-clock
     * consumption or affect the independent CD-DA path.
     */
    {
        int16_t output[2] = {1, 1};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.cdrom.audio_adpcm_muted = true;
        machine.cdrom.xa_pcm_sample_rate = 18900u;
        machine.cdrom.xa_audio_clock_rate_hz = 18900u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_audio_due_frames = 2u;
        machine.cdrom.xa_pcm_left[0] = 6000;
        machine.cdrom.xa_pcm_left[1] = 7000;
        machine.cdrom.xa_pcm_right[0] = -3000;
        machine.cdrom.xa_pcm_right[1] = -3500;
        assert(psx_machine_render_audio(&machine, 1u, &queued));
        assert(queued == 1u);
        assert(psx_machine_read_audio(&machine, output, 1u) == 1u);
        assert(output[0] == 0 && output[1] == 0);
        assert(machine.cdrom.xa_pcm_count == 0u);
    }

    /* XA samples are time-gated and converted to the 44.1 kHz mixer.
     * At 18.9 kHz, one source sample spans about 2.33 output frames;
     * staged samples must survive the boundary between render calls.
     */
    {
        int16_t output[8] = {0};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.cdrom.xa_pcm_sample_rate = 18900u;
        machine.cdrom.xa_audio_clock_rate_hz = 18900u;
        machine.cdrom.xa_pcm_count = 3u;
        machine.cdrom.xa_audio_due_frames = 3u;
        machine.cdrom.xa_pcm_left[0] = 1000;
        machine.cdrom.xa_pcm_left[1] = 2000;
        machine.cdrom.xa_pcm_left[2] = 3000;
        machine.cdrom.xa_pcm_right[0] = -1000;
        machine.cdrom.xa_pcm_right[1] = -2000;
        machine.cdrom.xa_pcm_right[2] = -3000;
        assert(psx_machine_render_audio(&machine, 2u, &queued));
        assert(queued == 2u);
        assert(psx_machine_read_audio(&machine, output, 2u) == 2u);
        assert(output[0] == 1000 && output[1] == -1000);
        assert(output[2] == 1428 && output[3] == -1428);
        assert(machine.xa_resample_count == 3u);
        assert(machine.xa_resample_index == 2u);
        assert(psx_machine_render_audio(&machine, 2u, &queued));
        assert(psx_machine_read_audio(&machine, output, 2u) == 2u);
        assert(output[0] == 1857 && output[1] == -1857);
        assert(output[2] == 2285 && output[3] == -2285);
        assert(machine.xa_resample_index == 3u);
    }

    /* The 37.8 kHz XA mode consumes samples faster while retaining stereo
     * polarity and exact source-to-output cadence.
     */
    {
        int16_t output[8] = {0};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        machine.cdrom.xa_pcm_sample_rate = 37800u;
        machine.cdrom.xa_audio_clock_rate_hz = 37800u;
        machine.cdrom.xa_pcm_count = 3u;
        machine.cdrom.xa_audio_due_frames = 3u;
        machine.cdrom.xa_pcm_left[0] = 30000;
        machine.cdrom.xa_pcm_left[1] = 30000;
        machine.cdrom.xa_pcm_left[2] = 30000;
        machine.cdrom.xa_pcm_right[0] = -30000;
        machine.cdrom.xa_pcm_right[1] = -30000;
        machine.cdrom.xa_pcm_right[2] = -30000;
        assert(psx_machine_render_audio(&machine, 4u, &queued));
        assert(psx_machine_read_audio(&machine, output, 4u) == 4u);
        assert(output[0] == 30000 && output[1] == -30000);
        assert(output[2] == 30000 && output[3] == -30000);
        assert(output[4] == 30000 && output[5] == -30000);
        assert(output[6] == 30000 && output[7] == -30000);
        assert(machine.xa_resample_index == 3u);
    }

    free(gpu_vram);
    free(bios);
    free(ram);
    puts("DreamPSX machine-state tests: OK");
    return 0;
}

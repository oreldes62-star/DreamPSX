#include "dreampsx/dma.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

int main(void)
{
    PsxDmaController dma = {0};
    PsxCdrom cdrom = {0};
    PsxMemory memory = {0};
    static uint8_t ram[PSX_RAM_SIZE];
    static uint8_t bios[PSX_BIOS_SIZE];
    static uint8_t iso[2u * PSX_CDROM_SECTOR_SIZE];
    bool completed = false;
    uint32_t word = 0u;

    /* Distinct deterministic byte patterns make sector swaps, skipped
       words, duplicated destinations, and endian errors observable. */
    for (unsigned i = 0u; i < sizeof(iso); ++i)
        iso[i] = (uint8_t)((i * 37u + (i / PSX_CDROM_SECTOR_SIZE) * 91u) & 0xffu);

    assert(psx_dma_init(&dma));
    dma.dicr = 1u << 19u;               /* completion flags are only latched for enabled channels */
    assert(psx_cdrom_init(&cdrom));
    assert(psx_memory_init(&memory, ram, sizeof(ram), bios, sizeof(bios)));
    assert(psx_cdrom_mount_iso(&cdrom, iso, sizeof(iso)));

    /* Setloc LBA 0, ReadN, then enable the data FIFO request. */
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

    /* One DMA3 request spans two sectors (1024 32-bit words). */
    assert(psx_dma_write32(&dma, PSX_DMA_DPCR_ADDR,
                           dma.dpcr | (1u << 15u)));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x30u, 0x500u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x34u, 1024u));
    assert(psx_dma_write32(&dma, PSX_DMA_BASE_ADDR + 0x38u,
                           (1u << 24u) | (1u << 28u)));

    /* Drain sector 0 in bounded slices. Deferred completion keeps CHCR and
       DICR pending while the drive supplies the next sector. */
    for (unsigned slice = 0u; slice < 2u; ++slice) {
        assert(psx_dma_execute_cdrom_window_deferred(
            &dma, &memory, &cdrom, 256u, &completed));
        assert(!completed);
    }
    assert(cdrom.data_count == 0u);
    assert(dma.channel[3].madr == 0xd00u);
    assert(dma.channel[3].bcr == 512u);
    assert((dma.dicr & (1u << 27u)) == 0u);
    assert((dma.channel[3].chcr & (1u << 24u)) != 0u);

    /* ReadN advances only after the previous sector FIFO has been drained. */
    assert(psx_cdrom_advance_sector(&cdrom));
    assert(cdrom.data_count == PSX_CDROM_SECTOR_SIZE);

    for (unsigned slice = 0u; slice < 2u; ++slice) {
        assert(psx_dma_execute_cdrom_window_deferred(
            &dma, &memory, &cdrom, 256u, &completed));
        assert(completed == (slice == 1u));
    }
    assert(cdrom.data_count == 0u);
    assert(dma.channel[3].madr == 0x1500u);
    assert(dma.channel[3].bcr == 0u);
    assert((dma.dicr & (1u << 27u)) == 0u);
    assert((dma.channel[3].chcr & (1u << 24u)) != 0u);

    /* Only the scheduler's explicit successful retirement raises DMA3 IRQ. */
    assert(psx_dma_complete_channel(&dma, 3u));
    assert((dma.channel[3].chcr & (1u << 24u)) == 0u);
    assert((dma.dicr & (1u << 27u)) != 0u);
    assert(psx_dma_cdrom_words_transferred(&dma) == 1024u);
    assert(psx_dma_data_words_transferred(&dma) == 1024u);

    /* Verify every destination word exactly once against the source stream. */
    for (unsigned word_index = 0u; word_index < 1024u; ++word_index) {
        const unsigned offset = word_index * 4u;
        const uint32_t expected =
            (uint32_t)iso[offset] |
            ((uint32_t)iso[offset + 1u] << 8u) |
            ((uint32_t)iso[offset + 2u] << 16u) |
            ((uint32_t)iso[offset + 3u] << 24u);
        assert(psx_memory_read32(&memory, 0x500u + offset, &word));
        assert(word == expected);
    }

    psx_cdrom_unmount(&cdrom);
    puts("two-sector CD-ROM DMA3 stream test passed");
    return 0;
}

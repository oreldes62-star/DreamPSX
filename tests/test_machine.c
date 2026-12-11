#include "dreampsx/machine.h"
#include "dreampsx/cop0_irq.h"
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>

int main(void)
{
    PsxMachine machine;
    uint64_t interrupt_cycles_before;
    uint8_t *ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *gpu_vram = (uint16_t *)calloc(PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    assert(ram && bios && gpu_vram);
    assert(psx_machine_init(&machine, ram, PSX_RAM_SIZE, bios, PSX_BIOS_SIZE,
                            gpu_vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));

    /* The public machine step must feed the CPU's measured instruction
     * duration into the exact same master-clock scheduler used by devices.
     * ADDIU t0,zero,1 is a one-cycle instruction in the current base model.
     */
    {
        const uint64_t before = machine.elapsed_system_cycles;
        assert(psx_memory_write32(&machine.memory, 0x400u, 0x24080001u));
        machine.cpu.pc = 0x400u;
        machine.cpu.next_pc = 0x404u;
        machine.cpu.delay_slot_pending = false;
        assert(psx_machine_step(&machine));
        assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 1u);
        assert(machine.cpu.pc == 0x404u);
        assert(psx_cpu_last_step_cycles(&machine.cpu) == 1u);
        assert(machine.elapsed_system_cycles - before ==
               psx_cpu_last_step_cycles(&machine.cpu));
        assert(machine.spu_audio_cycle_phase == 1u);
    }
    psx_machine_reset(&machine);
    /* A ReadN stream must deliver its next sector at the exact 75 Hz
     * boundary after DMA/CPU has drained the previous sector, and route the
     * sector-ready INT1 through CD-ROM IRQ2 into I_STAT. */
    {
        static uint8_t cd_image[3u * PSX_CDROM_SECTOR_SIZE];
        uint32_t first_word = 0u;
        const uint32_t sector_period =
            PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES;
        for (size_t i = 0u; i < PSX_CDROM_SECTOR_SIZE; ++i) {
            cd_image[i] = (uint8_t)i;
            cd_image[PSX_CDROM_SECTOR_SIZE + i] =
                (uint8_t)(0x80u + (i & 0x7fu));
            cd_image[2u * PSX_CDROM_SECTOR_SIZE + i] =
                (uint8_t)(0x40u + (i & 0x3fu));
        }
        assert(psx_cdrom_mount_iso(&machine.cdrom, cd_image,
                                   sizeof(cd_image)));
        /* Enable all CD-ROM interrupt reasons, then ReadN from LBA 0. */
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x1fu));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        /* Acknowledge the immediate first-sector notification. */
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x80u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 0u));
        for (size_t i = 0u; i < PSX_CDROM_SECTOR_SIZE / 4u; ++i)
            assert(psx_cdrom_read_data32(&machine.cdrom, &first_word));
        assert(machine.cdrom.data_count == 0u);
        assert(psx_machine_advance_system_cycles(&machine,
                                                  sector_period - 1u));
        assert(machine.cdrom.data_count == 0u);
        assert(machine.cdrom_sector_cycle_phase == sector_period - 1u);
        assert(psx_machine_advance_system_cycles(&machine, 1u));
        assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(machine.cdrom.sector_data[0] == 0x80u);
        assert(machine.cdrom.sector_data[1] == 0x81u);
        assert((machine.cdrom.interrupt_flags & 0x01u) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 2u)) != 0u);
        /* The real CD-ROM INT1 must reach the R3000A as a maskable IRQ,
         * not merely appear in I_STAT. */
        machine.cpu.pc = 0x500u;
        machine.cpu.next_pc = 0x504u;
        machine.cpu.delay_slot_pending = false;
        machine.cpu.load_delay_pending = false;
        psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 2u));
        machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
        assert(psx_machine_step(&machine));
        assert(machine.cop0_epc == 0x500u);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
               ((uint32_t)PSX_EXCEPTION_INTERRUPT <<
                PSX_COP0_CAUSE_EXCCODE_SHIFT));
        assert(machine.cpu.pc == 0x80000080u);
        /* Acknowledge CD-ROM INT1 before testing DMA3 completion IRQ. */
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2u));
        psx_irq_write_mask(&machine.irq, 0u);
        machine.cop0_status = 0u;
        psx_machine_refresh_interrupts(&machine);
        /* Let DMA3 drain the sector into RAM, then verify completion IRQ3. */
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR,
            machine.dma.dpcr | (1u << (3u * 4u + 3u))));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
            (1u << 23u) | (1u << (16u + 3u))));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00001000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               PSX_CDROM_SECTOR_SIZE / 4u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        /* DMA3 now retires after sixteen timed 32-word windows. */
        assert(psx_bus_advance_dma_cycles(
            &machine.bus, PSX_CDROM_SECTOR_SIZE / 4u));
        assert(machine.cdrom.data_count == 0u);
        assert(psx_dma_cdrom_words_transferred(&machine.dma) ==
               PSX_CDROM_SECTOR_SIZE / 4u);
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((machine.dma.dicr & (1u << (24u + 3u))) != 0u);
        assert((psx_irq_read_stat(&machine.irq) & (1u << 3u)) != 0u);
        /* DMA3 completion must propagate through the machine IRQ router
         * and enter the R3000A exception vector. */
        machine.cpu.pc = 0x520u;
        machine.cpu.next_pc = 0x524u;
        machine.cpu.delay_slot_pending = false;
        machine.cpu.load_delay_pending = false;
        psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 3u));
        machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
        assert(psx_machine_step(&machine));
        assert(machine.cop0_epc == 0x520u);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
               ((uint32_t)PSX_EXCEPTION_INTERRUPT <<
                PSX_COP0_CAUSE_EXCCODE_SHIFT));
        assert(machine.cpu.pc == 0x80000080u);
        /* Clear DMA3 completion and acknowledge the interrupt. */
        assert(psx_dma_write32(&machine.dma, PSX_DMA_DICR_ADDR,
            (1u << 27u) | (1u << 23u) | (1u << (16u + 3u))));
        psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 3u));
        psx_irq_write_mask(&machine.irq, 0u);
        machine.cop0_status = 0u;
        psx_machine_refresh_interrupts(&machine);
        assert(psx_memory_read32(&machine.memory, 0x1000u, &first_word));
        assert(first_word == 0x83828180u);

        /* The stream continues: the next sector arrives one full period
         * later, and a second DMA3 transaction writes to a new RAM range. */
        assert(psx_dma_write32(&machine.dma, PSX_DMA_DICR_ADDR,
            (1u << 27u) | (1u << 23u) | (1u << (16u + 3u))));
        assert((machine.dma.dicr & (1u << (24u + 3u))) == 0u);
        assert(psx_machine_advance_system_cycles(&machine, sector_period));
        assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(machine.cdrom.sector_data[0] == 0x40u);
        assert(machine.cdrom.sector_data[1] == 0x41u);
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00001800u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               PSX_CDROM_SECTOR_SIZE / 4u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));
        assert(psx_bus_advance_dma_cycles(
            &machine.bus, PSX_CDROM_SECTOR_SIZE / 4u));
        assert(machine.cdrom.data_count == 0u);
        assert(psx_dma_cdrom_words_transferred(&machine.dma) ==
               2u * (PSX_CDROM_SECTOR_SIZE / 4u));
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((machine.dma.dicr & (1u << (24u + 3u))) != 0u);
        assert(psx_memory_read32(&machine.memory, 0x1800u, &first_word));
        assert(first_word == 0x43424140u);
        psx_cdrom_unmount(&machine.cdrom);
        psx_machine_reset(&machine);
    }
    /* Exercise an eight-sector CD-ROM DMA3 transfer through the real machine
     * step loop. The CPU keeps executing NOPs while DMA3 waits at each sector
     * boundary; subsequent sectors are delivered by the shared master clock. */
    {
        static uint8_t stream_image[8u * PSX_CDROM_SECTOR_SIZE];
        const uint32_t sector_period =
            PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES;
        uint32_t first_word = 0u;
        uint32_t steps = 0u;
        for (size_t sector = 0u; sector < 8u; ++sector) {
            for (size_t i = 0u; i < PSX_CDROM_SECTOR_SIZE; ++i) {
                stream_image[sector * PSX_CDROM_SECTOR_SIZE + i] =
                    (uint8_t)(i * 13u + sector * 67u + (i >> 5u));
            }
        }
        assert(psx_cdrom_mount_iso(&machine.cdrom, stream_image,
                                   sizeof(stream_image)));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 1u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x1fu));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 0u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x02u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x00u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x02u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x06u));
        assert(machine.cdrom.data_count == PSX_CDROM_SECTOR_SIZE);
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 3u, 0x1fu));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 2u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x80u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR, 0u));

        assert(psx_bus_write32(&machine.bus, PSX_DMA_DPCR_ADDR,
            machine.dma.dpcr | (1u << (3u * 4u + 3u))));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_DICR_ADDR,
            (1u << 23u) | (1u << (16u + 3u))));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x30u,
                               0x00002000u));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x34u,
                               8u * (PSX_CDROM_SECTOR_SIZE / 4u)));
        assert(psx_bus_write32(&machine.bus, PSX_DMA_BASE_ADDR + 0x38u,
                               (1u << 24u) | (1u << 28u)));

        /* Keep the CPU loop entirely in the on-chip scratchpad while
         * DMA3 owns the external bus. J to scratchpad base + a NOP delay slot. */
        assert(psx_memory_write32(&machine.memory, PSX_SCRATCH_BASE,
            0x08000000u | ((PSX_SCRATCH_BASE >> 2u) & 0x03ffffffu)));
        assert(psx_memory_write32(&machine.memory, PSX_SCRATCH_BASE + 4u, 0u));
        machine.cpu.pc = PSX_SCRATCH_BASE;
        machine.cpu.next_pc = PSX_SCRATCH_BASE + 4u;
        machine.cpu.delay_slot_pending = false;
        machine.cpu.load_delay_pending = false;
        while ((machine.dma.channel[3].chcr & (1u << 24u)) != 0u &&
               steps < 7u * sector_period + 2048u) {
            assert(psx_machine_step(&machine));
            ++steps;
        }
        assert(steps >= 7u * sector_period);
        assert(machine.cpu.pc >= PSX_SCRATCH_BASE &&
               machine.cpu.pc < PSX_SCRATCH_BASE + PSX_SCRATCH_SIZE);
        assert(machine.elapsed_system_cycles >= 7u * sector_period);
        assert(machine.cdrom.data_count == 0u);
        assert(psx_dma_cdrom_words_transferred(&machine.dma) ==
               8u * (PSX_CDROM_SECTOR_SIZE / 4u));
        assert((machine.dma.channel[3].chcr & (1u << 24u)) == 0u);
        assert((machine.dma.dicr & (1u << (24u + 3u))) != 0u);
        /* The later-sector INT1 and final DMA3 IRQ3 are independent
         * interrupt sources and must both survive the shared scheduler. */
        assert((machine.cdrom.interrupt_flags & 0x01u) != 0u);
        assert((psx_irq_read_stat(&machine.irq) &
                ((1u << 2u) | (1u << 3u))) ==
               ((1u << 2u) | (1u << 3u)));
        /* Validate the complete 16 KiB destination, not just sector
         * sentinels. This catches skipped, duplicated, reordered, and
         * endian-swapped words across the automatic sector boundary. */
        for (size_t offset = 0u; offset < sizeof(stream_image); offset += 4u) {
            const uint32_t expected =
                (uint32_t)stream_image[offset] |
                ((uint32_t)stream_image[offset + 1u] << 8u) |
                ((uint32_t)stream_image[offset + 2u] << 16u) |
                ((uint32_t)stream_image[offset + 3u] << 24u);
            assert(psx_memory_read32(&machine.memory,
                                     0x2000u + (uint32_t)offset,
                                     &first_word));
            assert(first_word == expected);
        }
        psx_cdrom_unmount(&machine.cdrom);
        psx_machine_reset(&machine);
    }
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
    /* A complete 588-frame CDDA sector reaches the SPU and output queue. */
    {
        int16_t output[PSX_CDROM_CDDA_SECTOR_FRAMES *
                       PSX_AUDIO_CHANNEL_COUNT];
        size_t queued = 0u;
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu));
        /* CD input is muted by default; this fixture explicitly tests
         * audible CDDA routing through the SPU mixer. */
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_CD_AUDIO_ENABLE));
        machine.cdrom.cdda_play_active = true;
        machine.cdrom.cdda_pcm_index = 0u;
        for (size_t frame = 0u;
             frame < PSX_CDROM_CDDA_SECTOR_FRAMES; ++frame) {
            machine.cdrom.cdda_pcm_left[frame] = (int16_t)(6000 + frame);
            machine.cdrom.cdda_pcm_right[frame] = (int16_t)(-4000 - frame);
        }
        assert(psx_machine_render_audio(
            &machine, PSX_CDROM_CDDA_SECTOR_FRAMES, &queued));
        assert(queued == PSX_CDROM_CDDA_SECTOR_FRAMES);
        assert(machine.cdrom.cdda_play_active);
        assert(machine.cdrom.cdda_pcm_index ==
               PSX_CDROM_CDDA_SECTOR_FRAMES);
        assert(psx_machine_read_audio(
            &machine, output, PSX_CDROM_CDDA_SECTOR_FRAMES) ==
               PSX_CDROM_CDDA_SECTOR_FRAMES);
        for (size_t frame = 0u;
             frame < PSX_CDROM_CDDA_SECTOR_FRAMES; ++frame) {
            /* Master-volume sweep and CD-input scaling are applied by
             * the SPU; verify every frame remains audible on both channels. */
            assert(output[frame * PSX_AUDIO_CHANNEL_COUNT] > 4000);
            assert(output[frame * PSX_AUDIO_CHANNEL_COUNT + 1u] < -2000);
        }
        machine.cdrom.cdda_play_active = false;
        psx_machine_reset(&machine);
    }
    /* Pause/resume must advance the next CDDA sector after only the
       remaining PCM frames, not after another full 588-frame interval. */
    {
        static uint8_t cdda_image[2u * 2352u];
        static const char cdda_cue[] =
            "FILE \"cdda.bin\" BINARY\n"
            "TRACK 01 AUDIO\n"
            "INDEX 01 00:00:00\n";
        static const char cdda_second_sector_cue[] =
            "FILE \"cdda.bin\" BINARY\n"
            "TRACK 01 AUDIO\n"
            "INDEX 01 00:00:01\n";
        int16_t second_sector_output[
            PSX_CDROM_CDDA_SECTOR_FRAMES * PSX_AUDIO_CHANNEL_COUNT];
        for (size_t i = 0u; i < sizeof(cdda_image); ++i)
            cdda_image[i] = (uint8_t)(i * 13u + 7u);
        psx_machine_reset(&machine);
        assert(psx_cdrom_mount_cue(&machine.cdrom, cdda_cue,
                                   sizeof(cdda_cue) - 1u,
                                   cdda_image, sizeof(cdda_image)));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x01u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x03u));
        assert(machine.cdrom.cdda_play_active);
        assert(machine.cdrom.current_disc_lba == 0u);
        assert(psx_machine_advance_system_cycles(&machine, 100u * 768u));
        assert(machine.cdrom.cdda_pcm_index == 100u);

        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x09u));
        assert(machine.cdrom.cdda_paused);
        /* Let the machine observe the stopped stream and reset sector phase. */
        assert(psx_machine_advance_system_cycles(&machine, 1u));
        psx_cdrom_advance_cycles(
            &machine.cdrom, PSX_CDROM_PAUSE_NORMAL_CYCLES);
        assert(machine.cdrom.pending_command == 0u);
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x03u));
        assert(machine.cdrom.cdda_play_active &&
               !machine.cdrom.cdda_paused);
        assert(machine.cdrom.cdda_pcm_index == 100u);

        assert(psx_machine_advance_system_cycles(
            &machine, (PSX_CDROM_CDDA_SECTOR_FRAMES - 100u) * 768u - 1u));
        assert(machine.cdrom.cdda_play_active);
        assert(machine.cdrom.current_disc_lba_valid);
        assert(machine.cdrom.current_disc_lba == 1u);
        assert(machine.cdrom.cdda_pcm_index == 0u);

        /* The newly loaded second sector must traverse the real CDDA -> SPU
         * path as a complete 588-frame block, not merely update the LBA. */
        for (size_t byte = 2u * 2352u / 2u; byte < sizeof(cdda_image);
             byte += 4u) {
            cdda_image[byte] = 0x00u;
            cdda_image[byte + 1u] = 0x10u; /* +4096, little-endian */
            cdda_image[byte + 2u] = 0x00u;
            cdda_image[byte + 3u] = 0xf0u; /* -4096, little-endian */
        }
        /* Discard the first sector queued by the pause/resume timing test.
         * The next assertions must observe only the remounted track. */
        assert(psx_machine_read_audio(
            &machine, second_sector_output,
            PSX_CDROM_CDDA_SECTOR_FRAMES) ==
               PSX_CDROM_CDDA_SECTOR_FRAMES);
        /* Remount at INDEX 01 of sector 1 to test its real PCM payload. */
        assert(psx_cdrom_mount_cue(&machine.cdrom,
                                   cdda_second_sector_cue,
                                   sizeof(cdda_second_sector_cue) - 1u,
                                   cdda_image, sizeof(cdda_image)));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 2u, 0x01u));
        assert(psx_cdrom_write8(&machine.cdrom,
                                PSX_CDROM_BASE_ADDR + 1u, 0x03u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_CD_AUDIO_ENABLE));
        assert(psx_machine_advance_system_cycles(
            &machine, PSX_CDROM_CDDA_SECTOR_FRAMES * 768u));
        /* The clocked machine consumes the whole sector, then reaches
         * the end of the one-sector CUE track and stops playback. */
        assert(!machine.cdrom.cdda_play_active);
        assert(machine.cdrom.cdda_pcm_index == 0u);
        assert(psx_machine_read_audio(
            &machine, second_sector_output,
            PSX_CDROM_CDDA_SECTOR_FRAMES) ==
               PSX_CDROM_CDDA_SECTOR_FRAMES);
        for (size_t frame = 0u;
             frame < PSX_CDROM_CDDA_SECTOR_FRAMES; ++frame) {
            assert(second_sector_output[
                frame * PSX_AUDIO_CHANNEL_COUNT] > 3500);
            assert(second_sector_output[
                frame * PSX_AUDIO_CHANNEL_COUNT + 1u] < -3500);
        }
        psx_machine_reset(&machine);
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
    /* Clear the latched source before testing unrelated synchronous faults. */
    psx_irq_set_line(&machine.irq, 2u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 2));
    psx_irq_write_mask(&machine.irq, 0u);
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);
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

    /* 37.8 kHz XA deadlines advance at the measured 896-cycle cadence. */
    {
        int16_t left[2] = {0, 0};
        int16_t right[2] = {0, 0};
        size_t frames = 0u;
        uint16_t rate = 0u;
        machine.cdrom.xa_audio_clock_rate_hz = 37800u;
        machine.cdrom.xa_pcm_sample_rate = 37800u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_pcm_left[0] = 789;
        machine.cdrom.xa_pcm_right[0] = -789;
        machine.cdrom.xa_pcm_left[1] = 987;
        machine.cdrom.xa_pcm_right[1] = -987;
        psx_cdrom_advance_xa_audio_cycles(&machine.cdrom, 895u);
        assert(machine.cdrom.xa_audio_due_frames == 0u);
        psx_cdrom_advance_xa_audio_cycles(&machine.cdrom, 1u);
        assert(machine.cdrom.xa_audio_due_frames == 1u);
        psx_cdrom_advance_xa_audio_cycles(&machine.cdrom, 896u);
        assert(machine.cdrom.xa_audio_due_frames == 2u);
        assert(psx_cdrom_read_xa_audio_timed(
            &machine.cdrom, left, right, 1u, &frames, &rate));
        assert(frames == 1u && rate == 37800u);
        assert(left[0] == 789 && right[0] == -789);
        assert(machine.cdrom.xa_audio_due_frames == 1u);
        assert(psx_cdrom_read_xa_audio_timed(
            &machine.cdrom, left + 1, right + 1, 1u, &frames, &rate));
        assert(frames == 1u && rate == 37800u);
        assert(left[1] == 987 && right[1] == -987);
        assert(machine.cdrom.xa_pcm_count == 0u);
    }
    psx_machine_reset(&machine);

    /* End-to-end XA path: timed 37.8 kHz stereo input is interpolated,
     * mixed by the SPU at 44.1 kHz, and exposed through the audio queue. */
    {
        int16_t output[4] = {0, 0, 0, 0};
        size_t queued = 0u;
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_CD_AUDIO_ENABLE));
        assert(psx_xa_resampler_init(&machine.xa_resampler, 37800u));
        machine.cdrom.xa_audio_clock_rate_hz = 37800u;
        machine.cdrom.xa_pcm_sample_rate = 37800u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_audio_due_frames = 2u;
        machine.cdrom.xa_pcm_left[0] = 1000;
        machine.cdrom.xa_pcm_right[0] = -1000;
        machine.cdrom.xa_pcm_left[1] = 3000;
        machine.cdrom.xa_pcm_right[1] = -3000;
        assert(psx_machine_render_audio(&machine, 2u, &queued));
        assert(queued == 2u);
        assert(machine.cdrom.xa_pcm_count == 0u);
        assert(psx_machine_read_audio(&machine, output, 2u) == 2u);
        assert(output[0] > 0 && output[1] < 0);
        assert(output[2] > output[0]);
        assert(output[3] < output[1]);
    }
    psx_machine_reset(&machine);

    /* The lower XA source rate must also produce a continuous 44.1 kHz
     * stream through the same CD-ROM -> resampler -> SPU path. */
    {
        int16_t output[8] = {0};
        size_t queued = 0u;
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_CD_AUDIO_ENABLE));
        assert(psx_xa_resampler_init(&machine.xa_resampler, 18900u));
        machine.cdrom.xa_audio_clock_rate_hz = 18900u;
        machine.cdrom.xa_pcm_sample_rate = 18900u;
        machine.cdrom.xa_pcm_count = 3u;
        machine.cdrom.xa_audio_due_frames = 3u;
        machine.cdrom.xa_pcm_left[0] = 1000;
        machine.cdrom.xa_pcm_right[0] = -1000;
        machine.cdrom.xa_pcm_left[1] = 3000;
        machine.cdrom.xa_pcm_right[1] = -3000;
        machine.cdrom.xa_pcm_left[2] = 5000;
        machine.cdrom.xa_pcm_right[2] = -5000;
        assert(psx_machine_render_audio(&machine, 4u, &queued));
        assert(queued == 4u);
        assert(machine.cdrom.xa_pcm_count == 0u);
        assert(psx_machine_read_audio(&machine, output, 4u) == 4u);
        assert(output[0] > 0 && output[1] < 0);
        assert(output[2] > output[0] && output[2] < output[4]);
        assert(output[4] > output[2] && output[4] < output[6]);
        assert(output[6] > output[4]);
        assert(output[1] == -output[0]);
        assert(output[3] == -output[2]);
        assert(output[5] == -output[4]);
        assert(output[7] == -output[6]);
    }
    psx_machine_reset(&machine);

    /* XA source-rate changes must cross the CD queue boundary and update
     * the machine resampler without mixing samples from unlike segments. */
    {
        int16_t output[20] = {0};
        size_t queued = 0u;
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_CD_AUDIO_ENABLE));
        machine.cdrom.xa_pcm_count = 8u;
        machine.cdrom.xa_audio_due_frames = 8u;
        machine.cdrom.xa_pcm_sample_rate = 18900u;
        machine.cdrom.xa_audio_clock_rate_hz = 18900u;
        machine.cdrom.xa_pcm_segment_count = 2u;
        machine.cdrom.xa_pcm_segments[0].frames = 4u;
        machine.cdrom.xa_pcm_segments[0].sample_rate_hz = 18900u;
        machine.cdrom.xa_pcm_segments[1].frames = 4u;
        machine.cdrom.xa_pcm_segments[1].sample_rate_hz = 37800u;
        for (size_t i = 0u; i < 8u; ++i) {
            machine.cdrom.xa_pcm_left[i] = (int16_t)(1000 + i * 500u);
            machine.cdrom.xa_pcm_right[i] =
                (int16_t)(-1000 - (int)i * 500);
        }
        assert(psx_xa_resampler_init(&machine.xa_resampler, 18900u));
        assert(psx_machine_render_audio(&machine, 10u, &queued));
        assert(queued == 10u);
        assert(machine.xa_resampler.input_rate_hz == 37800u);
        assert(machine.cdrom.xa_pcm_segment_count == 1u);
        assert(machine.cdrom.xa_pcm_segments[
            machine.cdrom.xa_pcm_segment_head].sample_rate_hz == 37800u);
        assert(psx_machine_read_audio(&machine, output, 10u) == 10u);
        for (size_t i = 0u; i < 10u; ++i)
            assert(output[i * 2u] == -output[i * 2u + 1u]);
    }
    psx_machine_reset(&machine);

    /* DMA IRQ source 3 is delivered through the machine's IRQ controller
     * into the R3000A external-interrupt exception path. */
    {
        psx_machine_reset(&machine);
        machine.cpu.pc = 0x80000200u;
        machine.cpu.next_pc = 0x80000204u;
        psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 3u));
        machine.cop0_status = PSX_COP0_STATUS_IEC | PSX_COP0_CAUSE_IP2;
        psx_irq_set_line(&machine.irq, 3u, true);
        psx_machine_refresh_interrupts(&machine);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) != 0u);
        assert(psx_machine_interrupt_eligible(&machine));
        assert(psx_machine_step(&machine));
        assert(machine.cop0_epc == 0x80000200u);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
               ((uint32_t)PSX_EXCEPTION_INTERRUPT <<
                PSX_COP0_CAUSE_EXCCODE_SHIFT));
        assert(machine.cpu.pc == 0x80000080u);
        assert((machine.cop0_status & PSX_COP0_STATUS_IEC) == 0u);
        psx_irq_set_line(&machine.irq, 3u, false);
        psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 3u));
        psx_machine_refresh_interrupts(&machine);
        assert((machine.cop0_cause & PSX_COP0_CAUSE_IP2) == 0u);
    }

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
    assert(machine.cpu.memory_transaction.active);
    assert(machine.cpu.memory_transaction.remaining_cycles == 6u);
    interrupt_cycles_before = machine.elapsed_system_cycles;
    assert(psx_machine_step(&machine));
    assert(machine.elapsed_system_cycles == interrupt_cycles_before + 6u);
    assert(!machine.cpu.memory_transaction.active);
    assert(machine.cpu.memory_transaction.remaining_cycles == 0u);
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
    assert(machine.cpu.memory_transaction.active);
    assert(machine.cpu.memory_transaction.remaining_cycles == 6u);
    interrupt_cycles_before = machine.elapsed_system_cycles;
    assert(psx_machine_step(&machine)); /* target ADDI overflows */
    assert(machine.elapsed_system_cycles == interrupt_cycles_before + 6u);
    assert(!machine.cpu.memory_transaction.active);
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

    /* End-to-end SPU voice -> machine clock -> stereo PCM queue. */
    {
        static const uint8_t adpcm_block[PSX_SPU_ADPCM_BLOCK_BYTES] = {
            0x00u, 0x07u, 0x10u, 0x53u, 0x76u, 0x67u, 0x35u, 0x01u,
            0xdfu, 0xabu, 0x89u, 0x98u, 0xbau, 0xfdu, 0x10u, 0x35u
        };
        int16_t pcm[64u * PSX_AUDIO_CHANNEL_COUNT];
        bool left_nonzero = false;
        bool right_nonzero = false;
        bool stereo_difference = false;
        psx_machine_reset(&machine);
        memcpy(&machine.spu.ram[0x1000u], adpcm_block,
               sizeof(adpcm_block));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + 0x000u,
                               0x3fffu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + 0x002u,
                               0x1fffu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + 0x004u,
                               0x1000u));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + 0x006u,
                               0x0200u));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + 0x008u,
                               0x000fu));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR + 0x00au,
                               0x0000u));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_CONTROL_OFFSET, 0x8000u));
        assert(psx_spu_write16(&machine.spu, PSX_SPU_BASE_ADDR +
                               PSX_SPU_KEY_ON_LOW_OFFSET, 0x0001u));
        assert(psx_spu_active_voice_mask(&machine.spu) == 1u);
        assert(psx_machine_advance_system_cycles(&machine, 768u * 64u));
        assert(machine.audio_output.frame_count == 64u);
        assert(psx_machine_read_audio(&machine, pcm, 64u) == 64u);
        for (size_t i = 0u; i < 64u; ++i) {
            if (pcm[i * 2u] != 0) left_nonzero = true;
            if (pcm[i * 2u + 1u] != 0) right_nonzero = true;
            if (pcm[i * 2u] != pcm[i * 2u + 1u])
                stereo_difference = true;
        }
        assert(left_nonzero && right_nonzero && stereo_difference);
    }

    /* An XA underrun must discard an incomplete interpolation pair.
       The next same-rate sector must start from its own first sample. */
    {
        int16_t output[2] = {0, 0};
        size_t queued = 0u;
        psx_machine_reset(&machine);
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x0080u));
        assert(psx_spu_write16(&machine.spu,
            PSX_SPU_BASE_ADDR + PSX_SPU_CONTROL_OFFSET,
            PSX_SPU_CD_AUDIO_ENABLE));
        assert(psx_xa_resampler_init(&machine.xa_resampler, 37800u));
        machine.cdrom.xa_audio_clock_rate_hz = 37800u;
        machine.cdrom.xa_pcm_sample_rate = 37800u;
        machine.cdrom.xa_pcm_count = 1u;
        machine.cdrom.xa_audio_due_frames = 1u;
        machine.cdrom.xa_pcm_left[0] = 30000;
        machine.cdrom.xa_pcm_right[0] = -30000;
        assert(psx_machine_render_audio(&machine, 1u, &queued));
        assert(queued == 1u);
        assert(psx_machine_read_audio(&machine, output, 1u) == 1u);
        assert(output[0] == 0 && output[1] == 0);
        assert(!machine.xa_resampler.have_previous);
        assert(!machine.xa_resampler.have_next);

        machine.cdrom.xa_pcm_head = 0u;
        machine.cdrom.xa_pcm_count = 2u;
        machine.cdrom.xa_pcm_sample_rate = 37800u;
        machine.cdrom.xa_audio_due_frames = 2u;
        machine.cdrom.xa_pcm_left[0] = -4000;
        machine.cdrom.xa_pcm_right[0] = 4000;
        machine.cdrom.xa_pcm_left[1] = -2000;
        machine.cdrom.xa_pcm_right[1] = 2000;
        assert(psx_machine_render_audio(&machine, 1u, &queued));
        assert(queued == 1u);
        assert(psx_machine_read_audio(&machine, output, 1u) == 1u);
        assert(output[0] < 0 && output[1] > 0);
    }

    free(gpu_vram);
    free(bios);
    free(ram);
    puts("DreamPSX machine-state tests: OK");
    return 0;
}

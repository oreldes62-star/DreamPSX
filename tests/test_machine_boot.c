#include "dreampsx/machine.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static bool raw_disc_read(void *context, size_t offset, uint8_t *destination, size_t size) {
 const uint8_t *bytes=(const uint8_t *)context;
 if(!bytes || !destination || offset > 25u*2352u || size > 25u*2352u-offset) return false;
 memcpy(destination,bytes+offset,size); return true;
}
static void put32(uint8_t *p,uint32_t v) {
 p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8u); p[2]=(uint8_t)(v>>16u); p[3]=(uint8_t)(v>>24u);
}
static void put_both32(uint8_t *p,uint32_t v) {
 put32(p,v); p[4]=(uint8_t)(v>>24u); p[5]=(uint8_t)(v>>16u); p[6]=(uint8_t)(v>>8u); p[7]=(uint8_t)v;
}
static uint8_t *record(uint8_t *p,uint32_t lba,uint32_t size,uint8_t flags,const uint8_t *name,uint8_t n) {
 uint8_t len=(uint8_t)(33u+n+((n&1u)==0u)); memset(p,0,len); p[0]=len;
 put_both32(p+2u,lba); put_both32(p+10u,size); p[25]=flags; p[28]=1u; p[31]=1u; p[32]=n; memcpy(p+33u,name,n); return p+len;
}
int main(void) {
 static uint8_t iso_image[25u*PSX_ISO9660_SECTOR_SIZE];
 static uint8_t raw_disc[25u*2352u];
 static const char cue[] = "FILE \"boot.bin\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n";
 static uint8_t ram[PSX_RAM_SIZE], reader_ram[PSX_RAM_SIZE], bios[PSX_BIOS_SIZE];
 static uint16_t vram[1024u*512u], reader_vram[1024u*512u];
 PsxMachine machine, reader_machine; PsxBootConfig config;
 PsxDiscImage reader_disc;
 uint8_t sector_data[PSX_DISC_SECTOR_DATA_SIZE];
 const uint8_t dot=0u,dotdot=1u,cnf_name[]="SYSTEM.CNF;1",dir_name[]="GAME",exe_name[]="SLUS_123.45;1";
 const char cnf[]="BOOT = cdrom:\\GAME\\SLUS_123.45;1\r\n";
 uint8_t *pvd=iso_image+16u*2048u,*root=iso_image+20u*2048u,*game=iso_image+21u*2048u,*exe=iso_image+23u*2048u,*p;
 iso_image[0]=0x12u; iso_image[1]=0x34u; iso_image[2]=0x56u; iso_image[3]=0x78u;
 iso_image[PSX_ISO9660_SECTOR_SIZE+0u]=0xefu;
 iso_image[PSX_ISO9660_SECTOR_SIZE+1u]=0xcdu;
 iso_image[PSX_ISO9660_SECTOR_SIZE+2u]=0xabu;
 iso_image[PSX_ISO9660_SECTOR_SIZE+3u]=0x89u;
 iso_image[2u*PSX_ISO9660_SECTOR_SIZE+0u]=0x67u;
 iso_image[2u*PSX_ISO9660_SECTOR_SIZE+1u]=0x45u;
 iso_image[2u*PSX_ISO9660_SECTOR_SIZE+2u]=0x23u;
 iso_image[2u*PSX_ISO9660_SECTOR_SIZE+3u]=0x01u;
 pvd[0]=1u; memcpy(pvd+1u,"CD001",5u); pvd[6]=1u; put_both32(pvd+80u,25u);
 (void)record(pvd+156u,20u,2048u,2u,&dot,1u);
 record(root,20u,2048u,2u,&dot,1u);
 p=record(root+34u,20u,2048u,2u,&dotdot,1u);
 p=record(p,22u,sizeof(cnf)-1u,0u,cnf_name,sizeof(cnf_name)-1u);
 (void)record(p,21u,2048u,2u,dir_name,sizeof(dir_name)-1u);
 record(game,21u,2048u,2u,&dot,1u);
 p=record(game+34u,20u,2048u,2u,&dotdot,1u);
 (void)record(p,23u,PSX_EXE_HEADER_SIZE+4u,0u,exe_name,sizeof(exe_name)-1u);
 memcpy(iso_image+22u*2048u,cnf,sizeof(cnf)-1u);
 memcpy(exe,"PS-X EXE",8u); put32(exe+0x10u,0x80010000u);
 put32(exe+0x14u,0x80018000u); put32(exe+0x18u,0x80010000u);
 put32(exe+0x1cu,4u); put32(exe+0x30u,0x801fff00u); put32(exe+0x34u,0x100u);
 put32(exe+PSX_EXE_HEADER_SIZE,0x2402002au); /* addiu v0, zero, 42 */
 /* Wrap every ISO user-data sector in a raw MODE1/2352 sector. */
 for (unsigned sector = 0u; sector < 25u; ++sector) {
  uint8_t *raw = raw_disc + (size_t)sector * 2352u;
  memset(raw, 0, 2352u);
  for (unsigned sync = 1u; sync <= 10u; ++sync) raw[sync] = 0xffu;
  raw[15] = 1u;
  memcpy(raw + 16u, iso_image + (size_t)sector * PSX_ISO9660_SECTOR_SIZE,
         PSX_ISO9660_SECTOR_SIZE);
 }
 /* Synthetic BIOS program: exercise I_MASK through CPU bus loads/stores. */
 put32(bios,0u,0x3c081f80u); /* lui t0, 0x1f80 */
 put32(bios,4u,0x35081074u); /* ori t0, t0, 0x1074 (I_MASK) */
 put32(bios,8u,0x24090004u); /* addiu t1, zero, 4 */
 put32(bios,12u,0xad090000u); /* sw t1, 0(t0) */
 put32(bios,16u,0x8d0a0000u); /* lw t2, 0(t0) */
 put32(bios,20u,0x3c0b8001u); /* lui t3, 0x8001 */
 put32(bios,24u,0xad6a0000u); /* sw t2, 0(t3) */
 /* BIOS-style Setloc command through the CD-ROM MMIO registers. */
 put32(bios,28u,0x3c081f80u); /* lui t0, 0x1f80 */
 put32(bios,32u,0x35081800u); /* ori t0, t0, 0x1800 */
 put32(bios,36u,0x24090000u); /* addiu t1, zero, 0 */
 put32(bios,40u,0xa1090000u); /* sb t1, 0(t0): select bank 0 */
 put32(bios,44u,0x24090000u); /* addiu t1, zero, 0 (minute) */
 put32(bios,48u,0xa1090002u); /* sb t1, 2(t0): parameter */
 put32(bios,52u,0x24090002u); /* addiu t1, zero, 2 (second) */
 put32(bios,56u,0xa1090002u); /* sb t1, 2(t0): parameter */
 put32(bios,60u,0x24090000u); /* addiu t1, zero, 0 (frame) */
 put32(bios,64u,0xa1090002u); /* sb t1, 2(t0): parameter */
 put32(bios,68u,0x24090002u); /* addiu t1, zero, 2 (Setloc) */
 put32(bios,72u,0xa1090001u); /* sb t1, 1(t0): issue command */

 /* BIOS starts SeekL at the Setloc address before preparing DMA3. */
 put32(bios,84u,0x24090015u); /* addiu t1, zero, 0x15 (SeekL) */
 put32(bios,88u,0xa1090001u); /* sb t1, 1(t0): issue SeekL */
 /* BIOS programs DMA3 for a two-sector CD-ROM transfer. */
 put32(bios,76u,0x24090080u); /* addiu t1, zero, BFRD */
 put32(bios,80u,0xa1090003u); /* sb t1, 3(t0): request CD data buffer */
 put32(bios,92u,0x3c081f80u); /* lui t0, 0x1f80 */
 put32(bios,96u,0x350810f0u); /* ori t0, t0, 0x10f0 (DPCR) */
 put32(bios,100u,0x34098000u); /* ori t1, zero, 0x8000 (enable DMA3) */
 put32(bios,104u,0xad090000u); /* sw t1, 0(t0): DPCR */
 put32(bios,108u,0x25080004u); /* addiu t0, t0, 4: DICR */
 put32(bios,112u,0x3c090088u); /* lui t1, 0x0088: master + DMA3 IRQ */
 put32(bios,116u,0xad090000u); /* sw t1, 0(t0): enable DMA3 IRQ */
 put32(bios,120u,0x2508ffbcu); /* addiu t0, t0, -68: DMA3 regs */
 put32(bios,124u,0x34092000u); /* ori t1, zero, 0x2000 (RAM destination) */
 put32(bios,128u,0xad090000u); /* sw t1, 0(t0): MADR */
 put32(bios,132u,0x24090400u); /* addiu t1, zero, 1024 words */
 put32(bios,136u,0xad090004u); /* sw t1, 4(t0): BCR */
 put32(bios,140u,0x3c091100u); /* lui t1, 0x1100 */
 put32(bios,144u,0xad090008u); /* sw t1, 8(t0): CHCR start + trigger */
 /* BIOS issues ReadN after Setloc has completed. */
 put32(bios,148u,0x3c081f80u); /* lui t0, 0x1f80 */
 put32(bios,152u,0x35081800u); /* ori t0, t0, 0x1800 */
 put32(bios,156u,0xa1000000u); /* sb zero, 0(t0): select bank 0 */
 put32(bios,160u,0x24090006u); /* addiu t1, zero, 6 (ReadN) */
 put32(bios,164u,0xa1090001u); /* sb t1, 1(t0): issue ReadN */
 /* BIOS enables CD-ROM IRQs, samples the latched causes, and acknowledges
    both the CD-ROM source and the interrupt-controller line. */
 put32(bios,168u,0x3c081f80u); /* lui t0, 0x1f80 */
 put32(bios,172u,0x35081800u); /* ori t0, t0, 0x1800 */
 put32(bios,176u,0x24090001u); /* addiu t1, zero, 1: bank 1 */
 put32(bios,180u,0xa1090000u); /* sb t1, 0(t0): select bank 1 */
 put32(bios,184u,0x2409001eu); /* enable CD-ROM INT1..INT5 */
 put32(bios,188u,0xa1090002u); /* sb t1, 2(t0): interrupt enable */
 put32(bios,192u,0x910a0003u); /* lbu t2, 3(t0): read IRQ flags */
 put32(bios,196u,0x3c0b8001u); /* lui t3, 0x8001 */
 put32(bios,200u,0xad6a0004u); /* sw t2, 4(t3): preserve sampled flags */
 put32(bios,204u,0x24090001u); /* addiu t1, zero, 1: select bank 1 */
 put32(bios,208u,0xa1090000u); /* sb t1, 0(t0): select HCLRCTL bank */
 put32(bios,212u,0xa10a0003u); /* sb t2, 3(t0): acknowledge CD-ROM flags */
 put32(bios,216u,0x3c081f80u); /* lui t0, 0x1f80 */
 put32(bios,220u,0x35081070u); /* ori t0, t0, 0x1070: I_STAT */
 put32(bios,224u,0x2409fffbu); /* addiu t1, zero, -5: W0C IRQ2 in I_STAT */
 put32(bios,228u,0xad090000u); /* sw t1, 0(t0): acknowledge I_STAT */

 assert(psx_machine_init(&machine,ram,sizeof(ram),bios,sizeof(bios),vram,1024u*512u));
 assert(psx_machine_boot_from_cue(&machine,cue,sizeof(cue)-1u,
                                  raw_disc,sizeof(raw_disc),&config));
 assert(machine.cdrom.disc.mounted && machine.cdrom.iso_data==NULL);
 assert(machine.cdrom.disc.source==raw_disc &&
        machine.cdrom.disc.sector_count==25u);
 assert(strcmp(config.boot_path,"/GAME/SLUS_123.45;1")==0);
 assert(machine.cpu.pc==0x80010000u && machine.cpu.next_pc==0x80010004u);
 assert(psx_cpu_read_gpr(&machine.cpu,28u)==0x80018000u);
 assert(psx_cpu_read_gpr(&machine.cpu,29u)==0x80200000u);
 assert(psx_machine_step(&machine));
 assert(psx_cpu_read_gpr(&machine.cpu,2u)==42u);
 assert(machine.cpu.pc==0x80010004u);
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR,0u));
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR+2u,0x00u));
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR+2u,0x02u));
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR+2u,0x00u));
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR+1u,0x02u));
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR+1u,0x06u));
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR,0u));
 assert(psx_cdrom_write8(&machine.cdrom,PSX_CDROM_BASE_ADDR+3u,0x80u));
 { uint32_t sector_word=0u;
   assert(psx_cdrom_read_data32(&machine.cdrom,&sector_word));
   assert(sector_word==0x78563412u);
 }
 /* Repeat the same complete boot through a file-style random-access reader.
    This is the path used by the KallistiOS VFS CUE adapter. */
 assert(psx_disc_mount_reader(&reader_disc,sizeof(raw_disc),PSX_DISC_MODE1_2352,
                              raw_disc_read,raw_disc));
 assert(psx_machine_init(&reader_machine,reader_ram,sizeof(reader_ram),bios,sizeof(bios),
                         reader_vram,1024u*512u));
 assert(psx_machine_boot_from_disc_image(&reader_machine,&reader_disc,&config));
 assert(reader_machine.cdrom.disc.mounted);
 assert(reader_machine.cdrom.disc.source==NULL);
 assert(reader_machine.cdrom.disc.read_at==raw_disc_read);
 assert(reader_machine.cpu.pc==0x80010000u);
 assert(psx_machine_step(&reader_machine));
 assert(psx_cpu_read_gpr(&reader_machine.cpu,2u)==42u);
 assert(psx_disc_read_sector(&reader_machine.cdrom.disc,0u,sector_data));
 assert(sector_data[0]==0x12u && sector_data[1]==0x34u &&
        sector_data[2]==0x56u && sector_data[3]==0x78u);
 /* Genuine BIOS-led startup mounts the same reader but leaves the CPU at
    the hardware reset vector instead of loading SYSTEM.CNF's PS-X EXE. */
 psx_machine_reset(&reader_machine);
 /* Mounting media for a BIOS-led boot must not initialize or redirect the
    guest CPU: preserve general registers and COP0 state as well as the reset
    vector. This catches accidental reuse of the direct PS-X EXE loader.
 */
 psx_cpu_write_gpr(&reader_machine.cpu, 8u, 0x13579bdfu);
 reader_machine.cpu.hi = 0x2468ace0u;
 reader_machine.cpu.lo = 0x0badc0deu;
 reader_machine.cop0_status = 0x00000401u;
 reader_machine.cop0_cause = 0x00000080u;
 reader_machine.cop0_epc = 0x80001234u;
 assert(psx_machine_mount_disc_image(&reader_machine,&reader_disc));
 assert(reader_machine.cdrom.disc.mounted);
 assert(reader_machine.cpu.pc==PSX_CPU_RESET_PC);
 assert(reader_machine.cpu.next_pc==PSX_CPU_RESET_PC+4u);
 assert(psx_cpu_read_gpr(&reader_machine.cpu,8u)==0x13579bdfu);
 assert(reader_machine.cpu.hi==0x2468ace0u);
 assert(reader_machine.cpu.lo==0x0badc0deu);
 assert(reader_machine.cop0_status==0x00000401u);
 assert(reader_machine.cop0_cause==0x00000080u);
 assert(reader_machine.cop0_epc==0x80001234u);
 /* A rejected media descriptor must not unmount or partially replace the
    already mounted disc. The BIOS must still be able to read its original
    media after a failed mount attempt.
 */
 {
   PsxDiscImage invalid_disc = reader_disc;
   invalid_disc.source = NULL;
   invalid_disc.read_at = NULL;
   assert(!psx_machine_mount_disc_image(&reader_machine, &invalid_disc));
   assert(reader_machine.cdrom.disc.mounted);
   assert(reader_machine.cdrom.disc.read_at == raw_disc_read);
   assert(reader_machine.cdrom.disc.read_context == raw_disc);
   assert(reader_machine.cdrom.disc.sector_count == 25u);
   assert(psx_disc_read_sector(&reader_machine.cdrom.disc, 0u,
                               sector_data));
   assert(sector_data[0] == 0x12u && sector_data[3] == 0x78u);

   /* A rejected mount must not disturb an already asserted CD-ROM IRQ
      source or its latched I_STAT bit. */
   reader_machine.cdrom.interrupt_enable = 0x01u;
   reader_machine.cdrom.interrupt_flags = 0x01u;
   psx_machine_refresh_interrupts(&reader_machine);
   assert((reader_machine.irq.source_level & 0x0004u) != 0u);
   assert((psx_irq_read_stat(&reader_machine.irq) & 0x0004u) != 0u);
   assert(!psx_machine_mount_disc_image(&reader_machine, &invalid_disc));
   assert((reader_machine.irq.source_level & 0x0004u) != 0u);
   assert((psx_irq_read_stat(&reader_machine.irq) & 0x0004u) != 0u);
   reader_machine.cdrom.interrupt_flags = 0u;
   reader_machine.cdrom.interrupt_enable = 0u;
   psx_machine_refresh_interrupts(&reader_machine);
   assert((reader_machine.irq.source_level & 0x0004u) == 0u);
   assert((psx_irq_read_stat(&reader_machine.irq) & 0x0004u) != 0u);
   assert(psx_bus_write16(&reader_machine.bus, PSX_IRQ_STAT_ADDR,
                          (uint16_t)~0x0004u));
   assert((psx_irq_read_stat(&reader_machine.irq) & 0x0004u) == 0u);
 }
 { uint32_t reset_instruction=0u;
   assert(psx_bus_read32(&reader_machine.bus,PSX_CPU_RESET_PC,&reset_instruction));
   assert(reset_instruction==0x3c081f80u);
 }
 /* Execute the synthetic BIOS stub through the real CPU and MMIO bus. */
 /* Let the BIOS-issued Setloc seek finish before ReadN. */
 for (unsigned step=0u; step<23u; ++step)
   assert(psx_machine_step(&reader_machine));
 assert(reader_machine.cdrom.pending_command==0x15u);
 assert(psx_machine_advance_system_cycles(
     &reader_machine, PSX_CDROM_SEEK_APPROX_CYCLES));
 assert(reader_machine.cdrom.pending_command==0u);
 for (unsigned step=0u; step<19u; ++step)
   assert(psx_machine_step(&reader_machine));
 assert(reader_machine.cdrom.read_active);
 assert(psx_machine_advance_system_cycles(
     &reader_machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
 assert(reader_machine.dma.cdrom_words_transferred==512u);
 assert(reader_machine.dma.cdrom_words_remaining==512u);
 assert(reader_machine.dma.cdrom_request_active);
 assert((psx_irq_read_stat(&reader_machine.irq)&(1u<<3u))==0u);
 assert(psx_machine_advance_system_cycles(
     &reader_machine, PSX_CDROM_NORMAL_SPEED_SECTOR_CYCLES));
 assert(reader_machine.irq.mask==0x0004u);
 assert(reader_machine.dma.dpcr==0x00008000u);
 assert(reader_machine.dma.channel[3].madr==0x00002000u);
 assert(reader_machine.dma.channel[3].bcr==1024u);
 assert(reader_machine.dma.channel[3].chcr==0u);
 assert(reader_machine.cdrom.read_active);
 assert(reader_machine.dma.cdrom_words_transferred==1024u);
 assert(reader_machine.dma.cdrom_words_remaining==0u);
 assert(!reader_machine.dma.cdrom_request_active);
 assert((psx_dma_queued_mask(&reader_machine.dma)&(1u<<3u))==0u);
 { uint32_t first_word=0u, last_word=0u;
   assert(psx_memory_read32(&reader_machine.memory,0x2000u,&first_word));
   assert(psx_memory_read32(&reader_machine.memory,0x27fcu,&last_word));
   assert(first_word==0x89abcdefu);
   assert(psx_memory_read32(&reader_machine.memory,0x2800u,&last_word));
   assert(last_word==0x01234567u);
   assert(psx_memory_read32(&reader_machine.memory,0x2ffcu,&last_word));
   assert(last_word==0u);
   assert((psx_irq_read_stat(&reader_machine.irq)&(1u<<3u))!=0u);
 }
 /* Resume BIOS execution: sample and acknowledge the CD-ROM source first. */
 for (unsigned step=0u; step<12u; ++step)
   assert(psx_machine_step(&reader_machine));
 { uint32_t sampled_flags=0u;
   assert(psx_memory_read32(&reader_machine.memory,0x10004u,&sampled_flags));
   assert(sampled_flags==0x000000e6u);
   assert(reader_machine.cdrom.interrupt_enable==0x1eu);
   assert(reader_machine.cdrom.interrupt_flags==0u);
   assert(!psx_cdrom_irq_output(&reader_machine.cdrom));
   /* Dropping the device line does not erase the latched I_STAT request. */
   assert((psx_irq_read_stat(&reader_machine.irq)&0x0004u)!=0u);
 }
 /* I_STAT is write-zero-to-clear: BIOS writes ~IRQ2, not IRQ2 itself. */
 for (unsigned step=0u; step<4u; ++step)
   assert(psx_machine_step(&reader_machine));
 assert((psx_irq_read_stat(&reader_machine.irq)&0x0004u)==0u);
 assert(psx_cpu_read_gpr(&reader_machine.cpu,10u)==0x0004u);
 { uint32_t bios_result=0u;
   uint16_t irq_status=0u;
   assert(psx_bus_read32(&reader_machine.bus,0x80010000u,&bios_result));
   assert(bios_result==0x0004u);
   assert((reader_machine.irq.pending & 0x0004u)==0u);
   assert(psx_bus_read16(&reader_machine.bus,PSX_IRQ_STAT_ADDR,&irq_status));
   assert((irq_status & 0x0004u)==0u);
 }
 puts("machine CUE and random-access file-backed boot tests: OK");
 return 0;
}

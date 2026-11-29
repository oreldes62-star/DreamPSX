#include "dreampsx/cop0.h"
#include "dreampsx/cop0_irq.h"
#include "dreampsx/machine.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>

int main(void)
{
    PsxMachine machine;
    uint8_t *ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *vram = (uint16_t *)calloc(
        PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    assert(ram && bios && vram);
    assert(psx_machine_init(&machine, ram, PSX_RAM_SIZE, bios,
                            PSX_BIOS_SIZE, vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));

    /* Software interrupt IP0 is independent of the external IRQ controller.
     * Refreshing device IRQs must preserve it and the unrelated Cause bits. */
    machine.cpu.pc = 0x80001000u;
    machine.cpu.next_pc = 0x80001004u;
    machine.cop0_status = PSX_COP0_STATUS_IEC | (1u << 8u);
    machine.cop0_cause = 0x80000000u | (1u << 8u);
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & (1u << 8u)) != 0u);
    assert(psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x80001000u);
    assert(machine.cpu.pc == 0x80000080u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) == 0u);
    assert((machine.cop0_cause & 0x80000100u) == 0x80000100u);

    /* A pending IP1 is ignored while IM1 is clear, then accepted as soon
     * as its Status mask is enabled. */
    machine.cpu.pc = 0x80002000u;
    machine.cpu.next_pc = 0x80002004u;
    machine.cop0_status = PSX_COP0_STATUS_IEC;
    machine.cop0_cause = (1u << 9u);
    psx_machine_refresh_interrupts(&machine);
    assert(!psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine));
    assert(machine.cpu.pc == 0x80002004u);
    machine.cop0_status |= (1u << 9u);
    assert(psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x80002004u);
    assert(machine.cpu.pc == 0x80000080u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) == 0u);
    assert((machine.cop0_cause & (1u << 9u)) != 0u);

    /* Software IP0 and external device IP2 may be pending together.
     * Clearing one source must not erase the other, and RFE must expose the
     * still-pending hardware request after the first exception. */
    psx_machine_reset(&machine);
    assert(psx_bus_write32(&machine.bus, 0x80u, 0x40886800u)); /* MTC0 t0,Cause */
    assert(psx_bus_write32(&machine.bus, 0x84u, 0x42000010u)); /* RFE */
    psx_irq_write_mask(&machine.irq, (uint16_t)(1u << 1u));
    psx_irq_set_line(&machine.irq, 1u, true);
    machine.cpu.pc = 0x80003000u;
    machine.cpu.next_pc = 0x80003004u;
    machine.cop0_status = PSX_COP0_STATUS_IEC | (1u << 8u) | (1u << 10u);
    machine.cop0_cause = (1u << 8u);
    psx_cpu_write_gpr(&machine.cpu, 8u, (1u << 10u)); /* preserve IP2 only */
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & ((1u << 8u) | (1u << 10u))) ==
           ((1u << 8u) | (1u << 10u)));
    assert(psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x80003000u);
    assert(machine.cpu.pc == 0x80000080u);
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) == 0u);
    assert((machine.cop0_cause & ((1u << 8u) | (1u << 10u))) ==
           ((1u << 8u) | (1u << 10u)));

    /* MTC0 Cause clears software IP0 while preserving hardware IP2. */
    assert(psx_machine_step(&machine)); /* MTC0 t0,Cause */
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & (1u << 8u)) == 0u);
    assert((machine.cop0_cause & (1u << 10u)) != 0u);
    assert(psx_machine_step(&machine)); /* RFE restores IEc */
    assert((machine.cop0_status & PSX_COP0_STATUS_IEC) != 0u);
    assert(psx_machine_step(&machine)); /* pending IP2 is re-delivered */
    assert(machine.cop0_epc == 0x80000088u);
    assert(machine.cpu.pc == 0x80000080u);
    assert((machine.cop0_cause & (1u << 10u)) != 0u);

    /* Drop the external line and acknowledge its latched I_STAT bit. */
    psx_irq_set_line(&machine.irq, 1u, false);
    psx_irq_write_stat(&machine.irq, (uint16_t)~(1u << 1u));
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & (1u << 10u)) == 0u);
    assert(!psx_machine_interrupt_eligible(&machine));

    /* A software IRQ raised after a taken branch must wait for its delay
     * slot, then be accepted at the following instruction boundary. */
    psx_machine_reset(&machine);
    assert(psx_bus_write32(&machine.bus, 0u, 0x10000001u)); /* BEQ zero,zero,+1 */
    assert(psx_bus_write32(&machine.bus, 4u, 0x24090007u)); /* ADDIU t1,zero,7 */
    assert(psx_bus_write32(&machine.bus, 8u, 0x240a0009u)); /* ADDIU t2,zero,9 */
    machine.cpu.pc = 0u;
    machine.cpu.next_pc = 4u;
    machine.cop0_status = PSX_COP0_STATUS_IEC;
    assert(psx_machine_step(&machine));
    assert(machine.cpu.delay_slot_pending);
    assert(machine.cpu.pc == 4u && machine.cpu.next_pc == 8u);
    machine.cop0_cause |= (1u << 8u);
    machine.cop0_status |= (1u << 8u);
    psx_machine_refresh_interrupts(&machine);
    assert(psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine)); /* IP0 waits for delay slot */
    assert(!machine.cpu.delay_slot_pending);
    assert(psx_cpu_read_gpr(&machine.cpu, 9u) == 7u);
    assert(machine.cpu.pc == 8u && machine.cpu.next_pc == 12u);
    assert(psx_machine_step(&machine)); /* IRQ at next boundary */
    assert(machine.cpu.pc == 0x80000080u);
    assert(machine.cop0_epc == 8u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_BD) == 0u);
    assert(psx_cpu_read_gpr(&machine.cpu, 10u) == 0u);

    /* MTC0 Status enables an already-pending software IRQ. It is accepted
     * only at the next instruction boundary, after MTC0 has retired. */
    psx_machine_reset(&machine);
    assert(psx_bus_write32(&machine.bus, 0u, 0x40886000u)); /* MTC0 t0,Status */
    assert(psx_bus_write32(&machine.bus, 4u, 0x240b0001u)); /* ADDIU t3,zero,1 */
    machine.cpu.pc = 0u;
    machine.cpu.next_pc = 4u;
    machine.cop0_cause = (1u << 8u);
    machine.cop0_status = 0u; /* pending, masked */
    psx_cpu_write_gpr(&machine.cpu, 8u, PSX_COP0_STATUS_IEC | (1u << 8u));
    assert(!psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine)); /* MTC0 enables IP0 */
    assert(machine.cpu.pc == 4u && machine.cpu.next_pc == 8u);
    assert(psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine)); /* interrupt before ADDIU */
    assert(machine.cpu.pc == 0x80000080u);
    assert(machine.cop0_epc == 4u);
    assert(psx_cpu_read_gpr(&machine.cpu, 11u) == 0u);

    /* MTC0 Cause can assert software IP1; the machine samples it at the
     * next instruction boundary, before the following instruction runs. */
    psx_machine_reset(&machine);
    assert(psx_bus_write32(&machine.bus, 0x100u, 0x40886800u)); /* MTC0 t0,Cause */
    assert(psx_bus_write32(&machine.bus, 0x104u, 0x240b000bu)); /* ADDIU t3,zero,11 */
    machine.cpu.pc = 0x100u;
    machine.cpu.next_pc = 0x104u;
    machine.cop0_status = PSX_COP0_STATUS_IEC | (1u << 9u);
    psx_cpu_write_gpr(&machine.cpu, 8u, (1u << 9u));
    assert(psx_machine_step(&machine));
    assert((machine.cop0_cause & (1u << 9u)) != 0u);
    assert(machine.cpu.pc == 0x104u && machine.cpu.next_pc == 0x108u);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x104u);
    assert(machine.cpu.pc == 0x80000080u);
    assert(psx_cpu_read_gpr(&machine.cpu, 11u) == 0u);

    /* MFC0 has the same one-instruction transfer delay as a load.
     * The immediately following instruction sees the old GPR value, while
     * the subsequent instruction sees the transferred Cause register. */
    psx_machine_reset(&machine);
    assert(psx_bus_write32(&machine.bus, 0x200u, 0x40086800u)); /* MFC0 t0,Cause */
    assert(psx_bus_write32(&machine.bus, 0x204u, 0x24090000u)); /* ADDIU t1,t0,0 */
    assert(psx_bus_write32(&machine.bus, 0x208u, 0x240a0000u)); /* ADDIU t2,t0,0 */
    machine.cpu.pc = 0x200u;
    machine.cpu.next_pc = 0x204u;
    machine.cop0_cause = 0x00000500u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x12345678u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x12345678u);
    assert(machine.cpu.load_delay_pending);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 9u) == 0x12345678u);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x00000500u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 10u) == 0x00000500u);

    /* PRId is the fixed R3000A processor identifier (2), and MFC0
     * must still deliver it through the normal delayed-transfer path. */
    psx_machine_reset(&machine);
    assert(psx_bus_write32(&machine.bus, 0x240u, 0x40087800u)); /* MFC0 t0,PRId */
    assert(psx_bus_write32(&machine.bus, 0x244u, 0x24090000u)); /* ADDIU t1,t0,0 */
    assert(psx_bus_write32(&machine.bus, 0x248u, 0x240a0000u)); /* ADDIU t2,t0,0 */
    machine.cpu.pc = 0x240u;
    machine.cpu.next_pc = 0x244u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0xabcdef01u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0xabcdef01u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 9u) == 0xabcdef01u);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == PSX_COP0_PRID_R3000A);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 10u) == PSX_COP0_PRID_R3000A);

    /* BadVAddr is readable through MFC0 with the same delayed-transfer
     * semantics as the other COP0 registers. A write to it is reserved. */
    psx_machine_reset(&machine);
    machine.cop0_badvaddr = 0xdeadbeefu;
    assert(psx_bus_write32(&machine.bus, 0x280u, 0x40084000u)); /* MFC0 t0,BadVAddr */
    assert(psx_bus_write32(&machine.bus, 0x284u, 0x24090000u)); /* ADDIU t1,t0,0 */
    assert(psx_bus_write32(&machine.bus, 0x288u, 0x240a0000u)); /* ADDIU t2,t0,0 */
    machine.cpu.pc = 0x280u;
    machine.cpu.next_pc = 0x284u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x12345678u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0x12345678u);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 9u) == 0x12345678u);
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 0xdeadbeefu);
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 10u) == 0xdeadbeefu);

    psx_machine_reset(&machine);
    machine.cop0_badvaddr = 0xdeadbeefu;
    assert(psx_bus_write32(&machine.bus, 0x2a0u, 0x40884000u)); /* MTC0 t0,BadVAddr */
    machine.cpu.pc = 0x2a0u;
    machine.cpu.next_pc = 0x2a4u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0x01020304u);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x2a0u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_RESERVED_INSTRUCTION);
    assert(machine.cop0_badvaddr == 0xdeadbeefu);
    assert(machine.cpu.pc == 0x80000080u);

    /* PRId is also read-only: MTC0 to register 15 must raise RI and
     * leave the fixed processor identifier unaffected. */
    psx_machine_reset(&machine);
    assert(psx_bus_write32(&machine.bus, 0x2c0u, 0x40887800u)); /* MTC0 t0,PRId */
    machine.cpu.pc = 0x2c0u;
    machine.cpu.next_pc = 0x2c4u;
    psx_cpu_write_gpr(&machine.cpu, 8u, 0xffffffffu);
    assert(psx_machine_step(&machine));
    assert(machine.cop0_epc == 0x2c0u);
    assert(((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) >>
            PSX_COP0_CAUSE_EXCCODE_SHIFT) == PSX_EXCEPTION_RESERVED_INSTRUCTION);
    assert(machine.cpu.pc == 0x80000080u);

    free(vram);
    free(bios);
    free(ram);
    return 0;
}

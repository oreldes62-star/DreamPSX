#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "dreampsx/cop0.h"
#include "dreampsx/machine.h"

int main(void)
{
    PsxMachine machine;
    uint8_t *ram = (uint8_t *)calloc(1u, PSX_RAM_SIZE);
    uint8_t *bios = (uint8_t *)calloc(1u, PSX_BIOS_SIZE);
    uint16_t *vram = (uint16_t *)calloc(
        PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT, sizeof(uint16_t));
    assert(ram && bios && vram);
    assert(psx_machine_init(&machine, ram, PSX_RAM_SIZE,
                            bios, PSX_BIOS_SIZE, vram,
                            PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));

    /* ADDIU t0, zero, 42: this instruction is the branch delay slot. */
    const uint32_t delay_slot_instruction = 0x2408002au;
    ram[0x100u] = (uint8_t)delay_slot_instruction;
    ram[0x101u] = (uint8_t)(delay_slot_instruction >> 8u);
    ram[0x102u] = (uint8_t)(delay_slot_instruction >> 16u);
    ram[0x103u] = (uint8_t)(delay_slot_instruction >> 24u);

    /* The device raises IRQ0, but the interrupt-controller mask is closed. */
    psx_irq_set_line(&machine.irq, 0u, true);
    machine.cop0_status = 1u | (1u << 10u);

    machine.cpu.pc = 0x100u;
    machine.cpu.next_pc = 0x104u;
    machine.cpu.delay_slot_pending = true;
    machine.cpu.delay_branch_pc = 0xfcu;

    /* With I_MASK closed, the request stays latched but cannot reach COP0. */
    psx_machine_refresh_interrupts(&machine);
    assert((psx_irq_read_stat(&machine.irq) & 1u) != 0u);
    assert((machine.cop0_cause & (1u << 10u)) == 0u);
    assert(!psx_machine_interrupt_eligible(&machine));

    /* Open I_MASK: the request reaches COP0, but delay-slot execution wins. */
    const uint64_t cycles_before_delay_slot = machine.elapsed_system_cycles;
    psx_irq_write_mask(&machine.irq, 1u);
    psx_machine_refresh_interrupts(&machine);
    assert((machine.cop0_cause & (1u << 10u)) != 0u);
    assert(psx_machine_interrupt_eligible(&machine));
    assert(psx_machine_step(&machine));
    assert(psx_cpu_read_gpr(&machine.cpu, 8u) == 42u);
    assert(machine.cpu.pc == 0x104u);
    assert(!machine.cpu.delay_slot_pending);
    assert(machine.elapsed_system_cycles == cycles_before_delay_slot + 1u);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) == 0u);

    /* At the next boundary the same pending IRQ is taken, with EPC at the
     * instruction following the completed delay slot (not the branch PC). */
    const uint64_t cycles_before_interrupt_entry = machine.elapsed_system_cycles;
    assert(psx_machine_step(&machine));
    /* Exception redirection occurs at the boundary; no instruction elapsed. */
    assert(machine.elapsed_system_cycles == cycles_before_interrupt_entry);
    assert((machine.cop0_cause & PSX_COP0_CAUSE_EXCCODE) ==
           PSX_EXCEPTION_INTERRUPT);
    assert(machine.cop0_epc == 0x104u);
    /* R3000A has no MIPS-II EXL bit: exception entry pushes IEc to IEp. */
    assert((machine.cop0_status & (1u << 2u)) != 0u); /* previous IE */
    assert((machine.cop0_status & 1u) == 0u); /* current IE cleared */

    free(vram);
    free(bios);
    free(ram);
    puts("DreamPSX machine interrupt delay-slot tests passed");
    return 0;
}

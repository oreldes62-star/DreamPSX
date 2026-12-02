#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "dreampsx/machine.h"

#define SIO0_DR 0x1f801040u
#define SIO0_SR 0x1f801044u
#define SIO0_CR 0x1f80104au

static uint8_t exchange(PsxMachine *machine, uint8_t sent)
{
    uint8_t received = 0u;
    uint32_t status = 0u;
    assert(psx_bus_write8(&machine->bus, SIO0_DR, sent));
    assert(machine->sio.transfer_pending);
    assert(psx_bus_read32(&machine->bus, SIO0_SR, &status));
    assert((status & 0x00000005u) == 0u);
    assert(psx_machine_advance_system_cycles(machine, 1087u));
    assert(machine->sio.transfer_pending);
    assert(psx_machine_advance_system_cycles(machine, 1u));
    assert(!machine->sio.transfer_pending);
    assert(psx_bus_read32(&machine->bus, SIO0_SR, &status));
    assert((status & 0x00000007u) == 0x00000007u);
    assert(psx_bus_read8(&machine->bus, SIO0_DR, &received));
    return received;
}

static void assert_controller_ack(PsxMachine *machine)
{
    uint32_t status = 0u;
    assert(machine->sio.irq_pending);
    assert(psx_bus_read32(&machine->bus, SIO0_SR, &status));
    assert((status & 0x00000280u) == 0x00000280u);
}

int main(void)
{
    static uint8_t ram[PSX_RAM_SIZE];
    static uint8_t bios[PSX_BIOS_SIZE];
    static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
    PsxMachine machine;
    uint32_t status = 0u;
    uint16_t value16 = 0u;

    assert(psx_machine_init(&machine, ram, sizeof(ram), bios, sizeof(bios),
                            vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));

    /* Hardware reset defaults: TX ready/empty, 8-bit mode, standard baud. */
    assert(psx_bus_read32(&machine.bus, SIO0_SR, &status));
    assert(status == 0x00000005u);
    assert(psx_bus_read16(&machine.bus, SIO0_DR + 0x0eu, &value16));
    assert(value16 == 0x0088u);
    assert(psx_bus_read16(&machine.bus, SIO0_CR - 2u, &value16));
    assert(value16 == 0x000du);

    /* A digital controller is active-low: Up pressed clears button bit 4. */
    psx_sio0_set_buttons(&machine.sio, 0xffefu);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0003u));

    assert(exchange(&machine, 0x01u) == 0xffu); /* Address: Hi-Z. */
    assert((psx_irq_read_stat(&machine.irq) & (1u << 7u)) != 0u);
    assert_controller_ack(&machine);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u)); /* ACK /ACK. */

    assert(exchange(&machine, 0x42u) == 0x41u); /* Digital pad ID low. */
    assert_controller_ack(&machine);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0x5au); /* Digital pad ID high. */
    assert(machine.sio.irq_pending);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0xefu); /* Button low byte. */
    assert(machine.sio.irq_pending);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0xffu); /* Button high byte. */
    assert((machine.sio.buttons & (1u << 4u)) == 0u);

    /* The final response byte does not generate another /ACK interrupt. */
    assert(!machine.sio.irq_pending);
    assert(!machine.sio.irq_event);
    assert(psx_bus_read32(&machine.bus, SIO0_SR, &status));
    assert((status & (1u << 7u)) == 0u);
    assert(psx_bus_read32(&machine.bus, SIO0_SR, &status));
    assert((status & (1u << 1u)) == 0u);

    /* DualShock analog polling returns ID 0x73, buttons, then four axes. */
    psx_sio0_set_analog_state(&machine.sio, true, 0x11u, 0x22u, 0x33u, 0x44u);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0001u));
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0003u));
    assert(exchange(&machine, 0x01u) == 0xffu);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x42u) == 0x73u);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0x5au);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0xefu);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0xffu);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0x11u);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0x22u);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0x33u);
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0013u));
    assert(exchange(&machine, 0x00u) == 0x44u);
    assert(!machine.sio.irq_pending);
    psx_sio0_set_analog_state(&machine.sio, false, 0x80u, 0x80u,
                              0x80u, 0x80u);

    /* Port 2 has no attached pad in this initial single-controller model. */
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0001u));
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x2003u));
    assert(exchange(&machine, 0x01u) == 0xffu);
    assert(!machine.sio.irq_event);

    /* Dropping DTR deselects the controller and clears any partial exchange. */
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0001u));
    assert(!machine.sio.selected);
    assert(machine.sio.protocol_phase == 0u);

    /* INTRST resets serial registers while preserving external pad buttons. */
    assert(psx_bus_write16(&machine.bus, SIO0_DR + 0x08u, 0xffffu));
    assert(psx_bus_write16(&machine.bus, SIO0_DR + 0x0eu, 0x1234u));
    assert(psx_bus_write16(&machine.bus, SIO0_CR, 0x0040u));
    assert(psx_bus_read16(&machine.bus, SIO0_DR + 0x08u, &value16));
    assert(value16 == 0x000du);
    assert(psx_bus_read16(&machine.bus, SIO0_DR + 0x0eu, &value16));
    assert(value16 == 0x0088u);
    assert(machine.sio.buttons == 0xffefu);
    assert(psx_bus_read32(&machine.bus, SIO0_SR, &status));
    assert(status == 0x00000005u);

    puts("SIO0 digital controller protocol tests passed");
    return 0;
}

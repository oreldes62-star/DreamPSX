# SIO0 digital controller foundation — milestone 4.55

## Delivered

- Added a dedicated SIO0 device mapped at `0x1F801040–0x1F80104F`.
- Implemented the data, status, mode, control and baud-rate register access paths.
- Added an eight-byte receive FIFO and TX-ready / RX-ready / TX-empty status bits.
- Implemented the initial standard digital-pad exchange:
  - address `01h`
  - read-buttons command `42h`
  - digital-pad ID `41h 5Ah`
  - active-low 16-bit button state
- Implemented DTR selection, first-port selection, controller deselection and SIO reset/acknowledge handling.
- Routed SIO0 /ACK events to interrupt-controller source 7.
- Added a host test for the serial exchange, button bit order, register defaults, port-2 absence and interrupt signaling.
- Connected Dreamcast Maple input to the PS1 pad bitfield in the Dreamcast diagnostic frontend:
  - D-pad -> PS1 directions
  - A/B/X/Y -> Cross/Circle/Square/Triangle
  - Start and C -> Start and Select
  - L/R triggers -> L2/R2
- The D-pad also moves the diagnostic square through real GP0 fill commands and PS1 VRAM scanout.

## Validation

The host CI run on commit `9b4d1d29a91a40ff762b63360978cea3006b74ca` passed all 51 tests, including split-cycle serial transfer completion and ACK status checks:
https://github.com/oreldes62-star/DreamPSX/actions/runs/46771541049

The Dreamcast cross-build for the earlier display-only commit `ae025caf1bc67607d1bf52673edf3beed1f36c33` succeeded. The cross-build including the timed SIO0 device and Maple input is being validated separately by GitHub Actions.

## Known limitations

This is an initial digital controller implementation, not a fully timed SIO model:

- Serial bytes now advance from the PS1 master clock using the SIO0 mode and baud reload; the default 8-bit byte at BR=0088h takes 1088 master-clock cycles.
- The /ACK DSR pulse is approximated as 68 master-clock cycles (about 2 microseconds); detailed edge/interrupt latency calibration remains outstanding.
- Only a standard digital pad on controller port 1 is implemented.
- Analog mode, DualShock configuration commands, rumble, memory cards, multitap and SIO1 are not implemented.
- The Dreamcast diagnostic input path is a frontend proof-of-integration; the full game boot path still needs BIOS/disc loading and an actual PS1 program loop.

## Next steps

1. Validate the SIO0-enabled Dreamcast cross-build and regenerate the diagnostic CDI.
2. Add cycle-based SIO0 transfer timing and more precise ACK/IRQ behavior.
3. Add analog-pad/DualShock mode and map Dreamcast analog sticks.
4. Implement the real emulator frontend loop: boot BIOS or PS-X EXE/disc, step the PS1 CPU, present GPU frames and render SPU audio.

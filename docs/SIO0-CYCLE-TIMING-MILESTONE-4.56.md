# Cycle-timed SIO0 and target controller smoke test — milestone 4.56

## Delivered

- SIO0 data writes now start a serial transfer rather than producing a reply immediately.
- Transfer duration is derived from the mode register, baud reload register and configured character length.
- With the reset defaults (mode 000Dh, baud 0088h), an 8-bit controller byte takes 1088 PS1 master-clock cycles.
- SIO0 status now reflects an active transfer: TX-ready and TX-empty clear while the byte is in flight, then RX-ready is asserted when the reply enters the receive FIFO.
- The controller /ACK signal is represented by an approximately 68-master-clock-cycle DSR pulse.
- IRQ source 7 is pulsed when an acknowledged byte completes; the SIO IRQ flag remains pending until control-register acknowledge.
- The machine's shared cycle scheduler advances SIO0 alongside GPU raster, timers, DMA and SPU audio.
- The host test splits the byte transfer into 1087 + 1 cycles to verify that completion does not occur early.
- The Dreamcast diagnostic application now runs a complete digital-pad transaction through the real PS1 bus:
  - controller address 01h
  - read command 42h
  - ID 41h / 5Ah
  - active-low button bytes
  - IRQ7 acknowledgement checks
- Maple input is mapped into the same SIO0 pad state, so Dreamcast controller buttons are available through the PS1 serial device.

## Validation

- Host CI on commit `38ed6791b2d780e687d8039e0b8bd5d290192910` passed all 51 tests:
  https://github.com/oreldes62-star/DreamPSX/actions/runs/46772000566
- The Dreamcast cross-build and CDI packaging succeeded on commit `3f7bbd332e36a19c6698650024cab58f69cad4c8`:
  https://github.com/oreldes62-star/DreamPSX/actions/runs/46772127385
- The generated archive contains the CDI, SH-4 ELF and static core library:
  https://github.com/oreldes62-star/DreamPSX/actions/runs/46772127385/artifacts/15551998413
- The CDI has not yet been launched in Flycast. A subsequent branch revision adds IRQ-state cleanup and controller hot-plug recovery; its fresh cross-build is in progress.

## Accuracy limits

The transfer is cycle-counted at byte granularity, not bit-edge granularity. The 68-cycle DSR pulse is an approximation of the documented minimum /ACK pulse. The model still lacks the hardware's two-byte transmit buffering, detailed ACK edge timing, analog-pad configuration, DualShock rumble, memory cards, multitap and SIO1.

## Next steps

1. Confirm the latest SH-4 cross-build and regenerate the diagnostic CDI with timed SIO0.
2. Run the CDI in Flycast and verify the on-target controller transaction, video output and AICA audio.
3. Extend the controller model with analog-pad/DualShock configuration and Dreamcast analog-stick mapping.
4. Connect SIO0 to the full BIOS/disc boot path and a continuous PS1 CPU/GPU/SPU execution loop.

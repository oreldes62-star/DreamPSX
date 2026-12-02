# Machine CPU shared-clock integration milestone 4.53

## Scope

Added a machine-level regression that executes a real R3000A instruction
through `psx_machine_step()` and checks that its measured CPU duration is
forwarded to the shared PS1 master-clock scheduler.

The test verifies the instruction result and PC update, compares the change in
`elapsed_system_cycles` with `psx_cpu_last_step_cycles()`, and checks that
the SPU cadence remainder advances by the same amount.

This guards the critical boundary between instruction execution and device
time: CPU instructions must not progress independently of the GPU, timers,
SIO0, CD-ROM, DMA, and SPU clocks.

## Validation

Automated host and Dreamcast builds are triggered by the commit. Results will
be recorded after the workflows complete.

## Limitations

This test validates scheduler integration for the current CPU timing model. It
does not establish complete R3000A bus-cycle accuracy, cache timing, or
cycle-perfect behavior against physical PlayStation hardware.

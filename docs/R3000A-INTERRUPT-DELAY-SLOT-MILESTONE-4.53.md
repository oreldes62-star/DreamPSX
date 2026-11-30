# R3000A interrupt delay-slot integration milestone 4.53

## Scope

This milestone hardens the machine-level boundary between the PS1 interrupt
controller, COP0 interrupt eligibility, and R3000A branch-delay execution.

## Behavior covered

- A device IRQ remains latched in I_STAT while its interrupt-controller I_MASK
  bit is closed.
- Opening I_MASK propagates the pending controller output to COP0 Cause.IP2.
- An eligible interrupt is not accepted between a branch and its delay-slot
  instruction.
- The delay-slot instruction retires before the pending interrupt is taken.
- Interrupt exception entry records EPC at the instruction following the
  completed delay slot, with Cause.BD clear.
- R3000A Status exception entry pushes the current interrupt-enable state into
  the previous-state stack; it does not use the later MIPS-II EXL bit.

## Validation

The dedicated `test_machine_interrupt_delay_slot` regression test exercises
controller masking, COP0 propagation, delay-slot completion, interrupt
dispatch, EPC, and the R3000A Status stack semantics.

GitHub Actions host CI completed successfully on 2026-11-30:
- Build: passed.
- CTest: 50/50 tests passed.

This is host-side regression coverage. It does not establish cycle accuracy,
Dreamcast performance, or game compatibility, and it does not replace a
Flycast or physical Dreamcast boot test.

# DMA channel 3 FIFO suspension and resume regression — milestone 4.67

## Scope

Harden the CD-ROM channel-3 DMA path when a transfer exhausts the currently available FIFO window, remains pending, and resumes after another sector window is delivered.

## Production behavior

When a suspended CD-ROM DMA request becomes serviceable again, the bus clears the channel's suspended state before servicing the resumed window. The existing transfer event baselines are retained so the resumed burst remains part of the original DMA transfer rather than being counted as a new transfer.

## Regression coverage

- Verify that the CD-ROM FIFO byte cursor is preserved across DMA suspension.
- Verify that the next available FIFO window resumes from the correct byte offset.
- Verify the resumed destination word and cumulative transferred-word accounting.
- Exercise DMA3 enable/arbitration state explicitly through DPCR.
- Keep DMA fixture expectations aligned with 24-bit address masking and the channel's remaining block count.
- Correct the SPU RAM test fixture to account for the transfer-address register's eight-byte units, and allow the scheduler's valid partial final SPU event window.

## Validation

The updated host suite completed with **56/56 tests passing** in the successful host build workflow for commit `3d1fad8f7c742522c689483f7fed94af00ed5412`. The Dreamcast SH-4 cross-build and diagnostic CDI packaging also completed successfully.

A second, duplicate host CI run remains reported as in progress even though the successful host workflow completed. Do not treat that duplicate status as a hardware validation result.

## Limitations

This milestone validates deterministic host-side DMA state and regression behavior. It does not establish exact PS1 bus timing, physical hardware behavior, or compatibility with commercial games. The diagnostic CDI still requires an actual Flycast boot test.

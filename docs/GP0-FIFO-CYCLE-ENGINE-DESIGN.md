# GP0 FIFO and cycle-driven GPU execution design

## Status

The fixed 16-word GP0 staging FIFO is integrated into the machine clock and the principal GPU command producers. The FIFO is embedded in `PsxGpu`; accepted words are executed later and in order by the GPU service routine.

Implemented:
- FIFO enqueue/dequeue, bounded capacity, wrap-around, reset and ordered service.
- Machine-clock service with a retained fractional phase. The current development cadence is one word per two GPU clocks; this is provisional, not hardware-calibrated.
- GPUSTAT command-ready and DMA-request flags derived from parser/transfer state and FIFO occupancy.
- CPU `SW` and `SWC2` stores to GP0 enqueue through the bounded FIFO. When full, the instruction remains at the same PC and the machine advances shared clocks before retrying; this is a wait, not a bus exception.
- GPU request/block DMA, unchopped manual DMA and linked-list DMA submit through FIFO-backed windows and preserve unaccepted source words across pauses.
- Linked-list packet traversal state, payload cursor and loop-detection history persist in the DMA controller across FIFO-full yields.
- Bus-level and machine-level tests cover pause/resume and staged parser execution.

Still open:
- GP0 byte/halfword stores and SWL/SWR lane semantics remain intentionally unimplemented. PSX-SPX documents the GPU ports as a 32-bit VBUS interface, but its partial-MMIO measurements explicitly did not test GP0/GP1. Do not extrapolate the measured on-die MMIO behavior to the separate GPU VBUS without a hardware trace or a dedicated test on retail hardware.
- FIFO service cadence and GPU command/rasterization latency need calibration against hardware and/or trusted reference traces.
- Full CDI/Flycast execution and physical Dreamcast validation remain separate milestones.

Latest verified host validation:
- GitHub Actions run 47280654284 built the host targets and passed all 51 CTest cases (100%, 0 failures).
- The separate KallistiOS/Dreamcast audio smoke-build workflow has passed; this is not a complete bootable CDI validation.

## Current integration points

- `psx_gpu_gp0_write()` remains the immediate parser entry point for direct device tests and selected legacy/internal paths.
- `psx_gpu_gp0_enqueue()` accepts a word only when one of the 16 slots is free.
- `psx_gpu_gp0_service()` consumes accepted words in FIFO order under an explicit service budget.
- `psx_bus_cpu_write32()` routes CPU-originated GP0 word stores into the FIFO. A full FIFO rejects the attempt; CPU execution returns a dedicated wait result and retries the same instruction after shared-clock progress.
- `psx_bus_write32()` remains the direct bus/device API and retains immediate GP0 behavior for compatibility with existing direct tests and non-CPU callers.
- Request/block, unchopped manual and linked-list channel-2 DMA use FIFO-backed acceptance windows. A word cursor advances only after successful enqueue.
- Chopped RAM-to-GP0 DMA uses FIFO-backed burst staging and a persistent partial-burst cursor. The bus waits for complete burst acceptance before starting its modeled DMA window; completion and IRQ are deferred until that window and the write-buffer flush finish. This timing remains an approximation, not cycle-accurate hardware timing.
- `psx_machine_advance_system_cycles()` converts master cycles to GPU clocks, services queued words, and refreshes the GPU IRQ line after execution.

## Required separation

Keep three operations distinct:

1. **Accept**: CPU MMIO or DMA submits a 32-bit GP0 word. Append only if capacity is available. Full means backpressure, never loss or duplication.
2. **Execute**: the GPU parser consumes accepted words in FIFO order. Parser state, transfer setup and command side effects change only when the corresponding word is consumed.
3. **Advance**: the machine clock supplies elapsed cycles. FIFO draining must remain deterministic when the same total cycles are split into different call sizes.

The two-GPU-clock service quantum is only a deterministic integration model. It must not be presented as cycle-accurate throughput, and rasterization work is not represented by this ingress cadence.

## State and memory constraints

- Keep the FIFO fixed-size and embedded in `PsxGpu`; do not allocate dynamically.
- Preserve the externally supplied 1 MiB VRAM allocation. Do not add a second framebuffer or large temporary buffers.
- Use explicit read/write indices and occupancy.
- DMA controller reset now clears all GPU request delays, block geometry, manual and linked-list cursors, FIFO wait flags, and chopping state; a regression test seeds these fields before reset and verifies the complete cleanup.
- Reset and GP1(01h) command-buffer reset must flush queued GP0 words and reset parser/transfer state consistently.
- GPUSTAT bits 26, 28 and 25 must reflect available FIFO capacity and transfer mode.
- A0h upload payload remains part of the ordered GP0 stream; later commands must not overtake pixel words.
- C0h readback remains a GPUREAD path and is not delayed by the GP0 write FIFO.

## DMA integration requirements

All channel-2 producers must use the same acceptance contract. Current state:
- Request/sync-mode RAM-to-GP0: FIFO-backed bounded windows and retry.
- Unchopped manual RAM-to-GP0: FIFO-backed cursor and retry.
- Linked-list RAM-to-GP0: persistent header/payload cursor, FIFO pause/resume and terminal completion after all payload words are accepted.
- Chopped RAM-to-GP0: FIFO-backed burst staging, persistent partial-burst cursor, and retry after GPU service; DMA timing starts only after the entire burst is accepted, and channel completion/IRQ is deferred until the burst timing and W-buffer flush finish. A host regression fills the FIFO mid-burst, drains it, resumes the remaining words, and checks that completion is not early.
- GPUREAD-to-RAM: separate read endpoint, not a GP0 write producer.

DMA address/BCR progress may advance only for accepted words. A full FIFO must leave the current word pending and must not complete the channel or raise its completion IRQ. When service frees capacity, waiting DMA must be eligible for re-arbitration without an unrelated GP1 write.

## CPU backpressure contract

Aligned CPU `SW` and `SWC2` stores to GP0 use the FIFO enqueue API. If it is full:
- the store is not accepted;
- the instruction PC is not advanced;
- no data-bus exception is raised;
- the machine continues advancing shared hardware clocks;
- the same instruction is retried until the GPU frees capacity.

This first implementation deliberately does not claim support for sub-word stores to GP0. Their lane behavior should be specified and tested separately rather than silently treating them as full-word commands.

## Test gates

1. **FIFO mechanics**: empty, one word, wrap-around, full rejection, ordered drain, reset while non-empty.
2. **Parser behavior**: GP0 primitive, polyline, E1-E6 state, A0 upload and C0 setup remain correct after FIFO service.
3. **Clock determinism**: one N-cycle advance equals irregular chunks totaling N cycles.
4. **GPUSTAT**: command-ready and DMA request flags fall at full capacity and recover after draining.
5. **DMA backpressure**: request/block, manual, linked-list and chopped manual bursts preserve accepted-word progress and completion/IRQ timing.
6. **CPU backpressure**: a full FIFO stalls an aligned SW without changing PC or raising a bus exception; after GPU service, the same store is accepted exactly once. Extend coverage to SWC2 and retry boundaries.
7. **Sub-word CPU stores**: SB/SH and SWL/SWR behavior at GP0 must be resolved from GP0/VBUS-specific hardware documentation or trusted traces before implementation. Existing CPU tests already cover normal RAM lane semantics. PSX-SPX partial-MMIO research is useful context but explicitly leaves GPU GP0/GP1 untested: https://psx-spx.consoledev.net/partialwordwrites/ ; independent on-die register measurements are documented at https://psx.wiki/tests/partial-register-writes/.
8. **Regression**: full host CTest suite passes with warnings enabled (latest verified run: 51/51).
9. **Target build**: KallistiOS/Dreamcast audio smoke-build workflow passes; this does not yet prove a complete bootable CDI or gameplay in Flycast.

## Calibration and release criteria

Do not call the FIFO cycle-accurate until throughput and command/rasterization costs have been calibrated. Do not call the GPU FIFO integration complete until chopped DMA and the documented sub-word CPU-store behavior are resolved. Host test success does not replace Flycast/CDI or physical Dreamcast testing.

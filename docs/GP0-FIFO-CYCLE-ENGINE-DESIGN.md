# GP0 FIFO and cycle-driven GPU execution design

## Status

The fixed 16-word GP0 staging FIFO is implemented and directly tested. The machine-driven request/block path and unchopped manual RAM-to-GP0 DMA now submit words through FIFO-backed entry points. Both yield when the queue is full; manual mode retains a persistent source cursor and resumes when GPU service frees capacity. CPU MMIO, chopped RAM-to-GP0 DMA, and linked-list DMA remain on the immediate path.

The machine scheduler now services queued words from accumulated GPU clocks using an initial development quantum of one word per two GPU clocks. This is a deterministic integration model, **not a hardware-calibrated GP0 throughput claim**. Primitive rasterization cost and command-specific execution latency are not modeled by this quantum. The rate must be validated and calibrated before it is treated as cycle-accurate.

## Current integration points

- `psx_gpu_gp0_write()` still parses and executes a word immediately. A0h upload data is written to VRAM in the same call.
- `psx_gpu_gp0_enqueue()` accepts words into a fixed 16-word FIFO; `psx_gpu_gp0_service()` consumes them in order with an explicit word budget.
- `psx_bus_write32()` still forwards CPU GP0 MMIO writes to the immediate API and retries a waiting DMA request after the write.
- The bus-arbitrated GPU request/block DMA path uses `psx_dma_execute_gpu_request_window_fifo()` and preserves MADR/BCR at the first unaccepted word when the FIFO is full. Its legacy endpoint API remains immediate for focused unit tests.
- Unchopped manual RAM-to-GP0 DMA uses `psx_dma_execute_gpu_manual_fifo_window()`. A persistent cursor tracks the next unaccepted word; partial progress is exposed in MADR/BCR and the programmed MADR is restored when the full burst is accepted. The bus retries the waiting channel after FIFO service opens a slot.
- Manual GPUREAD-to-RAM, chopped DMA, and linked-list DMA still use the immediate parser path. Chopped mode needs a FIFO-aware burst/CPU-gap model; linked-list mode needs persistent packet-header and payload cursors.
- `psx_machine_advance_system_cycles()` now converts elapsed master cycles to GPU clocks and services the FIFO using the development quantum documented above. A fractional phase is retained across scheduler chunks and reset.
- `psx_gpu_read_status()` currently reports GP0 readiness from parser/transfer state. DMA direction 1 still reports a request unconditionally because there is no bounded FIFO.

## Required separation

The implementation must separate three operations:

1. **Accept**: CPU MMIO or DMA submits one 32-bit GP0 word. The word is appended only if capacity is available. A full FIFO must reject/back-pressure the submission without losing or duplicating the word.
2. **Execute**: the GPU command parser consumes accepted words in FIFO order. Parser state, polylines, transfer setup, and command side effects change only when the corresponding word is consumed.
3. **Advance**: the machine clock supplies elapsed cycles to the GPU engine. FIFO draining and any command/transfer progress must be deterministic when the same total cycle count is split into different call sizes. The current two-GPU-clock quantum is provisional and must not be presented as cycle-accurate.

The existing immediate parser should first be isolated as a private consume-one-word routine. Public submission and internal consumption must not recursively enqueue.

## State and memory constraints

- Keep the FIFO fixed-size and embedded in `PsxGpu`; do not allocate dynamically.
- Preserve the externally supplied 1 MiB VRAM allocation. Do not add a second framebuffer or a large temporary buffer.
- Use explicit read/write indices and occupancy; define full and empty unambiguously.
- Reset and GP1(01h) command-buffer reset must flush queued GP0 words and reset parser/transfer state consistently.
- GPUSTAT bits 26, 28 and 25 must derive from actual available FIFO capacity and transfer mode. Direction 1 must not claim a request when the FIFO is full.
- A0h upload payload is part of the GP0 stream. The implementation must not allow later commands to overtake its pixel words.
- C0h readback remains a GPUREAD path and must not be delayed by the GP0 write FIFO.

## DMA integration requirements

All channel-2 paths must eventually use the same acceptance contract. The request/block bus path is the first integrated producer; the remaining paths are still open:

- manual RAM-to-GP0;
- request/sync-mode RAM-to-GP0, including bounded windows and retries;
- linked-list RAM-to-GP0;
- chopped DMA bursts.

DMA address/BCR progress may advance only for words actually accepted by the GPU. A full FIFO must leave the current word pending and must not complete the channel or raise its completion IRQ. When clock service frees capacity, the endpoint must be eligible for re-arbitration without requiring an unrelated GP1 write.

CPU GP0 MMIO writes need a defined not-ready behavior too. The bus must not silently report a successful write if the GPU did not accept the word.

## Test gates

1. **FIFO mechanics**: empty, one word, wrap-around, full rejection, ordered drain, reset while non-empty. Implemented and covered by tests.
2. **Parser equivalence**: existing GP0 primitive, polyline, E1-E6 state, A0 upload and C0 setup tests remain valid after servicing the queue.
3. **Clock determinism**: advancing N cycles in one call produces the same FIFO/parser/VRAM state as advancing the same N cycles in irregular chunks.
4. **GPUSTAT**: command-ready and DMA request bits change at empty/near-full/full thresholds and recover after draining.
5. **DMA back-pressure**: request/block RAM-to-GP0 pause/resume and exact accepted-word progress are covered. Manual, linked-list and chopped paths remain open.
6. **Regression**: full CTest suite passes with warnings enabled.

## Implementation order

1. Extract the current GP0 parser body into a private consume routine without changing behavior; add characterization tests.
2. Add the fixed-size FIFO and explicit enqueue/dequeue operations, initially tested directly.
3. Add a cycle-service API and integrate it into the shared machine clock. **Done as a first deterministic development model; throughput calibration remains open.**
4. **Partial**: request/block and unchopped manual RAM-to-GP0 DMA use FIFO-backed acceptance and resume after service. Next, add CPU MMIO pending-write/stall semantics, then chopped DMA and persistent linked-list pause/resume state.
5. Derive GPUSTAT from FIFO occupancy and transfer state; add pause/resume and chunking regressions.
6. Calibrate service throughput only after correctness is established; do not invent a throughput value to make tests pass.

## Acceptance rule

Do not call the FIFO complete until every producer (CPU and all DMA modes) uses the same bounded queue, GPUSTAT reflects real occupancy, cycle service drains it deterministically, and the complete host test suite passes. Real Dreamcast/Flycast timing remains a separate validation step.


## Linked-list DMA resumable state

The current linked-list endpoint is still synchronous and calls the immediate GP0 parser. Do not convert it by merely replacing `psx_gpu_gp0_write()` with `psx_gpu_gp0_enqueue()`: the current traversal keeps its packet cursor and recent-address loop guard on the C stack, so a yield would discard both.

The FIFO-backed implementation must move traversal state into `PsxDmaController`:

- active/waiting flags for the channel-2 linked-list transfer;
- current packet-header address, payload address, next-header pointer, and payload words remaining;
- cumulative payload and packet counts for the existing transfer limits;
- the fixed-size recent-header ring and its insertion index, preserving the existing short-cycle detection across yields.

A service window must read a header exactly once, enqueue payload words only while capacity is available, and advance the payload cursor only after successful enqueue. If the FIFO fills, it yields with the current unaccepted payload address intact. It must not read the next header until the current payload count reaches zero. The terminal pointer completes the DMA and raises DICR only after all payload words have been accepted; GPU execution of already accepted words may continue afterward in FIFO order.

The bus must mark this channel as waiting when a window yields for capacity, then re-arbitrate it when GPU clock service frees FIFO space. Reset and a new CHCR start must clear the persistent traversal state. Invalid alignment, unreadable RAM, excessive packet count, and a detected loop remain hard transfer errors rather than back-pressure.

### Linked-list test gates

1. A single packet larger than FIFO capacity pauses mid-payload and resumes without rereading its header.
2. A multi-packet chain pauses at the end of one payload and resumes by reading the next header exactly once.
3. A packet with zero payload advances directly to its next header without consuming FIFO capacity.
4. The terminal pointer completes only after all payload words have been accepted.
5. A repeated header across a yield is still detected by the persistent recent-address ring.
6. Reset or a new CHCR start clears the old cursor; no stale payload is emitted.
7. FIFO order, payload counters, MADR visibility, and DICR completion are checked through bus-level integration tests.

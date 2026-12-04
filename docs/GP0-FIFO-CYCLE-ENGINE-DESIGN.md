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
- GitHub Actions run 47283874839 built the host targets and passed all 51 CTest cases (100%, 0 failures), including deferred copy wrap and overlap regressions.
- GitHub Actions run 47282548881 passed the KallistiOS/Dreamcast audio smoke build on the deferred-fill implementation; this is not a complete bootable CDI validation.
- The separate KallistiOS/Dreamcast audio smoke-build workflow has passed; this is not a complete bootable CDI validation.

## Current integration points

- `psx_gpu_gp0_write()` remains the immediate parser entry point for direct device tests and selected legacy/internal paths.
- `psx_gpu_gp0_enqueue()` accepts a word only when one of the 16 slots is free.
- `psx_gpu_gp0_service()` consumes accepted words in FIFO order under an explicit service budget.
- `psx_bus_cpu_write32()` routes CPU-originated GP0 word stores into the FIFO. A full FIFO rejects the attempt; CPU execution returns a dedicated wait result and retries the same instruction after shared-clock progress.
- `psx_bus_write32()` remains the direct bus/device API and retains immediate GP0 behavior for compatibility with existing direct tests and non-CPU callers.
- Request/block, unchopped manual and linked-list channel-2 DMA use FIFO-backed acceptance windows. A word cursor advances only after successful enqueue.
- Chopped RAM-to-GP0 DMA uses FIFO-backed burst staging and a persistent partial-burst cursor. The bus waits for complete burst acceptance before starting its modeled DMA window; completion and IRQ are deferred until that window and the write-buffer flush finish. This timing remains an approximation, not cycle-accurate hardware timing.
- `psx_machine_advance_system_cycles()` converts master cycles to GPU clocks, services queued words, and refreshes the GPU IRQ line after execution. While GP0 words are queued, it refines the scheduler to one PS1 master cycle per iteration so FIFO service edges and deferred raster busy time do not bunch at the end of a large caller slice.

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
8. **Regression**: full host CTest suite passes with warnings enabled (latest verified run: 51/51, run 47282907381).
9. **Target build**: KallistiOS/Dreamcast audio smoke-build workflow passes; this does not yet prove a complete bootable CDI or gameplay in Flycast.

## Hardware timing reference baseline

The first command-cost model must be based on measured hardware data, not a single guessed delay for every GP0 word.

Reference data:
- The psx-spx drawing-timings page reports v2 GPU timings in PS1 CPU/master-clock cycles, measured from the final command word until GPUSTAT bits 26 and 28 are both ready. It gives separate setup, per-row and per-pixel costs: https://psx-spx.consoledev.net/dev/ps1/gpu/drawing-timings/
- The SCPH-5501 GPU command timing tests independently measure GPUSTAT bit 26 returning after fills, rectangles, triangles and VRAM copies: https://psx.wiki/tests/gpu-command-timing/
- FIFO occupancy tests show that FIFO acceptance and command completion are distinct; queued rendering commands can remain pending while the GPU is busy: https://psx.wiki/tests/gpu-fifo/

Initial v2 reference coefficients (CPU/master-clock cycles; not yet implemented):
- GP0(02h) fill: setup 10, per row 5, per pixel 0.08.
- Flat untextured rectangle: setup 50, per row 2, per pixel 0.53.
- Flat triangle: setup 50, per row 6, per pixel 0.51.
- GP0(80h) VRAM copy: setup 50, per row 21, per pixel 1.26.
- GP0(A0h) DMA upload: setup 80, per row 1, per pixel 0.87.
- GP0(C0h) DMA readback: setup 40, per row 2, per pixel 1.09.

These are a v2/SCPH-5501 baseline, not universal constants for every PS1 GPU revision. The timing model must retain fractional cycle costs (fixed-point or rational arithmetic), account for display scanout where the reference says it matters, and avoid using bounding-box area as a substitute for actually covered pixels when the primitive's measured cost depends on drawn pixels.

Implemented first timing primitive: `psx_gpu_estimate_fill_cycles_x100()` calculates GP0(02h) cost in hundredths of master-clock cycles, preserves the 0.08-cycle pixel coefficient, applies the fill's 16-pixel width alignment, and clips the estimated pixel count at the VRAM right/bottom edges. The first runtime integration now captures the fill descriptor when its final FIFO word is parsed, blocks further FIFO execution, clears GPUSTAT command/DMA-block readiness while busy, and commits the VRAM fill only when the fixed-point master-clock countdown expires. This is an atomic command-completion model: it does not yet expose partial pixel progress, and the SCPH-5501 v2 timing coefficients remain a calibration baseline rather than universal hardware constants. Runtime busy scheduling and deferred side effects remain the next integration gate.

The second timing primitive, `psx_gpu_estimate_vram_copy_cycles_x100()`, models GP0(80h) using the v2 reference coefficients (50 setup, 21 per row, 1.26 per pixel). VRAM copy wraps around the 1024x512 VRAM edges; encoded zero width and height therefore represent full 1024-pixel and 512-row extents. The FIFO path captures the copy descriptor, blocks later parser execution, and commits the overlap-aware copy only when its countdown expires.

The third pure timing primitive, `psx_gpu_estimate_flat_rectangle_cycles_x100()`, estimates an untextured flat rectangle with the v2 coefficients (50 setup, 2 per row, 0.53 per pixel). It applies the GPU drawing offset, draw-area clipping, and VRAM bounds before counting visible rows and pixels. The FIFO path now captures the rectangle command, XY and dimensions, blocks subsequent FIFO execution, and commits the raster only when its fixed-point countdown expires. The direct legacy GP0 write API remains immediate.

Implementation order:
1. **Implemented:** deferred GP0(02h) fill and GP0(80h) VRAM-copy countdowns advance in the machine's PS1 master-clock domain using hundredths of a cycle.
2. FIFO ingress remains separate: words may continue to be accepted while slots are free, but parser execution stops while a deferred fill, VRAM copy or flat rectangle is busy.
3. **Implemented side-effect deferral:** fill and VRAM-copy descriptors are captured at command completion and VRAM is updated atomically only when their countdown expires. Copy retains the existing overlap-aware row staging and 1024x512 wrap behavior. Direct legacy `psx_gpu_gp0_write()` remains immediate for compatibility; the staged machine FIFO is the timed path.
4. **Implemented:** deferred flat untextured rectangle execution for GP0(60h), GP0(68h), GP0(70h) and GP0(78h). A fixed 1x1 rectangle is tested at the 52.53-cycle boundary. **Implemented:** deferred flat triangle GP0(20h). The timing estimator uses the rasterizer's exact pixel-center edge inclusion test to count covered pixels (rather than charging the whole bounding box), clips against the draw area, and applies the v2 baseline of 50 setup + 6 per bounding row + 0.51 per covered pixel. The FIFO captures all three vertices and the command color, blocks later commands, and commits the raster when the countdown expires. A 6-pixel triangle with a 5-row bounding box is tested at 83.06 cycles. **Implemented:** deferred Gouraud triangle GP0(30h). Its interleaved color/XY parameter sequence is captured in the busy descriptor; the same exact pixel-center coverage counter is applied to its three XY vertices, and the existing Gouraud interpolator runs only at completion. The 6-pixel reference triangle is checked at the 83.06-cycle boundary, including the deferred VRAM write and FIFO ordering. **Implemented:** deferred textured triangle families GP0(24h–27h, 34h–37h). The descriptor retains the complete six- or eight-word command parameter sequence; the original rasterizer performs texture-page selection, CLUT lookup, texture-window mapping, modulation and semi-transparency only when the countdown expires. Raw and Gouraud-modulated 15-bit texture triangle tests verify deferred VRAM writes, the interleaved eight-word Gouraud descriptor, command FIFO hold and measured/provisional completion boundaries (170.88 cycles raw cold-cache; 311 cycles Gouraud cached baseline). The estimator now uses the published PSX-SPX v2 cold-cache coefficients: 4bpp 170/7/1.62, 8bpp 420/5/2.25, 15bpp 130/4/3.48, and 15bpp semi-transparent 165/6/3.88 (setup/per-row/per-pixel, in cycles). Gouraud-textured uses the published cached baseline 295/2/1.00 because no matching cold-cache Gouraud table is published. 4/8bpp semi-transparent and Gouraud cold-cache combinations remain explicitly provisional. The texture cache is now implemented as a fixed 2 KiB tagged-entry store; the timing estimator still uses the documented cold/cached reference cases rather than deriving per-primitive costs from live hit/miss counts. Reference: https://psx-spx.consoledev.net/dev/ps1/gpu/drawing-timings/.
5. Extend reference-based tests for GPUSTAT bit 26/28 transitions, FIFO accumulation during rendering, fractional timing and whole-vs-sliced machine scheduler advances. Fill tests cover the fractional 16.28-cycle boundary and whole-versus-irregularly-sliced machine advances; copy tests cover the 97.04-cycle boundary, wrapped source columns, deferred VRAM side effects, FIFO blocking and GPUSTAT readiness; flat rectangle tests cover the 52.53-cycle boundary, deferred pixel writes, FIFO blocking and GPUSTAT readiness; flat triangle tests cover exact 6-pixel coverage, 5-row setup cost, deferred writes and the 83.06-cycle boundary; Gouraud triangle tests cover the interleaved parameter capture, deferred color rasterization, FIFO ordering and the same 83.06-cycle boundary; textured triangle tests cover retained UV/tpage parameters, deferred texture sampling, FIFO ordering and the same provisional 83.06-cycle raster-work floor.

## Calibration and release criteria

Do not call the FIFO cycle-accurate until throughput and command/rasterization costs have been calibrated. Do not call the GPU FIFO integration complete until chopped DMA and the documented sub-word CPU-store behavior are resolved. Host test success does not replace Flycast/CDI or physical Dreamcast testing.


## Texture-cache implementation research (2026-12-04)

The next timing/texture milestone is split into two distinct pieces; do not model both as a generic cache hit:

- The PS1 GPU has a 2 KiB texture cache. Its effective texture-page footprint is reported as 64x64 texels for 4bpp, 32x64 for 8bpp, and 32x32 for 15bpp. The page is divided into non-overlapping cache blocks; each block has 256 entries of 8 bytes. Entry numbering is shared across blocks, so equal entry numbers from different blocks cannot coexist. The published description does not fully specify replacement policy or all conflict behavior. A guessed LRU or direct-mapped implementation would therefore be misleading.
- There is a separate CLUT cache. The PSX-SPX description says it persists across drawing commands and is invalidated when a different CLUT index is used or GP0(01h) is issued. Its relationship to the texture cache is not established, so keep the two states separate.
- GP0(01h) is a one-word GP0 command that clears the texture cache. It must be parsed in FIFO order, not confused with GP1(01h), which resets the command buffer and pending transfer.
- Published timing tables distinguish cached texture data from uncached data. “Cached” means texels already reside in the texture cache; “uncached” benchmark cases explicitly invalidate texture and CLUT caches before drawing. Most real primitives mix hits and misses, so a single cold/warm boolean is not a sufficient timing model.

Implementation guardrails:
1. Implement and test GP0(01h) FIFO parsing and cache invalidation first.
2. Add CLUT-cache state independently, keyed by the actual CLUT selection and with the documented invalidation behavior; test reuse across primitives, switching CLUTs, and explicit clear.
3. Model texture-cache entries only after the address-to-block/entry mapping is covered by tests. Keep replacement/conflict policy marked unknown until supported by hardware traces or a stronger reference.
4. Keep texture sampling correctness separate from timing: cached texels must reproduce stale-data behavior when VRAM is modified without the required cache clear, rather than silently reading live VRAM every time.
5. Do not select cached timing coefficients for every later primitive merely because a cache object exists. Count/estimate actual cache hits and misses only after the cache model is validated.

References:
- PSX-SPX GPU texture caching: https://psx-spx.consoledev.net/ps1/gpu/texture-caching/
- PSX-SPX GPU drawing timings and cached/uncached benchmark definitions: https://psx-spx.consoledev.net/dev/ps1/gpu/drawing-timings/
- PSX.Wiki GP0 transfer and GP0(01h) clear-cache command: https://psx.wiki/hardware/gpu/gp0-transfer/
- PSX.Wiki texture-cache notes and access-cycle observations: https://psx.wiki/hardware/gpu/texture-cache/

This section records verified behavior and explicit unknowns.

### Texture-cache coherence and block conflicts

The texture cache deliberately preserves stale texels after VRAM writes. This
is not an accidental omission: PSX-SPX documents GP0(01h) as the explicit
texture-cache flush and notes that software can observe stale cached texels
when VRAM is modified without issuing that command. The implementation must
therefore not automatically invalidate the texture cache on fill, rendering,
CPU-to-VRAM, or VRAM-to-VRAM writes.

The cache uses 256 eight-byte entries. Entry identity includes the texture
page, pixel depth, and cache-block tag; two different blocks that map to the
same entry number must cause a miss and replace that entry. A focused GPU test
now exercises this collision using two 15-bit texture blocks that both map to
entry zero, and verifies the replacement data and miss count.

Reference: https://psx-spx.consoledev.net/graphicsprocessingunitgpu/
Reference: https://psx.wiki/hardware/gpu/gp0-transfer/

## CLUT cache status

Implemented in the GPU core:
- One persistent CLUT snapshot with up to 256 15-bit entries, reused across textured draw commands.
- Cache identity tracks the CLUT index and indexed color depth (4bpp/8bpp); changing either reloads the snapshot from VRAM.
- GP0(01h) clears the texture/CLUT cache state in FIFO command order. GP1(01h) also invalidates the CLUT snapshot while resetting the command buffer.
- Tests cover stale palette data on a same-CLUT draw, reload on a different CLUT, GP0(01h) invalidation, and GP1(01h) invalidation.

Host CI passed after this implementation (51/51 tests). The independent 2 KiB texel cache is implemented below. Timing derived from measured texel hits/misses remains unimplemented. Automatic cache invalidation after all possible framebuffer access paths also remains a hardware-validation item.



### 2 KiB texture cache status

Implemented in the GPU core:
- Fixed-size 2 KiB storage: 256 entries × 4 VRAM halfwords (8 bytes), with no dynamic allocation.
- Per-entry identity uses the documented shared entry number plus a texture-block tag and pixel depth. A miss replaces only that entry; no guessed LRU queue is used.
- Address mapping follows the documented cache block and entry geometry: 4bpp blocks are 64×64 texels (4×4 blocks/page), 8bpp blocks are 64×32 (4×8), and 15bpp blocks are 32×32 (8×8). Each entry fetches four consecutive VRAM halfwords.
- Sampling returns the cached packed texel/index; indexed modes then use the independent CLUT cache.
- Cumulative `texture_cache_hits` and `texture_cache_misses` counters track entry reuse and reloads. They reset with the GPU reset and are not cleared by GP0(01h), allowing measurements across cache flushes.
- GP0(01h) clears both caches in FIFO order. GPU reset clears texture-cache validity. GP1(01h) continues to reset the command parser and CLUT state; it is not treated as GP0(01h).
- Regression coverage checks a resident entry remains stale after backing VRAM is modified, and that GP0(01h) invalidates it so the next sample reloads the changed data.

Mapping references: https://psx.wiki/hardware/gpu/texture-cache/ and https://psx-spx.consoledev.net/ps1/gpu/texture-caching/. The 8bpp block geometry follows the PSX.Wiki 64×32 table; PSX-SPX's page describes the same footprint with its axes transposed. Entry replacement is modeled by the documented per-entry block tag. The counters are diagnostic only and do not yet alter timing estimates. Hardware-revision differences and automatic invalidation after all framebuffer access paths remain separate follow-up work. The cache's presence alone does not yet justify switching every textured primitive to cached timing coefficients.


## Per-draw texture-cache diagnostics

The GPU records `texture_cache_last_draw_hits` and `texture_cache_last_draw_misses` when a deferred textured triangle completes. These are deltas from the cumulative lookup counters for that single draw, allowing cold/warm access patterns to be tested independently of earlier primitives. A six-pixel triangle whose UV coordinates all select one cache entry is expected to report one miss followed by five hits. A second draw using the same resident entry is expected to report six hits and zero misses, proving reuse across draw boundaries. The counters are diagnostic only: the current cycle estimator still uses published reference coefficients and does not infer a timing correction from hit/miss counts. This separation is intentional until the hardware timing relationship between cache lookups, cache-line fills, texture depth, and raster work is calibrated.

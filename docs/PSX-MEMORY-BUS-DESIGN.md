# DreamPSX — PS1 memory bus and interrupt design

Status: architecture specification with a partial implementation. CPU-visible bus decoding, RAM/scratchpad/BIOS mapping and device MMIO dispatch exist. Supported CPU data reads now use an outstanding transaction model with independent-instruction overlap, dependency stalls, second-read serialization and exception-time draining. Write buffering, programmable memory-control timing and instruction-cache effects remain future work.

## Goals
- Centralize CPU-visible address decoding instead of embedding device checks in the CPU.
- Normalize MIPS KUSEG/KSEG0/KSEG1 aliases to physical addresses where the hardware maps them.
- Keep PS1 main RAM, scratchpad, BIOS, GPU VRAM and SPU RAM separate.
- Model the actual RAM and peripheral mirrors without allocating duplicate backing stores.
- Make interrupt requests deterministic and independently testable.

## CPU address map

| Physical range | Size | Device | Initial behavior |
|---|---:|---|---|
| 0x00000000–0x001FFFFF | 2 MiB | Main RAM | Read/write; mirrored through the first 8 MiB by default |
| 0x1F000000–0x1F7FFFFF | 512 KiB default, up to 8 MiB | DEV0 expansion | Open bus until an expansion device is attached |
| 0x1F800000–0x1F8003FF | 1 KiB | Scratchpad | Read/write; special segment alias rules apply |
| 0x1F801000–0x1F801FFF | 4 KiB | I/O registers | Dispatch to device register handlers |
| 0x1F802000–0x1F802FFF | 8 KiB region | DEV8 expansion I/O | Open bus until implemented |
| 0x1FA00000–0x1FBFFFFF | 2 MiB | DEV1 expansion | Open bus until implemented |
| 0x1FC00000–0x1FC7FFFF | 512 KiB | BIOS ROM | Read-only; BIOS mirror into the last 4 MiB is disabled by default |

Additional CPU-visible aliases:
- KUSEG, KSEG0 and KSEG1 are address-segment aliases of the low physical address space; KSEG0 is cached and KSEG1 is uncached.
- The 2 MiB main RAM is mirrored in the first 8 MiB by default. Decode this with a single 2 MiB backing allocation; do not allocate copies for mirrors.
- The scratchpad is at physical 0x1F800000 and is mirrored in KUSEG and KSEG0, but not KSEG1. It is data fast RAM, not executable memory.
- BIOS mirroring across the final 4 MiB is configurable and disabled by default; do not assume every high address aliases the BIOS.
- The seven DMA control registers at 0x1F8010A8 are mirrored at 0x1F8010AC.

Memory not directly mapped to the CPU bus:
- GPU VRAM: 1 MiB, owned by the GPU.
- SPU sound RAM: 512 KiB, owned by the SPU.
- CD-ROM controller RAM/firmware/buffer and memory-card storage are device-owned.

The main RAM (2 MiB), scratchpad (1 KiB) and BIOS (512 KiB) must be distinct backing stores. GPU VRAM and SPU RAM must not be treated as main-RAM aliases.

## Measured baseline CPU load timing

The current `psx_bus_read_access_cycles()` API exposes a conservative, region-level baseline lookup for CPU data reads. It normalizes KSEG0/KSEG1 aliases and classifies the RAM mirror window, scratchpad, on-die I/O window and BIOS range by their address boundaries. This is a timing classification, not a guarantee that every register inside the I/O window is implemented or readable. Values below are measured R3000A load costs including the instruction issue cycle; supported CPU data loads charge these costs to the machine scheduler:

| Region | Baseline cycles | Notes |
|---|---:|---|
| Scratchpad | 1 | On-chip SRAM; no external bus access |
| On-die I/O | 5 | Shared register decoder (IRQ/DMA/timers and other I/O) |
| Main RAM | 7 | Includes the normal DRAM wait; refresh can add occasional stalls |
| BIOS ROM | 27 | Default DEV2/COM_DELAY configuration; can be 33 after BIOS changes COM_DELAY |
| Unmapped / expansion not implemented | 0 | No timing estimate is returned |

These are measured load costs, not a complete bus scheduler. In particular, RAM stores use the write queue, slow loads can overlap independent instructions, BIOS timing is programmable, and instruction-cache hits/misses alter fetch timing. The CPU now applies this baseline to LB/LH/LW/LBU/LHU/LWL/LWR and LWC2 data reads. Because the lookup already includes the issue cycle, it replaces the ordinary one-cycle baseline (it is not added on top); when a GTE or HI/LO interlock is also active, the longer wait wins and shared units advance by the resulting elapsed time. Misaligned halfword/word accesses do not charge a data transaction. The current transaction model accounts for load shadow: a load overlaps following independent instructions, while a second ordinary read or a later dependent use exposes the remaining wait. Adjacent LWL/LWR partial reads targeting the same register are the exception: the second read issues without a stall, and the transaction deadline tracks completion of both fragments. The architectural one-instruction load delay remains separate: the immediately following instruction reads the old register value. A recent SCPH-5501 benchmark (PSX Wiki, September 2026) measured RAM `lw` at 958 counter ticks per 100 loop turns, versus 964 with three NOPs and 1058 with four; two RAM loads per turn cost 1475. BIOS `lw` measured 2945, versus 2971 with eight NOPs, while two BIOS loads cost 5447. The same test found that using an I/O/BIOS-loaded register in the delay slot costs no extra time, using it after one NOP adds about three cycles, and using it after two or more NOPs adds about four. An older PSX-SPX timing experiment reports a different saturation point for I/O loads (about two residual cycles after four NOPs). These results should not be collapsed into one guessed formula: the emulator must first reproduce the per-region benchmark patterns and preserve the distinct architectural load-delay rule. The host test suite now checks independent overlap, dependent-use stalls, second-read serialization, the architectural load-delay slot, and exception-time draining. Remaining refinements include measured per-region overlap limits, bus-conflict stalls, device-specific MMIO timing, programmable BIOS timing and instruction-cache hit/miss timing. Write-queue timing, device-specific MMIO timing, programmable BIOS timing and instruction-cache hit/miss timing also remain outstanding.

References:
- PSX-SPX CPU specifications (measured load timing): https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
- PSX-SPX memory control (DEV2/COM_DELAY timing controls): https://psx-spx.consoledev.net/dev/ps1/system/memorycontrol/
- Psy-Q Hardware Devrefs, section 2.5 (memory access timing): https://psx.arthus.net/sdk/Psy-Q/DOCS/Devrefs/Hardware.pdf
- PSX-SPX CPU specifications (measured load-shadow overlap): https://psx-spx.consoledev.net/dev/ps1/cpu/cpuspecifications/
- PSX Wiki CPU Load and Store Timing (SCPH-5501 hardware runs, September 2026): https://psx.wiki/tests/cpu-loads/

## Proposed module boundary

PsxBus owns or references:
- 2 MiB main RAM
- 1 KiB scratchpad
- 512 KiB BIOS image (read-only after loading)
- I/O device callbacks/register blocks
- interrupt controller state

Suggested API (names are provisional until reconciled with the existing CPU headers):
- psx_bus_init(bus, bios_data, bios_size)
- psx_bus_read8/read16/read32(bus, address, out_value)
- psx_bus_write8/write16/write32(bus, address, value)
- psx_bus_request_irq(bus, irq_bit)
- psx_bus_clear_irq(bus, irq_bit)

The CPU should depend on this interface rather than knowing individual peripheral register implementations. Alignment faults and load/store exception policy remain the CPU's responsibility; the bus reports unmapped/read-only accesses according to a documented result code. Instruction fetch from scratchpad must be rejected as a bus error.

## Interrupt controller

Registers:
- I_STAT at physical 0x1F801070 (16-bit status/acknowledge).
- I_MASK at physical 0x1F801074 (16-bit mask).

Interrupt sources:
- bit 0 VBlank
- bit 1 GPU
- bit 2 CD-ROM
- bit 3 DMA
- bits 4–6 timers 0–2
- bit 7 controller/memory card byte received
- bit 8 SIO
- bit 9 SPU
- bit 10 lightpen / PIO / DTL shared source
- bits 11–15 unused; upper 16 bits are not meaningful for this register.

Semantics:
- I_STAT request bits are edge-triggered: a source sets its pending bit on a false-to-true transition.
- Writing zero to an I_STAT bit acknowledges/clears that pending bit; writing one leaves it unchanged.
- I_MASK bits set to one enable the corresponding source.
- The external CPU interrupt request is asserted when (I_STAT & I_MASK) != 0 and is reflected in COP0 Cause bit 10.
- COP0 Cause bit 10 is a live reflection of the masked interrupt-controller output, not an independent software latch.
- CPU exception entry must still obey COP0 Status global interrupt enable and interrupt mask rules.
- Most peripheral sources also require acknowledgement in the peripheral itself. Correct order: acknowledge I_STAT first, then acknowledge the peripheral register, to avoid losing a new edge.
- VBlank and timer sources have different acknowledgement behavior from most peripheral sources; model each device's own condition separately.

## Implementation sequence
1. Add bus types and explicit segment/physical-address normalization helpers.
2. Add main RAM decode and its 8 MiB default mirror behavior.
3. Add scratchpad with its KUSEG/KSEG0-only aliases and non-executable fetch behavior.
4. Add BIOS loading, read-only behavior and configurable mirror policy.
5. Add I_STAT/I_MASK edge semantics and live IRQ-to-COP0 Cause bit 10 propagation.
6. Connect CPU loads/stores and exception handling to the bus.
7. Add device callbacks for DMA, GPU, CD-ROM, timers, SIO and SPU incrementally.

## Outstanding memory transaction state (CPU integration, initial stage)

The CPU now owns a dedicated `PsxCpuMemoryTransaction` member, with small, independently tested helpers to begin, advance and query an outstanding data-read transaction. `psx_cpu_reset()` clears this state along with the rest of the CPU. The state is deliberately separate from `load_delay_pending` / `load_delay_value`: the former tracks physical bus work still in flight, while the latter preserves the R3000A architectural one-instruction load delay. `psx_cpu_memory_transaction_begin()` converts the region access cost (which includes the issuing instruction cycle) into remaining post-issue cycles. Advancing is saturating, and a pending transaction exposes its remaining cycles as a wait only when the next operation consumes the result or starts another read.

Initial CPU integration is now active: a data read issues in one CPU cycle and leaves the remaining access latency in `PsxCpuMemoryTransaction`. Independent instructions advance that transaction while continuing to execute. A dependent GPR consumer waits for the remaining latency, while the architectural load-delay instruction still reads the old value without a dependency stall. A second ordinary data read waits for the first transaction to retire before starting its own; an adjacent LWL/LWR pair to the same destination bypasses that serialization and preserves the later of the two completion deadlines. The CPU reports all such elapsed cycles through `last_step_cycles`, so the existing machine scheduler advances timers, GPU, CD-ROM, SPU, GTE and HI/LO through the same shared clock exactly once. This is an initial model: interrupt and synchronous-exception entry now drain any outstanding read and advance the shared machine clock for the remaining cycles; additional LWL/LWR address-pair and bus-boundary cases, device-specific read/write behavior, instruction-cache timing and write-queue contention still require validation.

## Load-shadow timing validation

Continue validating the partial load-overlap model with instruction-sequence tests for: a load followed by 0–8 independent NOPs; a load followed by a dependent read in the architectural delay slot; a dependent read after 1, 2 and 5 NOPs; two consecutive loads; RAM versus I/O versus BIOS; and a load followed by a store. Compare total elapsed machine cycles against the SCPH-5501 measurements above, not just `last_step_cycles` for the load instruction. Also verify that GTE/HI-LO work and machine peripherals advance during every inserted stall. Basic hardware-IRQ and synchronous-overflow tests now verify that exception entry drains the outstanding bus read, retires the pending load and advances peripherals without double-counting cycles; broader exception-priority and device-interaction cases remain to be tested.

## Required tests
- KUSEG/KSEG0/KSEG1 RAM aliases resolve to the same physical backing byte.
- Main RAM mirrors across the first 8 MiB by default, including boundary addresses.
- Scratchpad works in KUSEG and KSEG0 aliases but does not alias through KSEG1.
- Instruction fetch from scratchpad reports a bus error.
- Scratchpad boundaries and all supported access widths.
- BIOS reads succeed; BIOS writes do not alter ROM contents.
- BIOS high mirror is absent by default and follows the configured memory-control setting when implemented.
- I_STAT write-zero-to-clear semantics preserve unrelated pending bits.
- A held-high source does not generate repeated edges without a low-to-high transition.
- Peripheral acknowledgement ordering permits a new edge to be captured.
- I_MASK gates the CPU IRQ line; Cause bit 10 follows the masked controller output.
- Multiple simultaneous IRQ sources remain pending independently.
- COP0 does not take an interrupt when global IE or the relevant mask is disabled.

## References
- PSX-SPX memory map: https://psx-spx.consoledev.net/memorymap/
- PSX-SPX I/O map: https://psx-spx.consoledev.net/iomap/
- PSX-SPX interrupts: https://psx-spx.consoledev.net/interrupts/
- KallistiOS Dreamcast SDK: https://github.com/KallistiOS/KallistiOS

This document combines implemented behavior with planned design. The sections above identify which bus and timing behaviors are implemented and which remain incomplete; they are not a claim that every listed device or interrupt behavior is finished.
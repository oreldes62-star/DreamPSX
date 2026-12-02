# SPU FIFO RAM service — milestone 4.60

## Delivered

- Added `psx_spu_fifo_service`, an explicit bounded service primitive between
  the 32-halfword transfer FIFO and the 512 KiB SPU RAM.
- Transfer mode 2 drains FIFO words into SPU RAM.
- Transfer mode 3 fills FIFO words from SPU RAM and stops cleanly when full.
- Both directions advance the SPU transfer address by two bytes per word and
  wrap at the end of SPU RAM.
- The caller supplies the service budget. The helper deliberately does not
  invent a hardware cadence or advance emulated time.
- In SPUCNT DMA-write mode, CPU writes to the transfer-data port enqueue FIFO
  halfwords; in DMA-read mode, CPU reads dequeue them. FIFO-mode accesses do
  not advance the SPU RAM transfer address.
- The existing manual channel-4 DMA path now services two FIFO halfwords per
  32-bit DMA word, preserving the established manual-transfer data path.

## Regression coverage

- FIFO-to-RAM and RAM-to-FIFO ordering.
- Transfer-address wraparound at the end of SPU RAM.
- Empty FIFO and full FIFO back-pressure.
- No address advance when no word can be serviced.
- Invalid arguments.
- CPU transfer-data port FIFO enqueue/dequeue behavior and stable RAM address.
- Manual channel-4 DMA still writes the expected SPU RAM payload in both
  directions after FIFO service.

## Remaining work

This is not yet the complete SPU DMA request-mode implementation. The bus
scheduler must still provide a hardware-appropriate asynchronous service
cadence, and DMA channel 4 SyncMode 1 must pause and resume as the SPU FIFO
request line changes. Manual DMA currently uses a bounded per-payload-word
service step; this is a compatibility bridge, not a claim of cycle-accurate
FIFO timing.


## Hardware-sized FIFO service block

- Added `psx_spu_fifo_service_block` as a bounded full-buffer service
  primitive. The transfer buffer is 16 32-bit words (32 halfwords): DMA-write
  drains a complete full buffer; DMA-read fills a completely empty buffer.
- This follows the documented ares SPU FIFO block behavior. It remains a
  caller-driven primitive: the machine scheduler still needs to call it at an
  appropriate SPU cadence, and channel-4 SyncMode 1 still needs pause/resume
  integration. No cycle timing is claimed by this helper.
- Regression tests cover both watermark edges, exact 32-halfword movement,
  transfer-address advancement, and the no-service cases.


## SPU status and complete transfer buffer

- Corrected SPUSTAT mapping: bit 7 mirrors SPUCNT bit 5; bit 8 is the
  DMA-write request and bit 9 is the DMA-read request. They are no longer
  collapsed into one synthetic bit.
- The service-block helper now treats the transfer buffer as 16 32-bit words
  (32 halfwords), matching the PSX-SPX DMA description. It drains a complete
  full buffer for DMA-write mode or fills an empty buffer for DMA-read mode.
- Request timing between blocks is still not modeled; the documented SPU
  re-request delay must be added to the emulated scheduler before claiming
  cycle-accurate request-mode DMA.


## SPUSTAT DREQ bit correction

- SPUSTAT bit 7 mirrors SPUCNT bit 5; it is not the direction-specific FIFO
  request signal.
- SPUSTAT bit 8 reports DMA-write request and bit 9 reports DMA-read request.
  The implementation and tests now keep these outputs separate.
- The current request-level thresholds remain a simplified FIFO model. The
  inter-block re-request delay (roughly 940–1165 SPU clocks in the PSX-SPX
  reference) is not yet scheduled, so this is not cycle-accurate DMA pacing.


## Direction-specific DMA request levels

- Corrected the FIFO request predicate to reflect the direction of data flow:
  DMA-write (main RAM to SPU) is requested while the 32-halfword input FIFO
  has free space; DMA-read (SPU to main RAM) is requested while the output
  FIFO contains at least one halfword.
- SPUSTAT bit 7 remains the SPUCNT bit-5 mirror. Bits 8 and 9 are the distinct
  DMA-write and DMA-read request indications.
- The request predicate is a level model only. The SPU's delayed initial
  request and refill cadence after a 32-halfword block still require scheduled
  emulation and are not represented as cycle-accurate behavior yet.


## Channel 4 request-mode block stepping

- Added `psx_dma_execute_spu_request_block` as a resumable channel-4
  SyncMode=1 endpoint. It checks the direction-specific SPU DREQ before
  moving data and transfers no more than the available 32-halfword FIFO
  capacity (16 32-bit DMA words) per call.
- If a programmed block is larger than one FIFO slice, the remaining word
  count is retained in the DMA controller. A call made while DREQ is low
  leaves MADR, BCR, CHCR, counters, and completion IRQ unchanged.
- RAM-to-SPU fills the FIFO; the SPU-side block service drains it into SPU
  RAM. SPU-to-RAM refills an empty FIFO from SPU RAM and drains it to main RAM.
  The block counter is decremented only after the programmed block finishes;
  channel completion and DICR IRQ occur only after the final block.
- Regression coverage exercises a 32-word RAM-to-SPU block paused after its
  first 16 words and resumed after FIFO service, plus a complete 16-word
  SPU-to-RAM block.
- The endpoint is now dispatched by the shared bus arbiter for channel-4
  SyncMode=1. An incomplete slice yields the DMA bus and re-queues the armed
  channel; `psx_bus_advance_dma_cycles` revisits SPU request-mode
  arbitration as shared system time advances.
- At a full RAM-to-SPU FIFO or empty SPU-to-RAM FIFO, the next request
  opportunity services one complete 32-halfword SPU buffer before resuming.
  Host integration coverage verifies a 32-word RAM-to-SPU block across two
  FIFO slices and checks the final SPU RAM byte lanes and completion IRQ.
- Added bus-arbiter regression coverage for the reverse direction: two
  16-word SPU-to-RAM blocks are read from SPU RAM into main RAM. The test checks
  halfword ordering, MADR/BCR updates, FIFO drain, the 1000-cycle pause between
  blocks, no premature DICR completion flag, and the final channel-4 event.
  The transfer-event snapshot describes the final 16-word FIFO slice, while
  the channel counters and RAM contents verify both blocks.
- The bus scheduler now counts a provisional 1000-system-cycle
  re-request delay after a request-mode FIFO slice yields. The regression test
  checks that the channel remains paused at 999 cycles and resumes at 1000.
  This midpoint is an approximation of the documented roughly 940–1165-cycle
  re-request interval; it is not yet a clock-domain-accurate SPU model, and
  initial request latency plus direction-specific variation remain future work.

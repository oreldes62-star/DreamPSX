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

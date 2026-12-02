# SPU FIFO RAM service — milestone 4.60

## Delivered

- Added `psx_spu_fifo_service`, an explicit bounded service primitive between
  the 32-word transfer FIFO and the 512 KiB SPU RAM.
- Transfer mode 2 drains FIFO words into SPU RAM.
- Transfer mode 3 fills FIFO words from SPU RAM and stops cleanly when full.
- Both directions advance the SPU transfer address by two bytes per word and
  wrap at the end of SPU RAM.
- The caller supplies the service budget. The helper deliberately does not
  invent a hardware cadence or advance emulated time.

## Regression coverage

- FIFO-to-RAM and RAM-to-FIFO ordering.
- Transfer-address wraparound at the end of SPU RAM.
- Empty FIFO and full FIFO back-pressure.
- No address advance when no word can be serviced.
- Invalid arguments.

## Remaining work

This is the data-path primitive, not yet the complete SPU DMA request-mode
implementation. The bus scheduler must still provide a hardware-appropriate
service cadence, and DMA channel 4 SyncMode 1 must pause and resume as the
SPU FIFO request line changes. The SPU transfer-data MMIO path also still
needs to be reconciled with FIFO semantics.

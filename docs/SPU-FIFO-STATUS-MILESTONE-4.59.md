# SPU FIFO request status — Milestone 4.59

SPUSTAT now exposes the modeled FIFO DMA request condition in bit 7.

## Implemented

- SPUSTAT continues to mirror the low six applied SPUCNT bits.
- In SPUCNT transfer mode 2 (DMA write), bit 7 is asserted while the FIFO
  occupancy is below the 8-halfword RAM-to-SPU low-water mark.
- In SPUCNT transfer mode 3 (DMA read), bit 7 is asserted while the FIFO
  occupancy reaches the 32-halfword FIFO capacity for SPU-to-RAM.
- In other transfer modes, bit 7 remains clear.
- SPUSTAT remains read-only.

## Scope and limitations

This exposes the existing FIFO model's request condition through SPUSTAT.
It does not yet connect the FIFO to the SPU transfer-data port or service
channel-4 SyncMode 1 request DMA. The FIFO stores 32 halfwords (16 DMA words). The directional request
conditions follow the block cadence used by established SPU implementations:
RAM-to-SPU requests below 8 queued halfwords; SPU-to-RAM requests when full.
Busy and IRQ status bits are not modeled by this milestone.

## Regression coverage

Tests verify both DMA directions, request assertion/deassertion as FIFO
occupancy crosses the directional low-water/full thresholds, and the existing read-only status behavior.

## Validation

The threshold correction is covered by host regression tests. CI validation is
tracked on the resulting commit.

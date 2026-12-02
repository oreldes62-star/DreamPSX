# DMA OTC channel 6 milestone 4.57

## Implemented

DreamPSX now implements the PlayStation ordering-table clear (OTC) DMA
endpoint on channel 6.

- Requires channel 6 DPCR enable, manual SyncMode 0, START and TRIGGER.
- Validates device-to-RAM direction and decrement mode.
- Writes a descending chain of aligned RAM pointers.
- Writes the 24-bit `0x00ffffff` terminator into the final entry.
- Updates the remaining BCR count and MADR progress on failure.
- Retires CHCR and raises the channel 6 DICR completion flag on success.
- Routes channel 6 through the common bus arbiter and records the transfer
  event, so the existing DMA IRQ path observes completion.

## Regression coverage

The DMA unit test checks a three-node table, pointer order, terminator,
register completion state and word counter. The machine-bus integration test
arms channel 6 through MMIO and verifies the generated table and recorded
arbitration event.

## Timing note

As with the existing GPU and CD-ROM DMA endpoints, this first OTC implementation
executes its payload synchronously when the channel wins arbitration. Per-word
DMA bus occupancy and contention timing remain future work; this milestone
establishes functional OTC semantics and integration, not cycle-perfect DMA.

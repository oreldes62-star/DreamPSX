# SPU DMA Channel 4 — Milestone 4.58

DreamPSX now routes channel 4 through the shared DMA bus arbiter for manual
transfers between main RAM and the SPU transfer-data port.

## Implemented

- Manual SyncMode 0 with START and TRIGGER validation.
- DPCR channel-4 enable validation.
- RAM-to-SPU direction using SPUCNT transfer mode 2.
- SPU-to-RAM direction using SPUCNT transfer mode 3.
- Correct packing/unpacking of two 16-bit SPU data-port accesses per 32-bit
  DMA payload word.
- Incrementing or decrementing main-RAM address according to CHCR.
- MADR/BCR progress, completion bookkeeping, and DICR channel-4 flag.
- Machine/bus integration tests for both transfer directions and payload data.

## Deliberate limitations

This is the first functional manual-mode endpoint. It currently executes the
programmed transfer synchronously once channel 4 wins arbitration. SPU FIFO
capacity, request-mode DREQ pacing, per-word bus occupancy, and cycle-accurate
SPU DMA timing remain future work. Invalid SPUCNT transfer modes fail the
attempt without falsely completing the DMA channel.

## Validation

The host CI workflow was triggered for commit
`5af5de528f05f9b9973743d767fcdc3de28be915`. Its result must be checked before
calling this milestone validated.

## Additional regression coverage

A focused DMA test now exercises the endpoint independently of the machine bus:
- Two-word RAM-to-SPU transfer and exact byte order in SPU RAM.
- Two-word SPU-to-RAM transfer and exact reconstructed 32-bit words.
- MADR advancement, BCR completion, CHCR retirement, and channel-4 DICR flag.
- Rejection of a transfer when SPUCNT selects the wrong direction, preserving
  the first RAM address and the pending CHCR request.

These checks complement the machine/bus integration tests.

- SPU RAM cursor wrap at the 512 KiB boundary during a multiword DMA burst.

## Chopping-window support

Channel 4 manual DMA now also supports CHCR chopping windows. Each window
moves up to the encoded power-of-two number of 32-bit payload words, advances
MADR, updates the remaining BCR word count, and leaves CHCR active until the
last window. The bus scheduler records the DMA/CPU window state using the
shared chopping timing mechanism already used by the GPU channel.

Focused tests cover a three-word transfer split into a two-word window and a
one-word final window, including payload count and completion IRQ behavior.

Request-mode SyncMode 1 is still deliberately not serviced for SPU: a proper
implementation needs an SPU FIFO/DREQ model so DMA can pause and resume at
hardware request boundaries. The current SPU transfer-data port accesses SPU
RAM directly and does not yet expose FIFO occupancy or DREQ.

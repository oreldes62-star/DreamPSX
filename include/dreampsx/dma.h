#ifndef DREAMPSX_DMA_H
#define DREAMPSX_DMA_H

#include <stdbool.h>
#include <stdint.h>
#include "dreampsx/memory.h"
#include "dreampsx/gpu.h"
#include "dreampsx/cdrom.h"
#include "dreampsx/spu.h"

#define PSX_DMA_BASE_ADDR 0x1f801080u
#define PSX_DMA_DPCR_ADDR 0x1f8010f0u
#define PSX_DMA_DICR_ADDR 0x1f8010f4u
#define PSX_DMA_CHANNEL_COUNT 7u
/* Provisional endpoint re-request delays in PS1 system cycles. */
#define PSX_DMA_SPU_REQUEST_RETRY_CYCLES 1000u
#define PSX_DMA_GPU_REQUEST_RETRY_CYCLES 8u
#define PSX_DMA_GPU_REQUEST_WINDOW_WORDS 16u

typedef struct {
    uint32_t madr;
    uint32_t bcr;
    uint32_t chcr;
} PsxDmaChannel;

typedef struct {
    uint64_t sequence;
    uint64_t payload_words;
    uint64_t packet_headers;
    uint8_t channel;
    uint8_t sync_mode;
    bool ram_to_device;
    bool completed;
} PsxDmaTransferEvent;

typedef struct {
    PsxDmaChannel channel[PSX_DMA_CHANNEL_COUNT];
    uint32_t dpcr;
    uint32_t dicr;
    bool direct;                /* mode allege : listes et images envoyees d'un coup au GPU, sans passer par sa petite file */
    uint32_t queued_mask;
    uint32_t active_mask;
    uint64_t data_words_transferred;
    uint64_t manual_words_transferred;
    uint64_t request_words_transferred;
    uint64_t linked_list_words_transferred;
    uint64_t cdrom_words_transferred;
    uint32_t spu_request_block_words_remaining;
    uint32_t spu_request_delay_cycles_remaining;
    uint32_t gpu_request_delay_cycles_remaining;
    uint32_t gpu_request_block_size;
    uint32_t gpu_request_blocks_remaining;
    uint32_t gpu_manual_start_address;
    uint32_t gpu_manual_next_address;
    uint32_t gpu_manual_words_remaining;
    bool gpu_manual_fifo_active;
    bool gpu_manual_fifo_waiting;
    uint64_t linked_list_headers_read;
    uint32_t gpu_linked_header_address;
    uint32_t gpu_linked_payload_address;
    uint32_t gpu_linked_next_header;
    uint32_t gpu_linked_payload_remaining;
    uint32_t gpu_linked_packet_count;
    uint32_t gpu_linked_total_words;
    uint32_t gpu_linked_recent_headers[8];
    uint8_t gpu_linked_recent_index;
    bool gpu_linked_fifo_active;
    bool gpu_linked_fifo_waiting;
    uint64_t chopping_payload_before;
    uint64_t chopping_headers_before;
    uint32_t chopping_control;
    uint32_t chopping_cpu_cycles_remaining;
    uint32_t chopping_dma_cycles_remaining;
    uint32_t chopping_window_words_remaining;
    uint32_t chopping_window_words_total;
    bool chopping_in_progress;
    bool chopping_completion_pending;
    PsxDmaTransferEvent last_transfer;
    bool initialized;
} PsxDmaController;

void psx_dma_reset(PsxDmaController *dma);
bool psx_dma_init(PsxDmaController *dma);
bool psx_dma_read32(const PsxDmaController *dma, uint32_t address,
                    uint32_t *value);
bool psx_dma_write32(PsxDmaController *dma, uint32_t address,
                     uint32_t value);
/* CHCR chopping controls: DMA window is words; CPU window is cycles. */
bool psx_dma_chopping_enabled(uint32_t control);
uint32_t psx_dma_chopping_dma_window(uint32_t control);
uint32_t psx_dma_chopping_cpu_window(uint32_t control);
/* DPCR channel controls: priority is 0..7, enable is the field's bit 3. */
bool psx_dma_channel_enabled(const PsxDmaController *dma, unsigned channel);
unsigned psx_dma_channel_priority(const PsxDmaController *dma, unsigned channel);
/* Select the enabled pending channel with best priority (0 is highest); -1 if none. */
int psx_dma_select_channel(const PsxDmaController *dma, uint32_t pending_mask);
/* Build a request mask from CHCR start conditions, even if DPCR disables a channel. */
uint32_t psx_dma_pending_mask(const PsxDmaController *dma);
/* Queue a channel request, inspect the queue, and take the best enabled channel. */
bool psx_dma_enqueue_channel(PsxDmaController *dma, unsigned channel);
uint32_t psx_dma_queued_mask(const PsxDmaController *dma);
int psx_dma_take_channel(PsxDmaController *dma);
/* Rebuild the queued mask from current CHCR request conditions. */
void psx_dma_refresh_queue(PsxDmaController *dma);
/* Atomically move the highest-priority queued request into the active state. */
int psx_dma_begin_channel(PsxDmaController *dma);
/* Return an unsuccessful in-flight request to the pending queue. */
void psx_dma_abort_channel(PsxDmaController *dma, unsigned channel);
uint32_t psx_dma_active_mask(const PsxDmaController *dma);
/* Successful DMA payload words and linked-list packet headers observed. */
uint64_t psx_dma_data_words_transferred(const PsxDmaController *dma);
uint64_t psx_dma_manual_words_transferred(const PsxDmaController *dma);
uint64_t psx_dma_request_words_transferred(const PsxDmaController *dma);
uint64_t psx_dma_linked_list_words_transferred(const PsxDmaController *dma);
uint64_t psx_dma_cdrom_words_transferred(const PsxDmaController *dma);
uint64_t psx_dma_linked_list_headers_read(const PsxDmaController *dma);
/* Snapshot the most recently attempted endpoint transfer; false before first event. */
bool psx_dma_last_transfer_event(const PsxDmaController *dma,
                                 PsxDmaTransferEvent *event);
/* Record one DMA endpoint attempt using cumulative counter deltas. */
void psx_dma_record_transfer_event(PsxDmaController *dma, unsigned channel,
                                   uint32_t control,
                                   uint64_t payload_before,
                                   uint64_t headers_before,
                                   bool completed);
/* Retire a successfully completed channel and latch its DICR completion flag. */
bool psx_dma_complete_channel(PsxDmaController *dma, unsigned channel);
/* Execute one channel-2 manual DMA chopping window. The caller must
 * schedule subsequent windows after the decoded CPU window has elapsed.
 * completed is set when the programmed word count reaches zero. */
bool psx_dma_execute_gpu_manual_window(PsxDmaController *dma,
                                       PsxMemory *memory, PsxGpu *gpu,
                                       bool *completed);
/* Bus-facing manual RAM-to-GP0 window. Accepted words advance a
 * persistent cursor; a full FIFO yields without losing the next source word. */
bool psx_dma_execute_gpu_manual_fifo_window(PsxDmaController *dma,
                                             PsxMemory *memory, PsxGpu *gpu,
                                             uint32_t max_words,
                                             bool *completed);
/* Execute a triggered channel-2 manual RAM-to-GP0 transfer. */
bool psx_dma_execute_gpu_manual(PsxDmaController *dma,
                                 PsxMemory *memory, PsxGpu *gpu);
/* Execute one bounded FIFO-backed channel-2 linked-list service window.
 * completed is true only after the terminal packet's payload is accepted. */
bool psx_dma_execute_gpu_linked_list_fifo_window(PsxDmaController *dma,
                                                  PsxMemory *memory,
                                                  PsxGpu *gpu,
                                                  uint32_t max_words,
                                                  bool *completed);
/* Execute channel-2 RAM-to-GP0 linked-list mode (legacy synchronous path). */
bool psx_dma_execute_gpu_linked_list(PsxDmaController *dma,
                                     PsxMemory *memory, PsxGpu *gpu);
/* Execute one bounded channel-2 request-mode service window. The caller
 * schedules another window after the bus is released; completed is set only
 * when all programmed BCR blocks have been transferred. */
bool psx_dma_execute_gpu_request_window(PsxDmaController *dma,
                                         PsxMemory *memory, PsxGpu *gpu,
                                         uint32_t max_words,
                                         bool *completed);
/* Bus-facing request window: stage RAM-to-GP0 words in the bounded FIFO.
 * The legacy endpoint API above retains immediate-consumption semantics. */
bool psx_dma_execute_gpu_request_window_fifo(PsxDmaController *dma,
                                              PsxMemory *memory, PsxGpu *gpu,
                                              uint32_t max_words,
                                              bool *completed);
/* Execute the complete channel-2 request/block transfer synchronously. */
bool psx_dma_execute_gpu_request(PsxDmaController *dma,
                                  PsxMemory *memory, PsxGpu *gpu);

/* Execute channel-3 CD-ROM burst transfer from the data FIFO to RAM. */
/* Execute one bounded DMA3 CD-ROM FIFO-to-RAM window. MADR/BCR advance
 * after each committed word; completed is true only on final retirement. */
/* Deferred variant copies a bounded window but leaves CHCR/DICR retirement
 * to the bus scheduler after the simulated transfer interval. */
bool psx_dma_execute_cdrom_window_deferred(PsxDmaController *dma,
                                           PsxMemory *memory, PsxCdrom *cdrom,
                                           uint32_t max_words,
                                           bool *completed);
bool psx_dma_execute_cdrom_window(PsxDmaController *dma, PsxMemory *memory,
                                  PsxCdrom *cdrom, uint32_t max_words,
                                  bool *completed);
bool psx_dma_execute_cdrom(PsxDmaController *dma, PsxMemory *memory,
                           PsxCdrom *cdrom);
/* Execute channel-6 OTC mode: build a descending ordering table in RAM. */
bool psx_dma_execute_otc(PsxDmaController *dma, PsxMemory *memory);
/* Execute channel-4 manual DMA between RAM and SPU transfer-data port. */
bool psx_dma_execute_spu_manual_window(PsxDmaController *dma,
                                       PsxMemory *memory, PsxSpu *spu,
                                       bool *completed);
bool psx_dma_execute_spu_manual(PsxDmaController *dma, PsxMemory *memory,
                                PsxSpu *spu);
/* Advance channel-4 request mode by one DREQ-permitted FIFO slice. A false
 * completed result means the channel remains armed and may be resumed later. */
bool psx_dma_execute_spu_request_block(PsxDmaController *dma,
                                       PsxMemory *memory, PsxSpu *spu,
                                       bool *completed);

/* True when DICR's master interrupt condition is asserted. */
bool psx_dma_irq_output(const PsxDmaController *dma);

#endif

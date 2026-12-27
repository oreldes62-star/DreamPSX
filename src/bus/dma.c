#include <string.h>
#include "dreampsx/dma.h"
#include "dreampsx/gpu_hw.h"

static inline bool dma_read32(const PsxMemory *memory, uint32_t address, uint32_t *value)
{
    if (address < PSX_RAM_SIZE && !(address & 3u)) { *value = *(const uint32_t *)(const void *)(memory->ram + address); return true; }
    return psx_memory_read32(memory, address, value);
}

/* Fin d'une liste chainee GPU : le materiel s'arrete des que le bit 23 de l'adresse suivante vaut 1 (0xffffff n'est que la valeur habituelle). */
static bool dma_list_end(uint32_t next) { return (next & 0x00800000u) != 0u; }

/* Sens RAM -> GPU : GP1(04h) = 2 (CPU vers GP0) ou 1 (FIFO : demande tant que la file n'est pas pleine). */
static bool dma_gpu_accepts_ram(const PsxGpu *gpu) { return gpu->dma_direction == 2u || gpu->dma_direction == 1u; }

void psx_dma_reset(PsxDmaController *dma)
{
    if (!dma) return;
    for (unsigned i = 0u; i < PSX_DMA_CHANNEL_COUNT; ++i) {
        dma->channel[i].madr = 0u;
        dma->channel[i].bcr = 0u;
        dma->channel[i].chcr = 0u;
    }
    dma->dpcr = 0x07654321u;
    dma->dicr = 0u;
    dma->queued_mask = 0u;
    dma->active_mask = 0u;
    dma->data_words_transferred = 0u;
    dma->manual_words_transferred = 0u;
    dma->request_words_transferred = 0u;
    dma->linked_list_words_transferred = 0u;
    dma->cdrom_words_transferred = 0u;
    dma->spu_request_block_words_remaining = 0u;
    dma->spu_request_delay_cycles_remaining = 0u;
    dma->gpu_request_delay_cycles_remaining = 0u;
    dma->gpu_request_block_size = 0u;
    dma->gpu_request_blocks_remaining = 0u;
    dma->gpu_manual_start_address = 0u;
    dma->gpu_manual_next_address = 0u;
    dma->gpu_manual_words_remaining = 0u;
    dma->gpu_manual_fifo_active = false;
    dma->gpu_manual_fifo_waiting = false;
    dma->linked_list_headers_read = 0u;
    dma->gpu_linked_header_address = 0u;
    dma->gpu_linked_payload_address = 0u;
    dma->gpu_linked_next_header = 0u;
    dma->gpu_linked_payload_remaining = 0u;
    dma->gpu_linked_packet_count = 0u;
    dma->gpu_linked_total_words = 0u;
    for (unsigned i = 0u; i < 8u; ++i)
        dma->gpu_linked_recent_headers[i] = 0xffffffffu;
    dma->gpu_linked_recent_index = 0u;
    dma->gpu_linked_fifo_active = false;
    dma->gpu_linked_fifo_waiting = false;
    dma->chopping_payload_before = 0u;
    dma->chopping_headers_before = 0u;
    dma->chopping_control = 0u;
    dma->chopping_cpu_cycles_remaining = 0u;
    dma->chopping_dma_cycles_remaining = 0u;
    dma->chopping_window_words_remaining = 0u;
    dma->chopping_window_words_total = 0u;
    dma->chopping_in_progress = false;
    dma->chopping_completion_pending = false;
    dma->last_transfer.sequence = 0u;
    dma->last_transfer.payload_words = 0u;
    dma->last_transfer.packet_headers = 0u;
    dma->last_transfer.channel = 0u;
    dma->last_transfer.sync_mode = 0u;
    dma->last_transfer.ram_to_device = false;
    dma->last_transfer.completed = false;
}

bool psx_dma_init(PsxDmaController *dma)
{
    if (!dma) return false;
    dma->initialized = true;
    psx_dma_reset(dma);
    return true;
}

bool psx_dma_chopping_enabled(uint32_t control)
{
    return (control & (1u << 8u)) != 0u;
}

uint32_t psx_dma_chopping_dma_window(uint32_t control)
{
    return 1u << ((control >> 16u) & 7u);
}

uint32_t psx_dma_chopping_cpu_window(uint32_t control)
{
    return 1u << ((control >> 20u) & 7u);
}

bool psx_dma_channel_enabled(const PsxDmaController *dma, unsigned channel)
{
    if (!dma || !dma->initialized || channel >= PSX_DMA_CHANNEL_COUNT)
        return false;
    return (dma->dpcr & (1u << (channel * 4u + 3u))) != 0u;
}

unsigned psx_dma_channel_priority(const PsxDmaController *dma, unsigned channel)
{
    if (!dma || !dma->initialized || channel >= PSX_DMA_CHANNEL_COUNT)
        return 0u;
    return (unsigned)((dma->dpcr >> (channel * 4u)) & 7u);
}

int psx_dma_select_channel(const PsxDmaController *dma, uint32_t pending_mask)
{
    int selected = -1;
    unsigned best_priority = 8u;

    if (!dma || !dma->initialized) return -1;
    pending_mask &= (1u << PSX_DMA_CHANNEL_COUNT) - 1u;

    for (unsigned channel = 0u; channel < PSX_DMA_CHANNEL_COUNT; ++channel) {
        if ((pending_mask & (1u << channel)) == 0u ||
            !psx_dma_channel_enabled(dma, channel))
            continue;

        const unsigned priority = psx_dma_channel_priority(dma, channel);
        /* Lower DPCR priority numbers win; channel order breaks ties. */
        if (priority < best_priority) {
            best_priority = priority;
            selected = (int)channel;
        }
    }
    return selected;
}

uint32_t psx_dma_pending_mask(const PsxDmaController *dma)
{
    uint32_t pending = 0u;

    if (!dma || !dma->initialized) return 0u;
    for (unsigned channel = 0u; channel < PSX_DMA_CHANNEL_COUNT; ++channel) {
        const uint32_t control = dma->channel[channel].chcr;
        const unsigned sync_mode = (unsigned)((control >> 9u) & 3u);

        /* A pending request is a CHCR device request, independent of
         * DPCR arbitration enable. Keeping disabled requests visible lets
         * the scheduler select them as soon as software enables the channel. */
        if ((control & (1u << 24u)) == 0u || sync_mode == 3u)
            continue;

        /* Manual mode needs both START and TRIGGER; other modes need START. */
        if (sync_mode == 0u && (control & (1u << 28u)) == 0u)
            continue;
        pending |= 1u << channel;
    }
    return pending;
}

bool psx_dma_enqueue_channel(PsxDmaController *dma, unsigned channel)
{
    if (!dma || !dma->initialized || channel >= PSX_DMA_CHANNEL_COUNT)
        return false;
    dma->queued_mask |= 1u << channel;
    return true;
}

uint32_t psx_dma_queued_mask(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->queued_mask & ((1u << PSX_DMA_CHANNEL_COUNT) - 1u);
}

void psx_dma_refresh_queue(PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return;
    /* CHCR is authoritative: refresh both additions and cancellations. */
    dma->queued_mask = psx_dma_pending_mask(dma) & ~dma->active_mask;
}

int psx_dma_take_channel(PsxDmaController *dma)
{
    const int selected = psx_dma_select_channel(dma, psx_dma_queued_mask(dma));
    if (selected < 0) return -1;
    dma->queued_mask &= ~(1u << (unsigned)selected);
    return selected;
}

int psx_dma_begin_channel(PsxDmaController *dma)
{
    int selected;
    if (!dma || !dma->initialized) return -1;
    /* The PS1 DMA controller owns one transfer bus at a time. Do not
     * claim another channel until the current channel completes or aborts. */
    if (dma->active_mask != 0u) return -1;
    selected = psx_dma_select_channel(dma, dma->queued_mask);
    if (selected < 0) return -1;
    dma->queued_mask &= ~(1u << (unsigned)selected);
    dma->active_mask |= 1u << (unsigned)selected;
    return selected;
}

void psx_dma_abort_channel(PsxDmaController *dma, unsigned channel)
{
    if (!dma || !dma->initialized || channel >= PSX_DMA_CHANNEL_COUNT)
        return;
    dma->active_mask &= ~(1u << channel);
    /* Keep an aborted request pending only while CHCR still requests it. */
    if (psx_dma_pending_mask(dma) & (1u << channel))
        dma->queued_mask |= 1u << channel;
}

uint32_t psx_dma_active_mask(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->active_mask & ((1u << PSX_DMA_CHANNEL_COUNT) - 1u);
}

uint64_t psx_dma_data_words_transferred(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->data_words_transferred;
}

uint64_t psx_dma_manual_words_transferred(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->manual_words_transferred;
}

uint64_t psx_dma_request_words_transferred(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->request_words_transferred;
}

uint64_t psx_dma_linked_list_words_transferred(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->linked_list_words_transferred;
}

uint64_t psx_dma_cdrom_words_transferred(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->cdrom_words_transferred;
}

uint64_t psx_dma_linked_list_headers_read(const PsxDmaController *dma)
{
    if (!dma || !dma->initialized) return 0u;
    return dma->linked_list_headers_read;
}

bool psx_dma_last_transfer_event(const PsxDmaController *dma,
                                 PsxDmaTransferEvent *event)
{
    if (!dma || !dma->initialized || !event ||
        dma->last_transfer.sequence == 0u)
        return false;
    *event = dma->last_transfer;
    return true;
}

void psx_dma_record_transfer_event(PsxDmaController *dma, unsigned channel,
                                   uint32_t control,
                                   uint64_t payload_before,
                                   uint64_t headers_before,
                                   bool completed)
{
    if (!dma || !dma->initialized || channel >= PSX_DMA_CHANNEL_COUNT)
        return;
    ++dma->last_transfer.sequence;
    dma->last_transfer.channel = (uint8_t)channel;
    dma->last_transfer.sync_mode = (uint8_t)((control >> 9u) & 3u);
    dma->last_transfer.ram_to_device = (control & 1u) != 0u;
    /* DMA3's public transfer event is channel-local: other DMA channels
     * may legitimately use the bus while CD-ROM waits for its next sector. */
    dma->last_transfer.payload_words = channel == 3u
        ? dma->cdrom_words_transferred - payload_before
        : dma->data_words_transferred - payload_before;
    dma->last_transfer.packet_headers =
        dma->linked_list_headers_read - headers_before;
    dma->last_transfer.completed = completed;
}

bool psx_dma_complete_channel(PsxDmaController *dma, unsigned channel)
{
    if (!dma || !dma->initialized || channel >= PSX_DMA_CHANNEL_COUNT)
        return false;

    /* START/BUSY and the manual trigger are cleared only on successful
     * completion; a failed device transfer must leave the request intact. */
    dma->channel[channel].chcr &= ~((1u << 24u) | (1u << 28u));
    dma->queued_mask &= ~(1u << channel);
    dma->active_mask &= ~(1u << channel);
    /* le drapeau ne s'allume que si l'interruption du canal est autorisee a cet instant ; sinon un jeu qui l'autorise plus tard recevrait
     * la fin d'un vieux transfert (Tomb Raider croyait une image de video deja prete) */
    if ((dma->dicr & (1u << (16u + channel))) != 0u) dma->dicr |= 1u << (24u + channel);
    return true;
}

bool psx_dma_read32(const PsxDmaController *dma, uint32_t address,
                    uint32_t *value)
{
    uint32_t offset;
    unsigned channel;
    unsigned reg;

    if (!dma || !dma->initialized || !value ||
        address < PSX_DMA_BASE_ADDR || address > PSX_DMA_DICR_ADDR ||
        (address & 3u) != 0u)
        return false;

    offset = address - PSX_DMA_BASE_ADDR;
    if (offset < 0x70u) {
        channel = offset / 0x10u;
        reg = (offset & 0x0fu) / 4u;
        if (channel >= PSX_DMA_CHANNEL_COUNT) return false;
        if (reg == 0u) *value = dma->channel[channel].madr;
        else if (reg == 1u) *value = dma->channel[channel].bcr;
        else if (reg == 2u) *value = dma->channel[channel].chcr;
        else return false;
        return true;
    }
    if (address == PSX_DMA_DPCR_ADDR) {
        *value = dma->dpcr;
        return true;
    }
    if (address == PSX_DMA_DICR_ADDR) {
        const uint32_t channel_flags = (dma->dicr >> 24u) & 0x7fu;
        const uint32_t channel_enables = (dma->dicr >> 16u) & 0x7fu;
        const bool master_irq =
            (dma->dicr & (1u << 15u)) != 0u ||
            ((dma->dicr & (1u << 23u)) != 0u &&
             (channel_flags & channel_enables) != 0u);
        *value = dma->dicr & 0x7fffffffu;
        if (master_irq) *value |= 1u << 31u;
        return true;
    }
    return false;
}

bool psx_dma_write32(PsxDmaController *dma, uint32_t address,
                     uint32_t value)
{
    uint32_t offset;
    unsigned channel;
    unsigned reg;

    if (!dma || !dma->initialized ||
        address < PSX_DMA_BASE_ADDR || address > PSX_DMA_DICR_ADDR ||
        (address & 3u) != 0u)
        return false;

    offset = address - PSX_DMA_BASE_ADDR;
    if (offset < 0x70u) {
        channel = offset / 0x10u;
        reg = (offset & 0x0fu) / 4u;
        if (channel >= PSX_DMA_CHANNEL_COUNT) return false;
        if (reg == 0u) dma->channel[channel].madr = value & 0x00fffffcu;
        else if (reg == 1u) {
            dma->channel[channel].bcr = value;
            if (channel == 2u) {
                dma->gpu_manual_start_address = 0u;
                dma->gpu_manual_next_address = 0u;
                dma->gpu_manual_words_remaining = 0u;
                dma->gpu_manual_fifo_active = false;
                dma->gpu_manual_fifo_waiting = false;
                dma->gpu_linked_header_address = 0u;
                dma->gpu_linked_payload_address = 0u;
                dma->gpu_linked_next_header = 0u;
                dma->gpu_linked_payload_remaining = 0u;
                dma->gpu_linked_packet_count = 0u;
                dma->gpu_linked_total_words = 0u;
                dma->gpu_linked_fifo_active = false;
                dma->gpu_linked_fifo_waiting = false;
                dma->gpu_request_delay_cycles_remaining = 0u;
                dma->chopping_window_words_remaining = 0u;
                dma->chopping_window_words_total = 0u;
                dma->gpu_request_block_size = 0u;
                dma->gpu_request_blocks_remaining = 0u;
            }
        } else if (reg == 2u) {
            if (channel == 2u &&
                (dma->channel[channel].chcr & (1u << 24u)) == 0u &&
                (value & (1u << 24u)) != 0u) {
                dma->gpu_manual_start_address = 0u;
                dma->gpu_manual_next_address = 0u;
                dma->gpu_manual_words_remaining = 0u;
                dma->gpu_manual_fifo_active = false;
                dma->gpu_manual_fifo_waiting = false;
                dma->gpu_linked_header_address = 0u;
                dma->gpu_linked_payload_address = 0u;
                dma->gpu_linked_next_header = 0u;
                dma->gpu_linked_payload_remaining = 0u;
                dma->gpu_linked_packet_count = 0u;
                dma->gpu_linked_total_words = 0u;
                dma->gpu_linked_fifo_active = false;
                dma->gpu_linked_fifo_waiting = false;
                dma->gpu_request_delay_cycles_remaining = 0u;
                dma->chopping_window_words_remaining = 0u;
                dma->chopping_window_words_total = 0u;
                dma->gpu_request_block_size = 0u;
            }
            if (channel == 2u &&
                (dma->channel[channel].chcr & (1u << 24u)) == 0u &&
                (value & (1u << 24u)) != 0u)
                dma->gpu_request_blocks_remaining = 0u;
            dma->channel[channel].chcr = value;
        } else return false;
        return true;
    }
    if (address == PSX_DMA_DPCR_ADDR) {
        dma->dpcr = value & 0x0fffffffu;
        return true;
    }
    if (address == PSX_DMA_DICR_ADDR) {
        /* Control flags are writable; the low seven channel flags and the
         * master IRQ flag are write-one-to-clear status bits. */
        const uint32_t status_mask = 0x7f000000u;
        uint32_t flags = dma->dicr & status_mask & ~value;
        /* choix prudent : desactiver un canal oublie aussi son ancien drapeau (un jeu qui remet DICR a zero au demarrage ne doit pas
         * recevoir plus tard la fin d'un transfert fait par le BIOS) */
        flags &= (value & 0x007f0000u) << 8u;
        dma->dicr = flags | (value & 0x00ffffffu);
        return true;
    }
    return false;
}

/* Execute one chopped SyncMode 0 window. MADR and BCR are updated after
 * every successful word, so a failed endpoint leaves visible partial progress. */
bool psx_dma_execute_gpu_manual_window(PsxDmaController *dma,
                                       PsxMemory *memory, PsxGpu *gpu,
                                       bool *completed)
{
    PsxDmaChannel *channel;
    uint32_t control, remaining, window, count;
    int32_t step;
    bool ram_to_gpu;

    if (completed) *completed = false;
    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !gpu || !gpu->initialized || !completed)
        return false;

    channel = &dma->channel[2];
    control = channel->chcr;
    ram_to_gpu = (control & 1u) != 0u;
    if ((control & (1u << 24u)) == 0u ||
        (control & (1u << 28u)) == 0u ||
        ((control >> 9u) & 3u) != 0u ||
        !psx_dma_chopping_enabled(control) ||
        !psx_dma_channel_enabled(dma, 2u))
        return false;

    if (ram_to_gpu) {
        if (!dma_gpu_accepts_ram(gpu)) return false;
    } else if (gpu->dma_direction != 3u ||
               gpu->transfer_mode != PSX_GPU_TRANSFER_VRAM_TO_CPU) {
        return false;
    }

    remaining = channel->bcr & 0xffffu;
    if (remaining == 0u) remaining = 0x10000u;
    window = psx_dma_chopping_dma_window(control);
    count = remaining < window ? remaining : window;
    step = (control & 2u) != 0u ? -4 : 4;

    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t data;
        if (ram_to_gpu) {
            if (!dma_read32(memory, channel->madr, &data) ||
                !psx_gpu_gp0_write(gpu, data))
                return false;
        } else {
            if (gpu->transfer_mode != PSX_GPU_TRANSFER_VRAM_TO_CPU ||
                !psx_gpu_read_data(gpu, &data) ||
                !psx_memory_write32(memory, channel->madr, data))
                return false;
        }
        ++dma->data_words_transferred;
        ++dma->manual_words_transferred;
        channel->madr = (uint32_t)(channel->madr + step) & 0x00fffffcu;
        --remaining;
        channel->bcr = (channel->bcr & 0xffff0000u) | (remaining & 0xffffu);
    }

    if (remaining == 0u) {
        *completed = true;
        return psx_dma_complete_channel(dma, 2u);
    }
    return true;
}

/* Bus-facing manual RAM-to-GP0 service. Unlike the legacy synchronous
 * endpoint helper below, this path accepts only as many words as fit in the
 * bounded GP0 FIFO and retains its cursor across machine-clock retries. */
bool psx_dma_execute_gpu_manual_fifo_window(PsxDmaController *dma,
                                             PsxMemory *memory, PsxGpu *gpu,
                                             uint32_t max_words,
                                             bool *completed)
{
    PsxDmaChannel *channel;
    uint32_t control;
    int32_t step;

    if (completed) *completed = false;
    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !gpu || !gpu->initialized || !completed || max_words == 0u)
        return false;

    channel = &dma->channel[2];
    control = channel->chcr;
    if ((control & (1u << 24u)) == 0u ||
        (control & (1u << 28u)) == 0u ||
        (control & 1u) == 0u ||
        ((control >> 9u) & 3u) != 0u ||
        !psx_dma_channel_enabled(dma, 2u))
        return false;
    if (!dma_gpu_accepts_ram(gpu)) return false;

    if (!dma->gpu_manual_fifo_active) {
        uint32_t words = channel->bcr & 0xffffu;
        if (words == 0u) words = 0x10000u;
        dma->gpu_manual_start_address = channel->madr;
        dma->gpu_manual_next_address = channel->madr;
        dma->gpu_manual_words_remaining = words;
        dma->gpu_manual_fifo_active = true;
    }

    step = (control & 2u) != 0u ? -4 : 4;
    for (uint32_t i = 0u;
         i < max_words && dma->gpu_manual_words_remaining != 0u; ++i) {
        uint32_t data;
        if (!dma_read32(memory, dma->gpu_manual_next_address, &data))
            return false;
        if (!psx_gpu_gp0_enqueue(gpu, data)) break;

        dma->gpu_manual_next_address =
            (uint32_t)(dma->gpu_manual_next_address + step) & 0x00fffffcu;
        --dma->gpu_manual_words_remaining;
        ++dma->data_words_transferred;
        ++dma->manual_words_transferred;
    }

    if (dma->gpu_manual_words_remaining == 0u) {
        *completed = true;
        dma->gpu_manual_fifo_active = false;
        dma->gpu_manual_fifo_waiting = false;
        if (psx_dma_chopping_enabled(control)) {
            /* Chopped mode retires the channel only after this accepted
             * burst has consumed its scheduled DMA clocks and W-buffer flush. */
            channel->madr = dma->gpu_manual_next_address;
            channel->bcr &= 0xffff0000u;
            return true;
        }
        channel->madr = dma->gpu_manual_start_address;
        channel->bcr &= 0xffff0000u;
        return psx_dma_complete_channel(dma, 2u);
    }

    /* Expose partial transfer progress without losing the persistent
     * internal cursor needed to resume the first word not yet accepted. */
    channel->madr = dma->gpu_manual_next_address;
    channel->bcr = (channel->bcr & 0xffff0000u) |
                   (dma->gpu_manual_words_remaining & 0xffffu);
    return true;
}

/* Channel 2 manual mode: RAM-to-GP0 and GPUREAD-to-RAM. This is
 * intentionally synchronous; arbitration and cycle timing come later. */
bool psx_dma_execute_gpu_manual(PsxDmaController *dma,
                                 PsxMemory *memory, PsxGpu *gpu)
{
    PsxDmaChannel *channel;
    uint32_t control;
    uint32_t words;
    uint32_t address;
    int32_t step;
    bool ram_to_gpu;

    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !gpu || !gpu->initialized)
        return false;

    channel = &dma->channel[2];
    control = channel->chcr;
    ram_to_gpu = (control & 1u) != 0u;

    /* Manual sync mode requires start, trigger and channel-2 DPCR enable. */
    if ((control & (1u << 24u)) == 0u ||
        (control & (1u << 28u)) == 0u ||
        ((control >> 9u) & 3u) != 0u ||
        !psx_dma_channel_enabled(dma, 2u))
        return true;

    if (ram_to_gpu) {
        if (!dma_gpu_accepts_ram(gpu)) return false;
    } else {
        if (gpu->dma_direction != 3u ||
            gpu->transfer_mode != PSX_GPU_TRANSFER_VRAM_TO_CPU)
            return false;
    }

    words = channel->bcr & 0xffffu;
    if (words == 0u) words = 0x10000u;
    address = channel->madr;
    step = (control & 2u) != 0u ? -4 : 4;

    for (uint32_t i = 0u; i < words; ++i) {
        uint32_t data;
        if (ram_to_gpu) {
            if (!dma_read32(memory, address, &data))
                return false;
            if (!psx_gpu_gp0_write(gpu, data))
                return false;
        } else {
            /* GPUREAD returns zero when idle, so stop rather than fabricating
             * words after the image-transfer payload has been exhausted. */
            if (gpu->transfer_mode != PSX_GPU_TRANSFER_VRAM_TO_CPU)
                return false;
            if (!psx_gpu_read_data(gpu, &data) ||
                !psx_memory_write32(memory, address, data))
                return false;
        }
        ++dma->data_words_transferred;
        ++dma->manual_words_transferred;
        address = (uint32_t)(address + step) & 0x00fffffcu;
    }

    /* SyncMode 0 burst transfers leave MADR at its programmed start address. */
    channel->bcr &= 0xffff0000u;
    return psx_dma_complete_channel(dma, 2u);
}


/* Channel 2 GPU linked-list mode. Packet headers are never sent to GP0:
 * bits 31..24 contain the payload word count and bits 23..0 the next
 * header address. The all-ones 24-bit pointer terminates the chain. */
bool psx_dma_execute_gpu_linked_list(PsxDmaController *dma,
                                     PsxMemory *memory, PsxGpu *gpu)
{
    PsxDmaChannel *channel;
    uint32_t control;
    uint32_t address;
    uint32_t recent_addresses[8] = {
        0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu,
        0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu
    };
    uint32_t packet_count = 0u;
    uint32_t total_words = 0u;

    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !gpu || !gpu->initialized)
        return false;

    channel = &dma->channel[2];
    control = channel->chcr;

    /* Linked-list mode is device-directed RAM-to-GP0 only. CHCR bit 28
     * is a manual-mode trigger and is deliberately not required here. */
    if ((control & (1u << 24u)) == 0u ||
        (control & 1u) == 0u ||
        ((control >> 9u) & 3u) != 2u ||
        (dma->dpcr & (1u << 11u)) == 0u)
        return true;
    if (!dma_gpu_accepts_ram(gpu)) return false;

    address = channel->madr & 0x00fffffcu;
    for (;;) {
        uint32_t header;
        uint32_t count;
        uint32_t next;
        uint32_t payload_address;

        if (++packet_count > 65536u) return false;
        /* A small recent-address window catches short multi-packet cycles
         * without allocating a large visited-set on the Dreamcast stack. */
        for (uint32_t i = 0u; i < 8u; ++i)
            if (recent_addresses[i] == address) return false;
        recent_addresses[(packet_count - 1u) & 7u] = address;
        channel->madr = address;
        if (!dma_read32(memory, address, &header)) return false;
        ++dma->linked_list_headers_read;

        count = header >> 24u;
        next = header & 0x00ffffffu;
        payload_address = (address + 4u) & 0x00fffffcu;

        if (total_words > 1048576u - count) return false;
        for (uint32_t i = 0u; i < count; ++i) {
            uint32_t data;
            if (!dma_read32(memory, payload_address, &data) ||
                !psx_gpu_gp0_write(gpu, data))
                return false;
            payload_address = (payload_address + 4u) & 0x00fffffcu;
            ++total_words;
            ++dma->data_words_transferred;
            ++dma->linked_list_words_transferred;
        }

        if (dma_list_end(next)) {
            channel->madr = next;
            return psx_dma_complete_channel(dma, 2u);
        }
        if ((next & 3u) != 0u) return false;
        address = next;
    }
}


/* Bounded linked-list service. Traversal state lives in the DMA controller
 * so FIFO backpressure never loses a packet header or payload cursor. */
bool psx_dma_execute_gpu_linked_list_fifo_window(PsxDmaController *dma,
                                                  PsxMemory *memory,
                                                  PsxGpu *gpu,
                                                  uint32_t max_words,
                                                  bool *completed)
{
    PsxDmaChannel *channel;
    uint32_t accepted = 0u;

    if (completed) *completed = false;
    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !gpu || !gpu->initialized || !completed || max_words == 0u)
        return false;
    channel = &dma->channel[2];
    if ((channel->chcr & (1u << 24u)) == 0u ||
        (channel->chcr & 1u) == 0u ||
        ((channel->chcr >> 9u) & 3u) != 2u ||
        !psx_dma_channel_enabled(dma, 2u))
        return true;
    if (!dma_gpu_accepts_ram(gpu)) return false;
    if (dma->direct && !dma->gpu_linked_fifo_active) {
        /* Toute la liste d'un coup. Une liste qui revient sur elle-meme est coupee des que la boucle est reconnue (repere pose de plus en plus loin,
         * methode de Brent) : Tekken 3 en fabrique une au moment du K.O., et la suivre jusqu'a la limite figeait le jeu 0,3 s. */
        uint32_t address = channel->madr & 0x00fffffcu, packets = 0u, words = 0u;
        uint32_t mark = 0xffffffffu, span = 512u, left = 512u;
        bool polys = psx_gpu_gp0_polys_only(gpu);
        while (!dma_list_end(address) && packets < 65536u && words < 1048576u) {
            const uint32_t *node = (const uint32_t *)(const void *)(memory->ram + (address & (PSX_RAM_SIZE - 4u)));
            uint32_t header = *node, count;
            if (address == mark) { address = 0x00ffffffu; break; }
            if (--left == 0u) { mark = address; span *= 2u; left = span; }
            ++packets;
            while ((header >> 24u) == 0u && !dma_list_end(header) && packets < 65536u) {      /* case vide de la table de profondeur */
                address = header & 0x00fffffcu;
                node = (const uint32_t *)(const void *)(memory->ram + (address & (PSX_RAM_SIZE - 4u)));
                header = *node; ++packets;
            }
            count = header >> 24u;
            if (count != 0u) {
                if ((address & (PSX_RAM_SIZE - 1u)) + 4u + count * 4u > PSX_RAM_SIZE) return false;
                words += count;
                ++node;
                while (polys && count != 0u && (*node >> 29u) == 1u) {
                    const uint32_t size = psx_gpu_poly_words[(*node >> 26u) & 7u];
                    if (count < size || !psx_gpu_hw_poly(gpu, node)) break;
                    node += size; count -= size;
                }
                if (count != 0u) {
                    if (!psx_gpu_gp0_direct(gpu, node, count)) return false;
                    polys = psx_gpu_gp0_polys_only(gpu);
                }
            }
            address = header & 0x00ffffffu;
            if (!dma_list_end(address)) address &= 0x00fffffcu;
        }
        dma->linked_list_headers_read += packets;
        dma->data_words_transferred += words;
        dma->linked_list_words_transferred += words;
        dma->gpu_linked_fifo_waiting = false;
        channel->madr = address;
        *completed = true;
        return psx_dma_complete_channel(dma, 2u);
    }

    /* Keep FIFO backpressure state local to the endpoint service. A retry
     * while GP0 is still full must not reread RAM; once space is available,
     * clear the wait state and resume the saved payload cursor. */
    if (dma->gpu_linked_fifo_waiting) {
        if (psx_gpu_gp0_pending(gpu) >= PSX_GPU_GP0_FIFO_CAPACITY)
            return true;
        dma->gpu_linked_fifo_waiting = false;
    }

    if (!dma->gpu_linked_fifo_active) {
        dma->gpu_linked_fifo_active = true;
        dma->gpu_linked_header_address = channel->madr & 0x00fffffcu;
        dma->gpu_linked_payload_address = 0u;
        dma->gpu_linked_next_header = 0u;
        dma->gpu_linked_payload_remaining = 0u;
        dma->gpu_linked_packet_count = 0u;
        dma->gpu_linked_total_words = 0u;
        dma->gpu_linked_recent_index = 0u;
        for (uint32_t i = 0u; i < 8u; ++i)
            dma->gpu_linked_recent_headers[i] = 0xffffffffu;
    }

    while (accepted < max_words) {
        if (dma->gpu_linked_payload_remaining == 0u) {
            uint32_t header;
            const uint32_t address = dma->gpu_linked_header_address;
            if (dma_list_end(address)) {
                channel->madr = address;
                dma->gpu_linked_fifo_active = false;
                dma->gpu_linked_fifo_waiting = false;
                *completed = true;
                return psx_dma_complete_channel(dma, 2u);
            }
            if ((address & 3u) != 0u ||
                ++dma->gpu_linked_packet_count > 65536u)
                return false;
            for (uint32_t i = 0u; i < 8u; ++i)
                if (dma->gpu_linked_recent_headers[i] == address)
                    return false;
            dma->gpu_linked_recent_headers[dma->gpu_linked_recent_index] =
                address;
            dma->gpu_linked_recent_index =
                (uint8_t)((dma->gpu_linked_recent_index + 1u) & 7u);
            if (!dma_read32(memory, address, &header)) return false;
            ++dma->linked_list_headers_read;
            dma->gpu_linked_payload_remaining = header >> 24u;
            dma->gpu_linked_next_header = header & 0x00ffffffu;
            dma->gpu_linked_payload_address =
                (address + 4u) & 0x00fffffcu;
            if (dma->gpu_linked_total_words >
                1048576u - dma->gpu_linked_payload_remaining)
                return false;
            dma->gpu_linked_total_words +=
                dma->gpu_linked_payload_remaining;
            channel->madr = address;
            if (dma->gpu_linked_payload_remaining == 0u) {
                if (!dma_list_end(dma->gpu_linked_next_header) &&
                    (dma->gpu_linked_next_header & 3u) != 0u)
                    return false;
                dma->gpu_linked_header_address =
                    dma->gpu_linked_next_header;
                channel->madr = dma->gpu_linked_header_address;
                continue;
            }
        }

        {
            uint32_t data;
            if (!dma_read32(memory,
                                   dma->gpu_linked_payload_address, &data))
                return false;
            if (!psx_gpu_gp0_enqueue(gpu, data)) {
                dma->gpu_linked_fifo_waiting = true;
                channel->madr = dma->gpu_linked_header_address;
                return true;
            }
        }
        dma->gpu_linked_payload_address =
            (dma->gpu_linked_payload_address + 4u) & 0x00fffffcu;
        --dma->gpu_linked_payload_remaining;
        ++accepted;
        ++dma->data_words_transferred;
        ++dma->linked_list_words_transferred;
        if (dma->gpu_linked_payload_remaining == 0u) {
            if (!dma_list_end(dma->gpu_linked_next_header) &&
                (dma->gpu_linked_next_header & 3u) != 0u)
                return false;
            dma->gpu_linked_header_address = dma->gpu_linked_next_header;
            channel->madr = dma->gpu_linked_header_address;
        }
    }

    if (dma->gpu_linked_payload_remaining == 0u &&
        dma_list_end(dma->gpu_linked_header_address)) {
        channel->madr = dma->gpu_linked_header_address;
        dma->gpu_linked_fifo_active = false;
        dma->gpu_linked_fifo_waiting = false;
        *completed = true;
        return psx_dma_complete_channel(dma, 2u);
    }
    return true;
}

/* Channel 2 request mode transfers block_size * block_count words.
 * The windowed entry point preserves block geometry across bus yields;
 * the synchronous wrapper remains available to focused endpoint tests. */
static bool dma_execute_gpu_request_window(PsxDmaController *dma,
                                                PsxMemory *memory,
                                                PsxGpu *gpu,
                                                uint32_t max_words,
                                                bool *completed,
                                                bool use_gp0_fifo)
{
    PsxDmaChannel *channel;
    uint32_t control, block_size, blocks_remaining, words_in_block;
    uint32_t words_limit, address;
    int32_t step;
    bool ram_to_gpu;

    if (completed) *completed = false;
    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !gpu || !gpu->initialized || !completed || max_words == 0u)
        return false;

    channel = &dma->channel[2];
    control = channel->chcr;
    if ((control & (1u << 24u)) == 0u ||
        ((control >> 9u) & 3u) != 1u ||
        (dma->dpcr & (1u << 11u)) == 0u)
        return true;

    ram_to_gpu = (control & 1u) != 0u;
    if (ram_to_gpu) {
        if (!dma_gpu_accepts_ram(gpu)) return false;
    } else if (gpu->dma_direction != 3u ||
               gpu->transfer_mode != PSX_GPU_TRANSFER_VRAM_TO_CPU) {
        return false;
    }

    block_size = dma->gpu_request_block_size;
    if (block_size == 0u) {
        block_size = channel->bcr & 0xffffu;
        if (block_size == 0u) block_size = 0x10000u;
        dma->gpu_request_block_size = block_size;
    }
    blocks_remaining = dma->gpu_request_blocks_remaining;
    if (blocks_remaining == 0u) {
        blocks_remaining = channel->bcr >> 16u;
        if (blocks_remaining == 0u) blocks_remaining = 0x10000u;
        dma->gpu_request_blocks_remaining = blocks_remaining;
    }
    words_in_block = channel->bcr & 0xffffu;
    if (words_in_block == 0u) words_in_block = block_size;
    if (blocks_remaining == 0u ||
        block_size > 1048576u / blocks_remaining)
        return false;
    /* BCR low16 is the remainder of the current block, not its original
     * size. Count only that remainder plus the untouched following blocks. */
    words_limit = words_in_block +
                  block_size * (blocks_remaining - 1u);
    if (words_limit > 1048576u) return false;
    if (dma->direct && ram_to_gpu && (control & 2u) == 0u && (channel->madr & 3u) == 0u &&
        (channel->madr & 0x00ffffffu) < PSX_RAM_SIZE && (channel->madr & 0x00ffffffu) + words_limit * 4u <= PSX_RAM_SIZE) {
        const uint32_t from = channel->madr & 0x00ffffffu;
        if (!psx_gpu_gp0_direct(gpu, (const uint32_t *)(const void *)(memory->ram + from), words_limit)) return false;
        dma->data_words_transferred += words_limit;
        dma->request_words_transferred += words_limit;
        channel->madr = (from + words_limit * 4u) & 0x00fffffcu;
        channel->bcr = 0u;
        dma->gpu_request_block_size = 0u;
        dma->gpu_request_blocks_remaining = 0u;
        dma->gpu_request_delay_cycles_remaining = 0u;
        *completed = true;
        return psx_dma_complete_channel(dma, 2u);
    }
    if (words_limit > max_words) words_limit = max_words;
    address = channel->madr;
    step = (control & 2u) != 0u ? -4 : 4;
    for (uint32_t i = 0u; i < words_limit; ++i) {
        uint32_t data;
        if (ram_to_gpu) {
            if (!dma_read32(memory, address, &data)) {
                channel->madr = address;
                return false;
            }
            /* A full GP0 FIFO is ordinary backpressure, not a DMA fault.
             * Leave MADR/BCR at the first unaccepted word and yield this
             * request window so the GPU clock can make room. */
            if (use_gp0_fifo) {
                if (!psx_gpu_gp0_enqueue(gpu, data)) {
                    channel->madr = address;
                    break;
                }
            } else if (!psx_gpu_gp0_write(gpu, data)) {
                channel->madr = address;
                return false;
            }
        } else {
            if (gpu->transfer_mode != PSX_GPU_TRANSFER_VRAM_TO_CPU ||
                !psx_gpu_read_data(gpu, &data) ||
                !psx_memory_write32(memory, address, data)) {
                channel->madr = address;
                return false;
            }
        }
        ++dma->data_words_transferred;
        ++dma->request_words_transferred;
        address = (uint32_t)(address + step) & 0x00fffffcu;
        --words_in_block;
        if (words_in_block == 0u) {
            --blocks_remaining;
            words_in_block = blocks_remaining != 0u ? block_size : 0u;
        }
        channel->madr = address;
        channel->bcr = (words_in_block & 0xffffu) |
                       ((blocks_remaining & 0xffffu) << 16u);
        /* Persist the logical count too: BCR's zero encoding is ambiguous
         * for a 65536-block count and cannot reconstruct partial progress. */
        dma->gpu_request_blocks_remaining = blocks_remaining;
    }

    if (blocks_remaining == 0u) {
        *completed = true;
        dma->gpu_request_block_size = 0u;
        dma->gpu_request_blocks_remaining = 0u;
        dma->gpu_request_delay_cycles_remaining = 0u;
        return psx_dma_complete_channel(dma, 2u);
    }
    return true;
}

bool psx_dma_execute_gpu_request_window(PsxDmaController *dma,
                                         PsxMemory *memory, PsxGpu *gpu,
                                         uint32_t max_words,
                                         bool *completed)
{
    return dma_execute_gpu_request_window(dma, memory, gpu, max_words,
                                           completed, false);
}

bool psx_dma_execute_gpu_request_window_fifo(PsxDmaController *dma,
                                              PsxMemory *memory, PsxGpu *gpu,
                                              uint32_t max_words,
                                              bool *completed)
{
    return dma_execute_gpu_request_window(dma, memory, gpu, max_words,
                                           completed, true);
}

bool psx_dma_execute_gpu_request(PsxDmaController *dma,
                                  PsxMemory *memory, PsxGpu *gpu)
{
    bool completed = false;
    if (!psx_dma_execute_gpu_request_window(dma, memory, gpu,
                                             1048576u, &completed))
        return false;
    return completed;
}


/* Channel 4 request mode advances only while the SPU's direction-specific
 * DREQ is asserted. The 32-halfword FIFO carries at most 16 DMA words per
 * slice; an unfinished programmed block is retained for a later call. */
bool psx_dma_execute_spu_request_block(PsxDmaController *dma,
                                       PsxMemory *memory, PsxSpu *spu,
                                       bool *completed)
{
    PsxDmaChannel *channel;
    uint32_t control, block_size, block_count, available_words;
    bool ram_to_spu;
    int32_t step;

    if (completed) *completed = false;
    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !spu || !spu->initialized || !completed)
        return false;
    channel = &dma->channel[4];
    control = channel->chcr;
    if ((control & (1u << 24u)) == 0u ||
        ((control >> 9u) & 3u) != 1u ||
        !psx_dma_channel_enabled(dma, 4u))
        return false;

    ram_to_spu = (control & 1u) != 0u;
    if ((spu->control & 0x0030u) !=
        (ram_to_spu ? 0x0020u : 0x0030u))
        return false;

    /* A request-mode channel remains armed while DREQ is low. */
    if (!psx_spu_fifo_dma_request(spu, ram_to_spu)) {
        const size_t fifo_words = psx_spu_fifo_count(spu);
        const bool block_boundary = ram_to_spu ?
            fifo_words == PSX_SPU_FIFO_CAPACITY : fifo_words == 0u;
        if (block_boundary) {
            size_t serviced = 0u;
            if (!psx_spu_fifo_service_block(spu, &serviced)) return false;
        }
        if (!psx_spu_fifo_dma_request(spu, ram_to_spu)) return true;
    }

    block_size = channel->bcr & 0xffffu;
    if (block_size == 0u) block_size = 0x10000u;
    block_count = channel->bcr >> 16u;
    if (block_count == 0u) block_count = 0x10000u;
    if (dma->spu_request_block_words_remaining == 0u)
        dma->spu_request_block_words_remaining = block_size;

    available_words = ram_to_spu ?
        (PSX_SPU_FIFO_CAPACITY - psx_spu_fifo_count(spu)) / 2u :
        psx_spu_fifo_count(spu) / 2u;
    if (available_words == 0u) return true;
    if (available_words > dma->spu_request_block_words_remaining)
        available_words = dma->spu_request_block_words_remaining;

    step = (control & 2u) != 0u ? -4 : 4;
    for (uint32_t i = 0u; i < available_words; ++i) {
        if (ram_to_spu) {
            uint32_t data;
            if (!dma_read32(memory, channel->madr, &data) ||
                !psx_spu_write16(spu, PSX_SPU_BASE_ADDR +
                                 PSX_SPU_TRANSFER_DATA_OFFSET,
                                 (uint16_t)data) ||
                !psx_spu_write16(spu, PSX_SPU_BASE_ADDR +
                                 PSX_SPU_TRANSFER_DATA_OFFSET,
                                 (uint16_t)(data >> 16u)))
                return false;
        } else {
            uint16_t low, high;
            uint32_t data;
            if (!psx_spu_read16(spu, PSX_SPU_BASE_ADDR +
                                PSX_SPU_TRANSFER_DATA_OFFSET, &low) ||
                !psx_spu_read16(spu, PSX_SPU_BASE_ADDR +
                                PSX_SPU_TRANSFER_DATA_OFFSET, &high))
                return false;
            data = (uint32_t)low | ((uint32_t)high << 16u);
            if (!psx_memory_write32(memory, channel->madr, data))
                return false;
        }
        ++dma->data_words_transferred;
        ++dma->request_words_transferred;
        channel->madr = (uint32_t)(channel->madr + step) & 0x00fffffcu;
        --dma->spu_request_block_words_remaining;
    }

    if (dma->spu_request_block_words_remaining == 0u) {
        --block_count;
        dma->spu_request_block_words_remaining = 0u;
        channel->bcr = (channel->bcr & 0x0000ffffu) |
                       ((block_count & 0xffffu) << 16u);
        if (block_count == 0u) {
            *completed = true;
            return psx_dma_complete_channel(dma, 4u);
        }
    }
    return true;
}

/* DICR master interrupt output: force bit 15, or master enable combined
 * with at least one enabled channel completion flag. */
/* Channel 6 OTC (Ordering Table Clear) builds a reverse-linked list.
 * The final entry is the PSX end marker; preceding entries point to the
 * next lower aligned RAM address. The transfer is device-to-RAM in manual
 * sync mode and is triggered explicitly by software.
 */
bool psx_dma_execute_otc(PsxDmaController *dma, PsxMemory *memory)
{
    PsxDmaChannel *channel;
    uint32_t control;
    uint32_t words;
    uint32_t address;

    if (!dma || !dma->initialized || !memory || !memory->initialized)
        return false;

    channel = &dma->channel[6];
    control = channel->chcr;
    if ((control & (1u << 24u)) == 0u ||
        (control & (1u << 28u)) == 0u ||
        (control & 1u) != 0u ||
        (control & 2u) == 0u ||
        ((control >> 9u) & 3u) != 0u ||
        !psx_dma_channel_enabled(dma, 6u))
        return true;

    words = channel->bcr & 0xffffu;
    if (words == 0u) words = 0x10000u;
    address = channel->madr & 0x00fffffcu;

    /* Voie rapide : toute la table est en RAM, sans repliement (cas normal, une table par image dans presque tous les jeux 3D) */
    if (address < PSX_RAM_SIZE && address / 4u + 1u >= words) {
        uint32_t *at = (uint32_t *)(void *)(memory->ram + address);
        uint32_t link = address;
        for (uint32_t i = 1u; i < words; ++i) { link -= 4u; *at-- = link; }
        *at = 0x00ffffffu;
        if (memory->code_map) {
            const uint32_t low = (address - (words - 1u) * 4u) >> PSX_CODE_MAP_SHIFT, high = address >> PSX_CODE_MAP_SHIFT;
            for (uint32_t i = low; i <= high; ++i) if (memory->code_map[i]) { psx_memory_code_written(memory, address - (words - 1u) * 4u, address + 3u); break; }
        }
        dma->data_words_transferred += words;
        channel->madr = (link - 4u) & 0x00fffffcu;
        channel->bcr &= 0xffff0000u;
        return psx_dma_complete_channel(dma, 6u);
    }

    for (uint32_t i = 0u; i < words; ++i) {
        const uint32_t next = (i + 1u == words)
                                  ? 0x00ffffffu
                                  : ((address - 4u) & 0x00fffffcu);
        if (!psx_memory_write32(memory, address, next)) {
            channel->madr = address;
            channel->bcr = (channel->bcr & 0xffff0000u) |
                           ((words - i) & 0xffffu);
            return false;
        }
        ++dma->data_words_transferred;
        address = (address - 4u) & 0x00fffffcu;
    }

    channel->madr = address;
    channel->bcr &= 0xffff0000u;
    return psx_dma_complete_channel(dma, 6u);
}

static bool dma_execute_cdrom_window(PsxDmaController *dma,
                                       PsxMemory *memory, PsxCdrom *cdrom,
                                       uint32_t max_words, bool *completed,
                                       bool retire_on_completion)
{
    PsxDmaChannel *channel;
    uint32_t control, remaining, count, address;

    if (completed) *completed = false;
    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !cdrom || !cdrom->initialized || !completed || max_words == 0u)
        return false;

    channel = &dma->channel[3];
    control = channel->chcr;
    /* CD-ROM DMA is device-to-RAM, SyncMode 0, force-started by software. */
    if ((control & (1u << 24u)) == 0u ||
        (control & (1u << 28u)) == 0u ||
        (control & 1u) != 0u ||
        ((control >> 9u) & 3u) != 0u ||
        !psx_dma_channel_enabled(dma, 3u))
        return false;

    remaining = channel->bcr & 0xffffu;
    if (remaining == 0u) remaining = 0x10000u;
    count = remaining < max_words ? remaining : max_words;
    address = channel->madr;

    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t data;
        /* Validate writable RAM before popping the CD-ROM FIFO. In
         * particular, BIOS writes are ignored by the CPU memory interface
         * and must not silently consume a DMA source word. */
        if (!psx_memory_can_write32(memory, address) ||
            !psx_cdrom_read_data32(cdrom, &data) ||
            !psx_memory_write32(memory, address, data)) {
            channel->madr = address;
            channel->bcr = (channel->bcr & 0xffff0000u) |
                           (remaining & 0xffffu);
            return false;
        }
        address = (address + 4u) & 0x00fffffcu;
        --remaining;
        ++dma->data_words_transferred;
        ++dma->cdrom_words_transferred;
    }

    channel->madr = address;
    channel->bcr = (channel->bcr & 0xffff0000u) |
                   (remaining & 0xffffu);
    if (remaining == 0u) {
        *completed = true;
        if (retire_on_completion)
            return psx_dma_complete_channel(dma, 3u);
    }
    return true;
}

bool psx_dma_execute_cdrom_window_deferred(PsxDmaController *dma,
                                           PsxMemory *memory, PsxCdrom *cdrom,
                                           uint32_t max_words,
                                           bool *completed)
{
    return dma_execute_cdrom_window(dma, memory, cdrom, max_words,
                                    completed, false);
}

bool psx_dma_execute_cdrom_window(PsxDmaController *dma, PsxMemory *memory,
                                  PsxCdrom *cdrom, uint32_t max_words,
                                  bool *completed)
{
    return dma_execute_cdrom_window(dma, memory, cdrom, max_words,
                                    completed, true);
}

bool psx_dma_execute_cdrom(PsxDmaController *dma, PsxMemory *memory,
                           PsxCdrom *cdrom)
{
    PsxDmaChannel *channel;
    uint32_t remaining;
    bool completed = false;

    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !cdrom || !cdrom->initialized)
        return false;
    channel = &dma->channel[3];
    if ((channel->chcr & (1u << 24u)) == 0u ||
        (channel->chcr & (1u << 28u)) == 0u ||
        (channel->chcr & 1u) != 0u ||
        ((channel->chcr >> 9u) & 3u) != 0u ||
        !psx_dma_channel_enabled(dma, 3u))
        return true;
    remaining = channel->bcr & 0xffffu;
    if (remaining == 0u) remaining = 0x10000u;
    while (remaining != 0u) {
        const uint32_t window = remaining > 256u ? 256u : remaining;
        if (!psx_dma_execute_cdrom_window(dma, memory, cdrom, window,
                                          &completed))
            return false;
        if (completed) return true;
        remaining -= window;
    }
    return false;
}

bool psx_dma_irq_output(const PsxDmaController *dma)
{
    uint32_t flags;
    uint32_t enables;

    if (!dma || !dma->initialized) return false;
    flags = (dma->dicr >> 24u) & 0x7fu;
    enables = (dma->dicr >> 16u) & 0x7fu;

    return (dma->dicr & (1u << 15u)) != 0u ||
           ((dma->dicr & (1u << 23u)) != 0u &&
            (flags & enables) != 0u);
}


/* Channel 4 manual transfers feed/drain the SPU FIFO one 32-bit payload word
 * at a time. Request-mode DREQ and asynchronous pacing remain separate work. */
bool psx_dma_execute_spu_manual_window(PsxDmaController *dma,
                                       PsxMemory *memory, PsxSpu *spu,
                                       bool *completed)
{
    PsxDmaChannel *channel;
    uint32_t control, remaining, window, count;
    bool ram_to_spu;
    int32_t step;

    if (completed) *completed = false;
    if (!dma || !dma->initialized || !memory || !memory->initialized ||
        !spu || !spu->initialized || !completed)
        return false;
    channel = &dma->channel[4];
    control = channel->chcr;
    if ((control & (1u << 24u)) == 0u ||
        (control & (1u << 28u)) == 0u ||
        ((control >> 9u) & 3u) != 0u ||
        !psx_dma_channel_enabled(dma, 4u))
        return false;

    ram_to_spu = (control & 1u) != 0u;
    if ((spu->control & 0x0030u) !=
        (ram_to_spu ? 0x0020u : 0x0030u))
        return false;

    remaining = channel->bcr & 0xffffu;
    if (remaining == 0u) remaining = 0x10000u;
    window = psx_dma_chopping_enabled(control) ?
        psx_dma_chopping_dma_window(control) : 0x10000u;
    count = remaining < window ? remaining : window;
    step = (control & 2u) != 0u ? -4 : 4;

    for (uint32_t i = 0u; i < count; ++i) {
        if (ram_to_spu) {
            uint32_t data;
            size_t serviced = 0u;
            if (!dma_read32(memory, channel->madr, &data) ||
                !psx_spu_write16(spu, PSX_SPU_BASE_ADDR +
                                 PSX_SPU_TRANSFER_DATA_OFFSET,
                                 (uint16_t)data) ||
                !psx_spu_write16(spu, PSX_SPU_BASE_ADDR +
                                 PSX_SPU_TRANSFER_DATA_OFFSET,
                                 (uint16_t)(data >> 16u)) ||
                !psx_spu_fifo_service(spu, 2u, &serviced) ||
                serviced != 2u)
                return false;
        } else {
            uint16_t low, high;
            uint32_t data;
            size_t serviced = 0u;
            if (!psx_spu_fifo_service(spu, 2u, &serviced) ||
                serviced != 2u ||
                !psx_spu_read16(spu, PSX_SPU_BASE_ADDR +
                                PSX_SPU_TRANSFER_DATA_OFFSET, &low) ||
                !psx_spu_read16(spu, PSX_SPU_BASE_ADDR +
                                PSX_SPU_TRANSFER_DATA_OFFSET, &high))
                return false;
            data = (uint32_t)low | ((uint32_t)high << 16u);
            if (!psx_memory_write32(memory, channel->madr, data))
                return false;
        }
        ++dma->data_words_transferred;
        ++dma->manual_words_transferred;
        channel->madr = (uint32_t)(channel->madr + step) & 0x00fffffcu;
        --remaining;
        channel->bcr = (channel->bcr & 0xffff0000u) |
                       (remaining & 0xffffu);
    }

    if (remaining == 0u) {
        *completed = true;
        return psx_dma_complete_channel(dma, 4u);
    }
    return true;
}

/* Non-chopped manual transfers use the same endpoint with a full-size window. */
bool psx_dma_execute_spu_manual(PsxDmaController *dma, PsxMemory *memory,
                                PsxSpu *spu)
{
    bool completed = false;
    return psx_dma_execute_spu_manual_window(dma, memory, spu, &completed) &&
           completed;
}

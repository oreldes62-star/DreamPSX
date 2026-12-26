#include "dreampsx/bus.h"
#include "dreampsx/irq_mmio.h"

#define PSX_GPU_GP0_ADDR 0x1f801810u
#define PSX_GPU_GP1_ADDR 0x1f801814u

/* Provisional DMA3 service quantum: one modeled system cycle per word.
 * Keep isolated until calibrated against hardware timing measurements. */
#define PSX_CDROM_DMA_WINDOW_WORDS 32u
#define PSX_CDROM_DMA_WORD_CYCLES 1u

void psx_bus_attach_dma(PsxBus *bus, PsxDmaController *dma)
{
    if (bus && bus->initialized) bus->dma = dma;
}

void psx_bus_attach_cdrom(PsxBus *bus, PsxCdrom *cdrom)
{
    if (bus && bus->initialized) bus->cdrom = cdrom;
}

void psx_bus_attach_sio(PsxBus *bus, PsxSio0 *sio)
{
    if (bus && bus->initialized) bus->sio = sio;
}

static void bus_spu_raise_irq_if_needed(PsxBus *bus)
{
    if (bus && bus->spu && bus->irq &&
        psx_spu_take_irq_event(bus->spu)) {
        /* SPU IRQ is an event pulse. The controller latches its rising edge;
         * lowering the source lets a later IRQA hit generate a fresh edge. */
        psx_irq_set_line(bus->irq, 9u, true);
        psx_irq_set_line(bus->irq, 9u, false);
    }
}

static void bus_sio_raise_irq_if_needed(PsxBus *bus)
{
    if (bus && bus->sio && psx_sio0_take_irq_event(bus->sio)) {
        /* SIO0 /ACK is a pulse on interrupt-controller source 7. */
        psx_irq_set_line(bus->irq, 7u, true);
        psx_irq_set_line(bus->irq, 7u, false);
    }
}

/* The GPU channel transfers one word per system clock. Hardware timing
 * measurements show a small per-window setup cost; six clocks is the
 * current conservative approximation, to be calibrated against more tests. */
static uint32_t psx_bus_chopping_window_cycles(const PsxDmaController *dma,
                                                uint32_t control)
{
    uint32_t remaining = dma->channel[2].bcr & 0xffffu;
    const uint32_t window = psx_dma_chopping_dma_window(control);
    uint32_t words;
    if (remaining == 0u) remaining = 0x10000u;
    words = remaining < window ? remaining : window;
    return words + 6u;
}

static uint32_t physical_address(uint32_t address)
{
    if ((address >= 0x80000000u && address <= 0x9fffffffu) ||
        (address >= 0xa0000000u && address <= 0xbfffffffu))
        return address & 0x1fffffffu;
    return address;
}

/* Registres de controle memoire (delais d'expansion, RAM_SIZE) et controle du cache : le BIOS les ecrit au tout debut
 * du demarrage. Pas de comportement simule, ils gardent simplement leur valeur. */
/* Avant un acces a un registre : rattraper l'horloge. Une ecriture, ou une lecture qui a des effets, peut creer un nouvel evenement :
 * la prochaine avance du temps repassera par le chemin complet. */
static inline void bus_sync(const PsxBus *bus, uint32_t address, bool write)
{
    PsxBus *const b = (PsxBus *)bus;
    if (b->lazy_quiet == 0u || address < 0x1f801000u || address >= 0x1f802000u) return;
    if (b->lazy_pending != 0u) b->lazy_sync(b->lazy_machine);
    if (write || !((address >= 0x1f801070u && address < 0x1f801078u) || (address >= 0x1f801080u && address < 0x1f801130u) ||
                   address >= PSX_GPU_GP1_ADDR)) b->lazy_quiet = 0u;
}

static bool bus_ctrl_slot(uint32_t address, unsigned *index)
{
    if (address >= 0x1f801000u && address <= 0x1f801023u) { *index = (address - 0x1f801000u) >> 2; return true; }
    if (address >= 0x1f801060u && address <= 0x1f801063u) { *index = 9u; return true; }
    if (address >= 0xfffe0130u && address <= 0xfffe0133u) { *index = 10u; return true; }
    return false;
}
static bool bus_ctrl_read(const PsxBus *bus, uint32_t address, unsigned size, uint32_t *value)
{
    unsigned i;
    /* Expansion 1 (0x1f000000..0x1f7fffff, port parallele) : pas de cartouche -> bus ouvert. */
    if (address >= 0x1f000000u && address < 0x1f800000u) { *value = 0xffffffffu >> (32u - size * 8u); return true; }
    /* Expansion 2 (0x1f802000..): POST/debug UART du BIOS. Aucun peripherique : lectures a 0xff, ecritures ignorees. */
    if (address >= 0x1f802000u && address < 0x1f802100u) { *value = 0xffffffffu >> (32u - size * 8u); return true; }
    if (!bus_ctrl_slot(address, &i)) return false;
    *value = (bus->ctrl_regs[i] >> ((address & 3u) * 8u)) & (size == 4u ? 0xffffffffu : (1u << (size * 8u)) - 1u);
    return true;
}
static bool bus_ctrl_write(PsxBus *bus, uint32_t address, unsigned size, uint32_t value)
{
    unsigned i;
    (void)size;
    if (address >= 0x1f802000u && address < 0x1f802100u) return true;
    if (address >= 0x1f000000u && address < 0x1f800000u) return true;
    if (!bus_ctrl_slot(address, &i)) return false;
    if (size == 4u) bus->ctrl_regs[i] = value;
    else {
        unsigned sh = (address & 3u) * 8u;
        uint32_t mask = ((1u << (size * 8u)) - 1u) << sh;
        bus->ctrl_regs[i] = (bus->ctrl_regs[i] & ~mask) | ((value << sh) & mask);
    }
    return true;
}

bool psx_bus_init(PsxBus *bus, PsxMemory *memory, PsxIrqController *irq,
                  PsxGpu *gpu, PsxTimers *timers)
{
    if (!bus || !memory || !memory->initialized || !irq || !gpu || !gpu->initialized || !timers) return false;
    bus->memory = memory;
    bus->irq = irq;
    bus->gpu = gpu;
    bus->timers = timers;
    bus->dma = NULL;
    bus->cdrom = NULL;
    bus->spu = NULL;
    bus->sio = NULL;
    bus->mdec = NULL;
    bus->write_queue_count = 0u;
    bus->write_queue_drain_cycles_remaining = 0u;
    bus->cdrom_dma_cycles_remaining = 0u;
    bus->cdrom_dma_control = 0u;
    bus->cdrom_dma_payload_before = 0u;
    bus->cdrom_dma_headers_before = 0u;
    bus->cdrom_dma_in_progress = false;
    bus->cdrom_dma_completion_pending = false;
    bus->cdrom_dma_suspended = false;
    bus->initialized = true;
    return true;
}

bool psx_bus_write_queue_full(const PsxBus *bus)
{
    return bus && bus->write_queue_count >= PSX_BUS_WRITE_QUEUE_CAPACITY;
}

static bool psx_bus_queue_main_ram_write(PsxBus *bus, uint32_t address,
                                         uint32_t value, uint8_t width)
{
    PsxBusQueuedWrite *entry;
    if (!bus || !bus->dma || !bus->dma->chopping_in_progress ||
        bus->dma->chopping_dma_cycles_remaining == 0u ||
        (width != 1u && width != 2u && width != 4u) ||
        (width == 2u && (address & 1u) != 0u) ||
        (width == 4u && (address & 3u) != 0u) ||
        address >= PSX_RAM_MIRROR_END ||
        width > PSX_RAM_MIRROR_END - address)
        return false;
    if (psx_bus_write_queue_full(bus)) return false;
    entry = &bus->write_queue[bus->write_queue_count++];
    entry->address = address;
    entry->value = value;
    entry->width = width;
    return true;
}

uint32_t psx_bus_write_queue_drain_cycles(const PsxBus *bus)
{
    uint32_t cycles = 0u;
    uint32_t previous_page = 0u;
    unsigned i;
    if (!bus || bus->write_queue_count == 0u) return 0u;

    for (i = 0u; i < bus->write_queue_count; ++i) {
        const PsxBusQueuedWrite *entry = &bus->write_queue[i];
        const uint32_t page = entry->address & ~0x3ffu;
        /* The first buffered write to a 1 KiB DRAM page costs four
         * cycles; subsequent queued writes to that page add two. */
        if (i == 0u || page != previous_page)
            cycles += 4u;
        else
            cycles += 2u;
        previous_page = page;
    }
    return cycles;
}

bool psx_bus_drain_write_queue(PsxBus *bus)
{
    unsigned i;
    if (!bus || !bus->initialized) return false;
    for (i = 0u; i < bus->write_queue_count; ++i) {
        const PsxBusQueuedWrite *entry = &bus->write_queue[i];
        bool ok;
        if (entry->width == 1u)
            ok = psx_memory_write8(bus->memory, entry->address,
                                   (uint8_t)entry->value);
        else if (entry->width == 2u)
            ok = psx_memory_write16(bus->memory, entry->address,
                                    (uint16_t)entry->value);
        else
            ok = psx_memory_write32(bus->memory, entry->address,
                                    entry->value);
        if (!ok) return false;
    }
    bus->write_queue_count = 0u;
    return true;
}

uint32_t psx_bus_read_access_cycles(const PsxBus *bus, uint32_t address)
{
    if (!bus || !bus->initialized) return 0u;
    address = physical_address(address);

    /* Hardware-measured baseline lw/lh/lb access costs, including issue. */
    if (address < PSX_RAM_MIRROR_END) return 7u;
    if (address >= PSX_SCRATCH_BASE &&
        address < PSX_SCRATCH_BASE + PSX_SCRATCH_SIZE) return 1u;
    if (address >= 0x1f801000u && address < 0x1f802000u) return 5u;
    if (address >= PSX_BIOS_BASE &&
        address < PSX_BIOS_BASE + PSX_BIOS_SIZE) return 27u;
    return 0u;
}

/* Acces de 8 ou 16 bits aux registres de 32 bits (DMA, GPU, MDEC) : les bibliotheques de Sony ecrivent par exemple l'octet 0x1f8010f6. */
static bool bus_wide_register(const PsxBus *bus, uint32_t address)
{
    return bus->mdec && ((address >= PSX_DMA_BASE_ADDR && address < PSX_DMA_DICR_ADDR + 4u) || (address >= PSX_GPU_GP0_ADDR && address < PSX_MDEC_CTRL_ADDR + 4u));
}

/* Trou de la zone d'entrees/sorties : la console n'y declenche pas d'erreur de bus (Crash Bandicoot 2 lit 0x1f801e48, volume courant d'une voix). */
static bool bus_io_hole(const PsxBus *bus, uint32_t address) { return bus->mdec && address >= 0x1f801000u && address < 0x1f802000u; }

static bool bus_wide_read(const PsxBus *bus, uint32_t address, uint32_t *value)
{
    uint32_t v;
    if (!bus_wide_register(bus, address)) return false;
    if (!psx_bus_read32(bus, address & ~3u, &v)) v = 0u;
    *value = v >> ((address & 3u) * 8u);
    return true;
}

static bool bus_wide_write(PsxBus *bus, uint32_t address, uint32_t value, uint32_t mask)
{
    const uint32_t base = address & ~3u, shift = (address & 3u) * 8u;
    uint32_t v = 0u;
    if (!bus_wide_register(bus, address)) return false;
    if (address < PSX_GPU_GP0_ADDR) {
        if (!psx_dma_read32(bus->dma, base, &v)) return true;
        if (base == PSX_DMA_DICR_ADDR) v &= 0x00ffffffu;       /* les drapeaux s'effacent en ecrivant 1 : ne pas y toucher ici */
    }
    (void)psx_bus_write32(bus, base, (v & ~(mask << shift)) | ((value & mask) << shift));
    return true;
}

bool psx_bus_read8(const PsxBus *bus, uint32_t address, uint8_t *value)
{
    if (!bus || !bus->initialized || !value) return false;
    address = physical_address(address);
    bus_sync(bus, address, false);
    { uint32_t cv; if (bus_ctrl_read(bus, address, 1u, &cv)) { *value = (uint8_t)cv; return true; } }
    if (bus->sio && psx_sio0_read8(bus->sio, address, value)) return true;
    if (bus->cdrom && psx_cdrom_read8(bus->cdrom, address, value)) return true;
    if (bus->spu && psx_spu_read8(bus->spu, address, value)) return true;
    if (psx_irq_mmio_read8(bus->irq, address, value)) return true;
    { uint32_t wv; if (bus_wide_read(bus, address, &wv)) { *value = (uint8_t)wv; return true; } }
    if (psx_memory_read8(bus->memory, address, value)) return true;
    if (!bus_io_hole(bus, address) || (address & 0u) != 0u) return false;
    *value = 0u;
    return true;
}

bool psx_bus_read16(const PsxBus *bus, uint32_t address, uint16_t *value)
{
    if (!bus || !bus->initialized || !value) return false;
    address = physical_address(address);
    bus_sync(bus, address, false);
    { uint32_t cv; if (bus_ctrl_read(bus, address, 2u, &cv)) { *value = (uint16_t)cv; return true; } }
    if (bus->sio && psx_sio0_read16(bus->sio, address, value)) return true;
    if (bus->spu && psx_spu_read16(bus->spu, address, value)) {
        bus_spu_raise_irq_if_needed((PsxBus *)bus);
        return true;
    }
    if (psx_irq_mmio_read16(bus->irq, address, value)) return true;
    if (psx_timers_read16(bus->timers, address, value)) return true;
    { uint32_t wv; if (bus_wide_read(bus, address, &wv)) { *value = (uint16_t)wv; return true; } }
    if (psx_memory_read16(bus->memory, address, value)) return true;
    if (!bus_io_hole(bus, address) || (address & 1u) != 0u) return false;
    *value = 0u;
    return true;
}

bool psx_bus_read32(const PsxBus *bus, uint32_t address, uint32_t *value)
{
    if (!bus || !bus->initialized || !value) return false;
    address = physical_address(address);
    bus_sync(bus, address, false);
    { uint32_t cv; if (bus_ctrl_read(bus, address, 4u, &cv)) { *value = (uint32_t)cv; return true; } }
    /* Reserve the complete DMA register window before peripheral dispatch:
     * an absent controller or an unmapped DMA register must never alias RAM
     * or be claimed by another MMIO decoder. */
    if (address >= PSX_DMA_BASE_ADDR && address <= PSX_DMA_DICR_ADDR) {
        if (bus->dma && psx_dma_read32(bus->dma, address, value)) return true;
        return false;
    }
    if (bus->sio && psx_sio0_read32(bus->sio, address, value)) return true;
    if (bus->mdec && (address & ~4u) == PSX_MDEC_DATA_ADDR) {
        *value = address == PSX_MDEC_CTRL_ADDR ? psx_mdec_read_status(bus->mdec, bus->dma) : psx_mdec_read_data(bus->mdec, bus->dma, bus->memory);
        return true;
    }
    if (address == PSX_GPU_GP0_ADDR)
        return psx_gpu_read_data(bus->gpu, value);
    if (address == PSX_GPU_GP1_ADDR)
        return psx_gpu_read_status(bus->gpu, value);
    if (bus->spu && address >= PSX_SPU_BASE_ADDR &&
        address <= PSX_SPU_BASE_ADDR + PSX_SPU_REGISTER_BYTES - 4u) {
        uint16_t low, high;
        if (!psx_spu_read16(bus->spu, address, &low)) return false;
        if (address == PSX_SPU_BASE_ADDR + PSX_SPU_TRANSFER_DATA_OFFSET) {
            if (!psx_spu_read16(bus->spu, address, &high)) return false;
        } else if (!psx_spu_read16(bus->spu, address + 2u, &high)) {
            return false;
        }
        *value = (uint32_t)low | ((uint32_t)high << 16u);
        bus_spu_raise_irq_if_needed((PsxBus *)bus);
        return true;
    }
    if (psx_irq_mmio_read32(bus->irq, address, value)) return true;
    if (psx_timers_read32(bus->timers, address, value)) return true;
    if (psx_memory_read32(bus->memory, address, value)) return true;
    if (!bus_io_hole(bus, address) || (address & 3u) != 0u) return false;
    *value = 0u;
    return true;
}

bool psx_bus_write8(PsxBus *bus, uint32_t address, uint8_t value)
{
    if (!bus || !bus->initialized) return false;
    address = physical_address(address);
    bus_sync(bus, address, true);
    if (bus_ctrl_write(bus, address, 1u, (uint32_t)value)) return true;
    if (bus->sio && psx_sio0_write8(bus->sio, address, value)) {
        bus_sio_raise_irq_if_needed(bus);
        return true;
    }
    if (bus->dma && bus->dma->chopping_in_progress &&
        bus->dma->chopping_dma_cycles_remaining != 0u &&
        address < PSX_RAM_MIRROR_END)
        return psx_bus_queue_main_ram_write(bus, address, value, 1u);
    if (bus->cdrom && psx_cdrom_write8(bus->cdrom, address, value)) {
        psx_irq_set_line(bus->irq, 2u, psx_cdrom_irq_output(bus->cdrom));
        return true;
    }
    if (bus->spu && psx_spu_write8(bus->spu, address, value)) return true;
    if (psx_irq_mmio_write8(bus->irq, address, value)) return true;
    if (bus_wide_write(bus, address, value, 0xffu)) return true;
    return psx_memory_write8(bus->memory, address, value) || (bus_io_hole(bus, address) && (address & 0u) == 0u);
}

bool psx_bus_write16(PsxBus *bus, uint32_t address, uint16_t value)
{
    if (!bus || !bus->initialized) return false;
    address = physical_address(address);
    bus_sync(bus, address, true);
    if (bus_ctrl_write(bus, address, 2u, (uint32_t)value)) return true;
    if (bus->sio && psx_sio0_write16(bus->sio, address, value)) {
        bus_sio_raise_irq_if_needed(bus);
        return true;
    }
    if (bus->dma && bus->dma->chopping_in_progress &&
        bus->dma->chopping_dma_cycles_remaining != 0u &&
        address < PSX_RAM_MIRROR_END)
        return psx_bus_queue_main_ram_write(bus, address, value, 2u);
    if (bus->spu && psx_spu_write16(bus->spu, address, value)) {
        bus_spu_raise_irq_if_needed(bus);
        return true;
    }
    if (psx_irq_mmio_write16(bus->irq, address, value)) return true;
    if (psx_timers_write16(bus->timers, address, value)) return true;
    if (bus_wide_write(bus, address, value, 0xffffu)) return true;
    return psx_memory_write16(bus->memory, address, value) || (bus_io_hole(bus, address) && (address & 1u) == 0u);
}

static bool bus_try_dma(PsxBus *bus)
{
    int selected;
    unsigned channel;
    uint32_t control;
    uint32_t sync_mode;
    bool transfer_ok;
    uint64_t payload_before;
    uint64_t headers_before;

    /* DMA3 owns the bus until its deferred window sequence retires. */
    if (bus->cdrom_dma_in_progress) return true;
    psx_dma_refresh_queue(bus->dma);
    /* A request-mode channel whose endpoint has not reasserted DREQ is not
     * eligible for arbitration yet. Temporarily hide delayed GPU/SPU requests
     * so they cannot block another ready device with a better queue position.
     * Restore them after claiming the selected channel; their CHCR remains
     * armed and the shared clock will retry them when the delay expires. */
    {
        uint32_t delayed_mask = 0u;
        const uint32_t spu_control = bus->dma->channel[4].chcr;
        const uint32_t gpu_control = bus->dma->channel[2].chcr;
        /* Channels 0, 1 and 5 have no implemented endpoint in this build.
         * Keep their requests queued, but do not let an unserviceable
         * request occupy the arbitration winner ahead of a ready device. */
        delayed_mask |= (1u << 0u) | (1u << 1u) | (1u << 5u);
        if (bus->dma->spu_request_delay_cycles_remaining != 0u &&
            (spu_control & (1u << 24u)) != 0u &&
            ((spu_control >> 9u) & 3u) == 1u)
            delayed_mask |= 1u << 4u;
        if (bus->dma->gpu_request_delay_cycles_remaining != 0u &&
            (gpu_control & (1u << 24u)) != 0u &&
            ((gpu_control >> 9u) & 3u) == 1u)
            delayed_mask |= 1u << 2u;
        /* An armed DMA3 with an empty CD-ROM FIFO is pending, not ready.
         * Keep it queued but let other ready channels use the bus meanwhile. */
        if ((!bus->cdrom || bus->cdrom->data_count < 4u) &&
            (bus->dma->channel[3].chcr & (1u << 24u)) != 0u)
            delayed_mask |= 1u << 3u;
        bus->dma->queued_mask &= ~delayed_mask;
        selected = psx_dma_select_channel(bus->dma,
                                          psx_dma_queued_mask(bus->dma));
        if (selected >= 0) {
            /* Preserve the existing endpoint support and empty-CD FIFO
             * guards before changing the controller's active-channel state. */
            if ((selected != 2 && selected != 3 &&
                 selected != 4 && selected != 6) ||
                (selected == 3 &&
                 (!bus->cdrom || bus->cdrom->data_count < 4u))) {
                bus->dma->queued_mask |= delayed_mask;
                return true;
            }
            const int claimed = psx_dma_begin_channel(bus->dma);
            bus->dma->queued_mask |= delayed_mask;
            if (claimed != selected) return true;
        } else {
            bus->dma->queued_mask |= delayed_mask;
        }
    }
    /* Only endpoints implemented in this build may claim the DMA bus. */
    if (selected != 2 && selected != 3 && selected != 4 && selected != 6) return true;
    channel = (unsigned)selected;
    /* An armed DMA3 is allowed to wait for the first CD-ROM data word.
     * Do not turn an empty FIFO into a failed MMIO write or a fake
     * incomplete-transfer event; the shared clock will retry when data lands. */
    if (channel == 3u &&
        (!bus->cdrom || bus->cdrom->data_count < 4u))
        return true;
    control = bus->dma->channel[channel].chcr;
    sync_mode = (control >> 9u) & 3u;
    /* Endpoint writes may trigger arbitration, but must not bypass the
     * timed GPU request re-assertion interval after a partial service. */
    control = bus->dma->channel[channel].chcr;
    sync_mode = (control >> 9u) & 3u;
    /* Transfer events are channel-local: DMA3 uses its dedicated counter,
     * while GPU/SPU/OTC use the shared data-word counter. */
    payload_before = channel == 3u
        ? psx_dma_cdrom_words_transferred(bus->dma)
        : psx_dma_data_words_transferred(bus->dma);
    headers_before = psx_dma_linked_list_headers_read(bus->dma);

    if (channel == 4u) {
        if (sync_mode == 1u && bus->spu) {
            bool completed = false;
            transfer_ok = psx_dma_execute_spu_request_block(
                bus->dma, bus->memory, bus->spu, &completed);
            if (transfer_ok && !completed) {
                /* A request-mode slice yields the bus between FIFO service
                 * windows. Model the SPU's buffer re-request latency on the
                 * shared system clock before servicing the next FIFO block. */
                if (bus->dma->spu_request_delay_cycles_remaining == 0u)
                    bus->dma->spu_request_delay_cycles_remaining =
                        PSX_DMA_SPU_REQUEST_RETRY_CYCLES;
                psx_dma_abort_channel(bus->dma, channel);
                psx_dma_record_transfer_event(bus->dma, channel, control,
                                              payload_before, headers_before,
                                              false);
                psx_dma_refresh_queue(bus->dma);
                bus_spu_raise_irq_if_needed(bus);
                return true;
            }
        } else if (sync_mode == 0u && bus->spu &&
            psx_dma_chopping_enabled(control)) {
            bool completed = false;
            const uint32_t window_cycles = psx_bus_chopping_window_cycles(
                bus->dma, control);
            transfer_ok = psx_dma_execute_spu_manual_window(
                bus->dma, bus->memory, bus->spu, &completed);
            if (transfer_ok) {
                bus->dma->chopping_in_progress = true;
                bus->dma->chopping_completion_pending = completed;
                bus->dma->chopping_dma_cycles_remaining = window_cycles;
                bus->dma->chopping_control = control;
                bus->dma->chopping_payload_before = payload_before;
                bus->dma->chopping_headers_before = headers_before;
                bus->dma->chopping_cpu_cycles_remaining = 0u;
                bus_spu_raise_irq_if_needed(bus);
                return true;
            }
        } else {
            transfer_ok = sync_mode == 0u && bus->spu &&
                psx_dma_execute_spu_manual(bus->dma, bus->memory, bus->spu);
        }
    } else if (channel == 3u) {
        bool completed = false;
        const uint64_t words_before =
            psx_dma_cdrom_words_transferred(bus->dma);
        transfer_ok = sync_mode == 0u && bus->cdrom &&
            psx_dma_execute_cdrom_window_deferred(
                bus->dma, bus->memory, bus->cdrom,
                PSX_CDROM_DMA_WINDOW_WORDS, &completed);
        if (transfer_ok) {
            const uint64_t words =
                psx_dma_cdrom_words_transferred(bus->dma) - words_before;
            bus->cdrom_dma_in_progress = true;
            bus->cdrom_dma_completion_pending = completed;
            bus->cdrom_dma_cycles_remaining =
                (uint32_t)(words * PSX_CDROM_DMA_WORD_CYCLES);
            if (bus->cdrom_dma_cycles_remaining == 0u)
                bus->cdrom_dma_cycles_remaining = 1u;
            bus->cdrom_dma_control = control;
            if (!bus->cdrom_dma_suspended) {
                bus->cdrom_dma_payload_before = payload_before;
                bus->cdrom_dma_headers_before = headers_before;
            } else {
                /* A new FIFO window resumes the suspended request. Preserve
                 * the original event baselines, but clear the visible
                 * suspended state once DMA3 owns the bus again. */
                bus->cdrom_dma_suspended = false;
            }
            return true;
        }
    } else if (channel == 6u) {
        transfer_ok = sync_mode == 0u &&
            psx_dma_execute_otc(bus->dma, bus->memory);
    } else if (sync_mode == 0u &&
               psx_dma_chopping_enabled(control)) {
        bool completed = false;
        if ((control & 1u) != 0u) {
            uint32_t remaining = bus->dma->channel[2].bcr & 0xffffu;
            const uint32_t window = psx_dma_chopping_dma_window(control);
            uint32_t burst_words;
            uint64_t accepted_before = bus->dma->manual_words_transferred;
            if (remaining == 0u) remaining = 0x10000u;
            burst_words = remaining < window ? remaining : window;
            bus->dma->chopping_window_words_total = burst_words;
            bus->dma->chopping_window_words_remaining = burst_words;
            transfer_ok = psx_dma_execute_gpu_manual_fifo_window(
                bus->dma, bus->memory, bus->gpu, burst_words, &completed);
            if (transfer_ok) {
                const uint64_t accepted =
                    bus->dma->manual_words_transferred - accepted_before;
                bus->dma->chopping_window_words_remaining -=
                    (uint32_t)accepted;
                bus->dma->gpu_manual_fifo_waiting =
                    bus->dma->chopping_window_words_remaining != 0u;
                bus->dma->chopping_in_progress = true;
                bus->dma->chopping_completion_pending = completed;
                bus->dma->chopping_dma_cycles_remaining =
                    bus->dma->chopping_window_words_remaining == 0u
                    ? burst_words + 6u : 0u;
                bus->dma->chopping_control = control;
                bus->dma->chopping_payload_before = payload_before;
                bus->dma->chopping_headers_before = headers_before;
                bus->dma->chopping_cpu_cycles_remaining = 0u;
                return true;
            }
        } else {
            const uint32_t window_cycles = psx_bus_chopping_window_cycles(
                bus->dma, control);
            transfer_ok = psx_dma_execute_gpu_manual_window(
                bus->dma, bus->memory, bus->gpu, &completed);
            if (transfer_ok) {
                bus->dma->chopping_in_progress = true;
                bus->dma->chopping_completion_pending = completed;
                bus->dma->chopping_dma_cycles_remaining = window_cycles;
                bus->dma->chopping_window_words_remaining = 0u;
                bus->dma->chopping_window_words_total = 0u;
                bus->dma->chopping_control = control;
                bus->dma->chopping_payload_before = payload_before;
                bus->dma->chopping_headers_before = headers_before;
                bus->dma->chopping_cpu_cycles_remaining = 0u;
                return true;
            }
        }
    } else if (sync_mode == 0u && (control & 1u) != 0u) {
        bool completed = false;
        transfer_ok = psx_dma_execute_gpu_manual_fifo_window(
            bus->dma, bus->memory, bus->gpu,
            PSX_DMA_GPU_REQUEST_WINDOW_WORDS, &completed);
        if (transfer_ok && !completed &&
            (bus->dma->channel[2].chcr & (1u << 24u)) != 0u) {
            bus->dma->gpu_manual_fifo_waiting = true;
            psx_dma_abort_channel(bus->dma, channel);
            psx_dma_record_transfer_event(bus->dma, channel, control,
                                          payload_before, headers_before,
                                          false);
            psx_dma_refresh_queue(bus->dma);
            return true;
        }
    } else if (sync_mode == 0u) {
        transfer_ok = psx_dma_execute_gpu_manual(bus->dma, bus->memory,
                                                 bus->gpu);
    } else if (sync_mode == 1u) {
        bool completed = false;
        transfer_ok = psx_dma_execute_gpu_request_window_fifo(
            bus->dma, bus->memory, bus->gpu,
            PSX_DMA_GPU_REQUEST_WINDOW_WORDS, &completed);
        if (transfer_ok && !completed &&
            (bus->dma->channel[2].chcr & (1u << 24u)) != 0u) {
            /* Yield the shared bus after one bounded GPU service quantum. */
            bus->dma->gpu_request_delay_cycles_remaining =
                PSX_DMA_GPU_REQUEST_RETRY_CYCLES;
            psx_dma_abort_channel(bus->dma, channel);
            psx_dma_record_transfer_event(bus->dma, channel, control,
                                          payload_before, headers_before,
                                          false);
            psx_dma_refresh_queue(bus->dma);
            return true;
        }
    } else if (sync_mode == 2u) {
        bool completed = false;
        transfer_ok = psx_dma_execute_gpu_linked_list_fifo_window(
            bus->dma, bus->memory, bus->gpu,
            PSX_DMA_GPU_REQUEST_WINDOW_WORDS, &completed);
        if (transfer_ok && !completed &&
            (bus->dma->channel[2].chcr & (1u << 24u)) != 0u) {
            bus->dma->gpu_linked_fifo_waiting = true;
            psx_dma_abort_channel(bus->dma, channel);
            psx_dma_record_transfer_event(bus->dma, channel, control,
                                          payload_before, headers_before,
                                          false);
            psx_dma_refresh_queue(bus->dma);
            return true;
        }
    } else {
        transfer_ok = false;
    }

    if (!transfer_ok) psx_dma_abort_channel(bus->dma, channel);
    psx_dma_record_transfer_event(bus->dma, channel, control,
                                  payload_before, headers_before,
                                  transfer_ok);
    psx_dma_refresh_queue(bus->dma);
    if (channel == 4u) bus_spu_raise_irq_if_needed(bus);
    return transfer_ok;
}


bool psx_bus_advance_dma_cycles(PsxBus *bus, uint32_t cpu_cycles)
{
    PsxDmaController *dma;
    if (!bus || !bus->initialized || !bus->dma) return false;
    dma = bus->dma;
    if (bus->mdec && ((dma->channel[0].chcr | dma->channel[1].chcr) & (1u << 24u)) != 0u &&
        psx_mdec_service(bus->mdec, dma, bus->memory, cpu_cycles))
        psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
    /* cas de loin le plus courant : aucun DMA arme, rien a faire */
    if (dma->direct && !((dma->channel[0].chcr | dma->channel[1].chcr | dma->channel[2].chcr | dma->channel[3].chcr | dma->channel[4].chcr |
                          dma->channel[5].chcr | dma->channel[6].chcr) & (1u << 24u)) &&
        !bus->cdrom_dma_in_progress && !bus->cdrom_dma_suspended && !dma->chopping_in_progress && dma->active_mask == 0u &&
        bus->write_queue_drain_cycles_remaining == 0u && bus->write_queue_count == 0u) {
        dma->queued_mask = 0u;
        return true;
    }

    /* If software clears CHCR.START during an active transfer, discard
     * the outstanding timed window. Already committed words remain valid;
     * cancellation must not generate a completion flag or IRQ. */
    if ((bus->cdrom_dma_in_progress || bus->cdrom_dma_suspended) &&
        (dma->channel[3].chcr & (1u << 24u)) == 0u) {
        psx_dma_abort_channel(dma, 3u);
        bus->cdrom_dma_in_progress = false;
        bus->cdrom_dma_completion_pending = false;
        bus->cdrom_dma_cycles_remaining = 0u;
        bus->cdrom_dma_suspended = false;
        psx_dma_record_transfer_event(
            dma, 3u, bus->cdrom_dma_control,
            bus->cdrom_dma_payload_before,
            bus->cdrom_dma_headers_before, false);
        psx_dma_refresh_queue(dma);
        psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
    }

    /* Le canal 6 (OTC) est toujours pret : s'il a ete arme (CHCR=0x11000002) sans que l'arbitrage s'execute a ce moment
     * (ecriture CPU differee, DPCR active ensuite...), on le relance ici plutot que de laisser le BIOS attendre sans fin. */
    if (!bus->cdrom_dma_in_progress && dma->active_mask == 0u &&
        (psx_dma_pending_mask(dma) & (1u << 6u)) != 0u && psx_dma_channel_enabled(dma, 6u)) {
        if (!bus_try_dma(bus)) return false;
        psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
    }

    /* DMA3 retains channel ownership while each bounded CD-ROM FIFO window
     * consumes its modeled bus interval. A large clock advance may cross
     * several windows; process every elapsed boundary deterministically. */
    while (bus->cdrom_dma_in_progress) {
        uint32_t window_cycles;
        bool completed = false;
        if (cpu_cycles < bus->cdrom_dma_cycles_remaining) {
            bus->cdrom_dma_cycles_remaining -= cpu_cycles;
            cpu_cycles = 0u;
            break;
        }
        window_cycles = bus->cdrom_dma_cycles_remaining;
        cpu_cycles -= window_cycles;
        bus->cdrom_dma_cycles_remaining = 0u;

        if (bus->cdrom_dma_completion_pending) {
            (void)psx_dma_complete_channel(dma, 3u);
            bus->cdrom_dma_in_progress = false;
            bus->cdrom_dma_completion_pending = false;
            bus->cdrom_dma_suspended = false;
            psx_dma_record_transfer_event(
                dma, 3u, bus->cdrom_dma_control,
                bus->cdrom_dma_payload_before,
                bus->cdrom_dma_headers_before, true);
            psx_dma_refresh_queue(dma);
            psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
            if (!bus_try_dma(bus)) return false;
            psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
            break;
        }

        {
            const uint64_t words_before = psx_dma_cdrom_words_transferred(dma);
            const bool transfer_ok = psx_dma_execute_cdrom_window_deferred(
                dma, bus->memory, bus->cdrom,
                PSX_CDROM_DMA_WINDOW_WORDS, &completed);
            if (!transfer_ok) {
                /* A sector boundary is a normal CD-ROM backpressure point:
                 * keep CHCR pending and release the DMA bus until the drive
                 * publishes the next sector. A real endpoint/RAM error while
                 * FIFO data remains is still an incomplete transfer failure. */
                if (bus->cdrom && bus->cdrom->data_count == 0u) {
                    psx_dma_abort_channel(dma, 3u);
                    bus->cdrom_dma_in_progress = false;
                    bus->cdrom_dma_completion_pending = false;
                    bus->cdrom_dma_cycles_remaining = 0u;
                    bus->cdrom_dma_suspended = true;
                    psx_dma_refresh_queue(dma);
                    psx_irq_set_line(bus->irq, 3u,
                                     psx_dma_irq_output(dma));
                    return true;
                }
                psx_dma_abort_channel(dma, 3u);
                bus->cdrom_dma_in_progress = false;
                bus->cdrom_dma_completion_pending = false;
                bus->cdrom_dma_cycles_remaining = 0u;
                bus->cdrom_dma_suspended = false;
                psx_dma_record_transfer_event(
                    dma, 3u, bus->cdrom_dma_control,
                    bus->cdrom_dma_payload_before,
                    bus->cdrom_dma_headers_before, false);
                psx_dma_refresh_queue(dma);
                psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
                return false;
            }
            {
                const uint64_t words =
                    psx_dma_cdrom_words_transferred(dma) - words_before;
                bus->cdrom_dma_cycles_remaining =
                    (uint32_t)(words * PSX_CDROM_DMA_WORD_CYCLES);
                if (bus->cdrom_dma_cycles_remaining == 0u)
                    bus->cdrom_dma_cycles_remaining = 1u;
            }
            bus->cdrom_dma_completion_pending = completed;
        }
        if (cpu_cycles == 0u) break;
    }
    if (bus->cdrom_dma_in_progress) return true;

    if (!dma->chopping_in_progress) {
        /* A DMA3 request may be armed before the CD-ROM has produced data.
         * The initial attempt leaves CHCR pending when the FIFO is empty;
         * retry it on the shared clock as soon as at least one word exists. */
        psx_dma_refresh_queue(dma);
        if (bus->cdrom && bus->cdrom->data_count >= 4u &&
            (psx_dma_queued_mask(dma) & (1u << 3u)) != 0u) {
            if (!bus_try_dma(bus)) return false;
            psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
            if (bus->cdrom_dma_in_progress) return true;
        }

        if (bus->write_queue_drain_cycles_remaining != 0u ||
            (bus->write_queue_count != 0u &&
             !psx_bus_drain_write_queue(bus)))
            return false;
        /* Request-mode GPU/SPU endpoints re-arbitrate on the shared
         * machine clock after their FIFO service windows. */
        const uint32_t spu_control = dma->channel[4].chcr;
        const uint32_t gpu_control = dma->channel[2].chcr;
        bool request_ready = false;
        if ((spu_control & (1u << 24u)) != 0u &&
            ((spu_control >> 9u) & 3u) == 1u) {
            if (cpu_cycles >= dma->spu_request_delay_cycles_remaining) {
                dma->spu_request_delay_cycles_remaining = 0u;
                request_ready = true;
            } else {
                dma->spu_request_delay_cycles_remaining -= cpu_cycles;
            }
        }
        if ((gpu_control & (1u << 24u)) != 0u &&
            ((gpu_control >> 9u) & 3u) == 1u) {
            if (cpu_cycles >= dma->gpu_request_delay_cycles_remaining) {
                dma->gpu_request_delay_cycles_remaining = 0u;
                request_ready = true;
            } else {
                dma->gpu_request_delay_cycles_remaining -= cpu_cycles;
            }
        }
        if (request_ready) {
            if (!bus_try_dma(bus)) return false;
            psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
        }
        if ((dma->gpu_manual_fifo_waiting ||
             dma->gpu_linked_fifo_waiting) &&
            (dma->channel[2].chcr & (1u << 24u)) != 0u &&
            psx_gpu_gp0_pending(bus->gpu) < 16u) {
            dma->gpu_manual_fifo_waiting = false;
            dma->gpu_linked_fifo_waiting = false;
            if (!bus_try_dma(bus)) return false;
            psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
        }
        return bus->write_queue_drain_cycles_remaining == 0u &&
               (bus->write_queue_count == 0u ||
                psx_bus_drain_write_queue(bus));
    }

    while (dma->chopping_in_progress) {
        /* A RAM-to-GP0 chopped burst is not timed until every word in the
         * burst has been accepted by the bounded FIFO. If the FIFO filled,
         * resume from the persistent source cursor after GPU service frees it. */
        if (dma->chopping_window_words_remaining != 0u) {
            const uint64_t accepted_before = dma->manual_words_transferred;
            bool completed = false;
            const bool transfer_ok = psx_dma_execute_gpu_manual_fifo_window(
                dma, bus->memory, bus->gpu,
                dma->chopping_window_words_remaining, &completed);
            if (!transfer_ok) {
                psx_dma_abort_channel(dma, 2u);
                dma->chopping_in_progress = false;
                dma->chopping_completion_pending = false;
                dma->chopping_window_words_remaining = 0u;
                dma->chopping_window_words_total = 0u;
                dma->chopping_dma_cycles_remaining = 0u;
                bus->write_queue_drain_cycles_remaining = 0u;
                psx_dma_record_transfer_event(
                    dma, 2u, dma->chopping_control,
                    dma->chopping_payload_before,
                    dma->chopping_headers_before, false);
                psx_dma_refresh_queue(dma);
                psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
                if (!psx_bus_drain_write_queue(bus)) return false;
                break;
            }
            {
                const uint64_t accepted =
                    dma->manual_words_transferred - accepted_before;
                dma->chopping_window_words_remaining -= (uint32_t)accepted;
            }
            if (completed) dma->chopping_completion_pending = true;
            if (dma->chopping_window_words_remaining != 0u) {
                dma->gpu_manual_fifo_waiting = true;
                break;
            }
            dma->gpu_manual_fifo_waiting = false;
            dma->chopping_dma_cycles_remaining =
                dma->chopping_window_words_total + 6u;
        }

        /* The W-buffer flush occupies the main RAM bus after a chopped DMA
         * burst. Its measured cost is advanced on the shared machine clock. */
        if (bus->write_queue_drain_cycles_remaining != 0u) {
            const uint32_t drain = bus->write_queue_drain_cycles_remaining;
            if (cpu_cycles < drain) {
                bus->write_queue_drain_cycles_remaining -= cpu_cycles;
                break;
            }
            cpu_cycles -= drain;
            bus->write_queue_drain_cycles_remaining = 0u;
            if (!psx_bus_drain_write_queue(bus)) return false;
            if (dma->chopping_completion_pending) {
                dma->chopping_completion_pending = false;
                dma->chopping_in_progress = false;
                dma->chopping_window_words_remaining = 0u;
                dma->chopping_window_words_total = 0u;
                dma->gpu_manual_fifo_waiting = false;
                if ((dma->chopping_control & 1u) != 0u)
                    (void)psx_dma_complete_channel(dma, 2u);
                psx_dma_record_transfer_event(
                    dma, 2u, dma->chopping_control,
                    dma->chopping_payload_before,
                    dma->chopping_headers_before, true);
                psx_dma_refresh_queue(dma);
                psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
                break;
            }
            dma->chopping_cpu_cycles_remaining =
                psx_dma_chopping_cpu_window(dma->chopping_control);
            if (cpu_cycles == 0u) break;
        }

        if (dma->chopping_dma_cycles_remaining != 0u) {
            const uint32_t window = dma->chopping_dma_cycles_remaining;
            if (cpu_cycles < window) {
                dma->chopping_dma_cycles_remaining -= cpu_cycles;
                break;
            }
            cpu_cycles -= window;
            dma->chopping_dma_cycles_remaining = 0u;
            bus->write_queue_drain_cycles_remaining =
                psx_bus_write_queue_drain_cycles(bus);
            if (bus->write_queue_drain_cycles_remaining != 0u) {
                if (cpu_cycles == 0u) break;
                continue;
            }
            if (!psx_bus_drain_write_queue(bus)) return false;
            if (dma->chopping_completion_pending) {
                dma->chopping_completion_pending = false;
                dma->chopping_in_progress = false;
                dma->chopping_window_words_remaining = 0u;
                dma->chopping_window_words_total = 0u;
                dma->gpu_manual_fifo_waiting = false;
                if ((dma->chopping_control & 1u) != 0u)
                    (void)psx_dma_complete_channel(dma, 2u);
                psx_dma_record_transfer_event(
                    dma, 2u, dma->chopping_control,
                    dma->chopping_payload_before,
                    dma->chopping_headers_before, true);
                psx_dma_refresh_queue(dma);
                psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
                break;
            }
            dma->chopping_cpu_cycles_remaining =
                psx_dma_chopping_cpu_window(dma->chopping_control);
            if (cpu_cycles == 0u) break;
        }

        if (dma->chopping_cpu_cycles_remaining != 0u) {
            const uint32_t cpu_window = dma->chopping_cpu_cycles_remaining;
            if (cpu_cycles < cpu_window) {
                dma->chopping_cpu_cycles_remaining -= cpu_cycles;
                break;
            }
            cpu_cycles -= cpu_window;
            dma->chopping_cpu_cycles_remaining = 0u;
        }

        {
            bool completed = false;
            bool transfer_ok;
            uint32_t window_cycles;
            if ((dma->chopping_control & 1u) != 0u) {
                uint32_t remaining = dma->channel[2].bcr & 0xffffu;
                const uint32_t window =
                    psx_dma_chopping_dma_window(dma->chopping_control);
                uint32_t burst_words;
                uint64_t accepted_before = dma->manual_words_transferred;
                if (remaining == 0u) remaining = 0x10000u;
                burst_words = remaining < window ? remaining : window;
                dma->chopping_window_words_total = burst_words;
                dma->chopping_window_words_remaining = burst_words;
                transfer_ok = psx_dma_execute_gpu_manual_fifo_window(
                    dma, bus->memory, bus->gpu, burst_words, &completed);
                if (transfer_ok) {
                    const uint64_t accepted =
                        dma->manual_words_transferred - accepted_before;
                    dma->chopping_window_words_remaining -=
                        (uint32_t)accepted;
                    dma->gpu_manual_fifo_waiting =
                        dma->chopping_window_words_remaining != 0u;
                    window_cycles = dma->chopping_window_words_remaining == 0u
                        ? burst_words + 6u : 0u;
                } else {
                    window_cycles = 0u;
                }
            } else {
                window_cycles = psx_bus_chopping_window_cycles(
                    dma, dma->chopping_control);
                transfer_ok = psx_dma_execute_gpu_manual_window(
                    dma, bus->memory, bus->gpu, &completed);
            }
            if (!transfer_ok) {
                psx_dma_abort_channel(dma, 2u);
                dma->chopping_in_progress = false;
                dma->chopping_completion_pending = false;
                dma->chopping_dma_cycles_remaining = 0u;
                bus->write_queue_drain_cycles_remaining = 0u;
                psx_dma_record_transfer_event(
                    dma, 2u, dma->chopping_control,
                    dma->chopping_payload_before,
                    dma->chopping_headers_before, false);
                psx_dma_refresh_queue(dma);
                psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(dma));
                if (!psx_bus_drain_write_queue(bus)) return false;
                break;
            }
            dma->chopping_dma_cycles_remaining = window_cycles;
            if (completed) dma->chopping_completion_pending = true;
            if (dma->chopping_window_words_remaining != 0u) break;
        }
        if (cpu_cycles == 0u) break;
    }
    return true;
}

bool psx_bus_cpu_write32(PsxBus *bus, uint32_t address, uint32_t value)
{
    if (!bus || !bus->initialized) return false;
    address = physical_address(address);
    bus_sync(bus, address, true);
    if (address == PSX_GPU_GP0_ADDR) {
        /* Do not overwrite or execute a command early: a full FIFO applies
         * backpressure to the issuing CPU instruction. */
        return psx_gpu_gp0_enqueue(bus->gpu, value);
    }
    return psx_bus_write32(bus, address, value);
}

bool psx_bus_write32(PsxBus *bus, uint32_t address, uint32_t value)
{
    if (!bus || !bus->initialized) return false;
    address = physical_address(address);
    bus_sync(bus, address, true);
    if (bus_ctrl_write(bus, address, 4u, (uint32_t)value)) return true;
    if (bus->sio && psx_sio0_write32(bus->sio, address, value)) {
        bus_sio_raise_irq_if_needed(bus);
        return true;
    }
    if (bus->dma && bus->dma->chopping_in_progress &&
        bus->dma->chopping_dma_cycles_remaining != 0u &&
        address < PSX_RAM_MIRROR_END)
        return psx_bus_queue_main_ram_write(bus, address, value, 4u);
    if (bus->dma && psx_dma_write32(bus->dma, address, value)) {
        bool transfer_ok = true;
        /* Clearing DMA3 CHCR.START is an immediate cancellation, not an
         * event deferred until the next machine-clock advance. Retire the
         * timed CD-ROM window here so no later arbiter pass can resume it. */
        if (address == PSX_DMA_BASE_ADDR + 0x38u &&
            (bus->dma->channel[3].chcr & (1u << 24u)) == 0u &&
            (bus->cdrom_dma_in_progress || bus->cdrom_dma_suspended)) {
            psx_dma_abort_channel(bus->dma, 3u);
            bus->cdrom_dma_in_progress = false;
            bus->cdrom_dma_completion_pending = false;
            bus->cdrom_dma_cycles_remaining = 0u;
            bus->cdrom_dma_suspended = false;
            psx_dma_record_transfer_event(
                bus->dma, 3u, bus->cdrom_dma_control,
                bus->cdrom_dma_payload_before,
                bus->cdrom_dma_headers_before, false);
            psx_dma_refresh_queue(bus->dma);
        }
        /* Re-arbitrate after any channel is armed or DPCR is changed. */
        if ((address >= PSX_DMA_BASE_ADDR &&
             address < PSX_DMA_BASE_ADDR + 0x70u &&
             ((address - PSX_DMA_BASE_ADDR) & 0x0fu) == 0x08u) ||
            address == PSX_DMA_DPCR_ADDR)
            transfer_ok = bus_try_dma(bus);
        if (bus->mdec && address <= PSX_DMA_BASE_ADDR + 0x18u && (address & 0x0fu) == 0x08u)
            (void)psx_mdec_service(bus->mdec, bus->dma, bus->memory, 0u);      /* DMA 0/1 arme ou annule */
        /* PS1 DMA is IRQ source 3. Keep the controller input synchronized
         * after DICR writes and after a channel completion changes its flags. */
        psx_irq_set_line(bus->irq, 3u, psx_dma_irq_output(bus->dma));
        return transfer_ok;
    }
    if (bus->spu && address >= PSX_SPU_BASE_ADDR &&
        address <= PSX_SPU_BASE_ADDR + PSX_SPU_REGISTER_BYTES - 4u) {
        if (!psx_spu_write16(bus->spu, address, (uint16_t)value))
            return false;
        if (address == PSX_SPU_BASE_ADDR + PSX_SPU_TRANSFER_DATA_OFFSET) {
            if (!psx_spu_write16(bus->spu, address,
                                 (uint16_t)(value >> 16u))) return false;
        } else if (!psx_spu_write16(bus->spu, address + 2u,
                                   (uint16_t)(value >> 16u))) {
            return false;
        }
        bus_spu_raise_irq_if_needed(bus);
        return true;
    }
    if (bus->mdec && (address & ~4u) == PSX_MDEC_DATA_ADDR) {
        if (address == PSX_MDEC_CTRL_ADDR) psx_mdec_write_control(bus->mdec, value);
        else psx_mdec_write_data(bus->mdec, bus->dma, bus->memory, value);
        return true;
    }
    if (address == PSX_GPU_GP0_ADDR) {
        const bool ok = psx_gpu_gp0_write(bus->gpu, value);
        if (ok) {
            psx_irq_set_line(bus->irq, 1u,
                             psx_gpu_irq_output(bus->gpu));
            /* GP0 can make a stalled request-mode DMA endpoint ready:
             * notably the final parameters of VRAM->CPU (C0h) readback. */
            if (bus->dma) {
                (void)bus_try_dma(bus);
                psx_irq_set_line(bus->irq, 3u,
                                 psx_dma_irq_output(bus->dma));
            }
        }
        return ok;
    }
    if (address == PSX_GPU_GP1_ADDR) {
        const bool ok = psx_gpu_gp1_write(bus->gpu, value);
        if (ok) {
            psx_irq_set_line(bus->irq, 1u, psx_gpu_irq_output(bus->gpu));
            /* Only GP1(04h) changes the GPU DMA direction. Avoid
             * retrying a stalled channel for unrelated display commands. */
            if (bus->dma && (value >> 24u) == 0x04u) {
                (void)bus_try_dma(bus);
                psx_irq_set_line(bus->irq, 3u,
                                 psx_dma_irq_output(bus->dma));
            }
        }
        return ok;
    }
    if (psx_irq_mmio_write32(bus->irq, address, value)) return true;
    if (psx_timers_write32(bus->timers, address, value)) return true;
    return psx_memory_write32(bus->memory, address, value) || (bus_io_hole(bus, address) && (address & 3u) == 0u);
}

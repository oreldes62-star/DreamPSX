#include "dreampsx/timers.h"

static bool decode_address(uint32_t address, unsigned *timer,
                           unsigned *reg)
{
    if (address < PSX_TIMER_BASE_ADDR) return false;
    const uint32_t offset = address - PSX_TIMER_BASE_ADDR;
    const unsigned index = (unsigned)(offset / PSX_TIMER_STRIDE);
    const unsigned slot = (unsigned)(offset % PSX_TIMER_STRIDE);
    if (index >= PSX_TIMER_COUNT || slot > 8u || (slot & 3u) != 0u)
        return false;
    *timer = index;
    *reg = slot / 4u;
    return true;
}

void psx_timers_reset(PsxTimers *timers)
{
    if (!timers) return;
    for (unsigned i = 0u; i < PSX_TIMER_COUNT; ++i) {
        timers->timer[i].counter = 0u;
        timers->timer[i].mode = 0u;
        timers->timer[i].target = 0u;
        timers->timer[i].irq_fired = false;
        timers->timer[i].sync_signal_active = false;
        timers->timer[i].sync_started = false;
    }
}

bool psx_timers_read16(PsxTimers *timers, uint32_t address,
                       uint16_t *value)
{
    unsigned index, reg;
    if (!timers || !value || !decode_address(address, &index, &reg))
        return false;
    PsxTimer *timer = &timers->timer[index];
    if (reg == 0u) {
        *value = timer->counter;
    } else if (reg == 1u) {
        *value = timer->mode;
        timer->mode &= (uint16_t)~(PSX_TIMER_MODE_REACHED_TARGET |
                                  PSX_TIMER_MODE_REACHED_OVERFLOW);
    } else {
        *value = timer->target;
    }
    return true;
}

bool psx_timers_read32(PsxTimers *timers, uint32_t address,
                       uint32_t *value)
{
    uint16_t half;
    if (!value || (address & 3u) != 0u ||
        !psx_timers_read16(timers, address, &half))
        return false;
    *value = half;
    return true;
}

bool psx_timers_write16(PsxTimers *timers, uint32_t address,
                        uint16_t value)
{
    unsigned index, reg;
    if (!timers || !decode_address(address, &index, &reg)) return false;
    PsxTimer *timer = &timers->timer[index];
    if (reg == 0u) {
        timer->counter = value;
    } else if (reg == 1u) {
        /* Mode writes reset the counter and clear read-only event flags. */
        timer->counter = 0u;
        timer->mode = (uint16_t)(value & 0x03ffu);
        timer->irq_fired = false;
        timer->sync_started = false;
    } else {
        timer->target = value;
    }
    return true;
}

bool psx_timers_write32(PsxTimers *timers, uint32_t address,
                        uint32_t value)
{
    if ((address & 3u) != 0u) return false;
    return psx_timers_write16(timers, address, (uint16_t)value);
}

bool psx_timers_set_sync_signal(PsxTimers *timers, unsigned index,
                                bool active)
{
    if (!timers || index >= PSX_TIMER_COUNT) return false;
    PsxTimer *timer = &timers->timer[index];
    const bool rising = !timer->sync_signal_active && active;
    timer->sync_signal_active = active;
    if (rising && (timer->mode & PSX_TIMER_MODE_SYNC_ENABLE) != 0u) {
        const unsigned sync_mode =
            (timer->mode >> PSX_TIMER_MODE_SYNC_SHIFT) & 3u;
        if (sync_mode == 1u || sync_mode == 2u)
            timer->counter = 0u;
        if (sync_mode == 3u)
            timer->sync_started = true;
    }
    return true;
}

static bool timer_sync_allows_ticks(const PsxTimer *timer, unsigned index)
{
    if ((timer->mode & PSX_TIMER_MODE_SYNC_ENABLE) == 0u)
        return true;
    const unsigned sync_mode =
        (timer->mode >> PSX_TIMER_MODE_SYNC_SHIFT) & 3u;
    if (index == 2u) return sync_mode == 1u || sync_mode == 2u;       /* timer 2 : arrete (0, 3) ou libre (1, 2) */
    switch (sync_mode) {
    case 0u: return !timer->sync_signal_active;
    case 1u: return true;
    case 2u: return timer->sync_signal_active;
    case 3u: return timer->sync_started;
    default: return true;
    }
}

bool psx_timers_advance(PsxTimers *timers, unsigned index,
                        uint32_t ticks)
{
    if (!timers || index >= PSX_TIMER_COUNT) return false;
    PsxTimer *timer = &timers->timer[index];
    while (ticks-- != 0u) {
        timer->counter = (uint16_t)(timer->counter + 1u);
        if (timer->counter == timer->target) {
            timer->mode |= PSX_TIMER_MODE_REACHED_TARGET;
            if ((timer->mode & PSX_TIMER_MODE_RESET_AT_TARGET) != 0u)
                timer->counter = 0u;
        }
        if (timer->counter == 0u &&
            (timer->mode & PSX_TIMER_MODE_RESET_AT_TARGET) == 0u)
            timer->mode |= PSX_TIMER_MODE_REACHED_OVERFLOW;
    }
    return true;
}

static PsxTimerClock selected_clock(unsigned index, uint16_t mode)
{
    const unsigned source = (mode >> PSX_TIMER_MODE_CLOCK_SHIFT) & 3u;
    /* Timers 0 et 1 : le bit 8 choisit l'horloge externe. Timer 2 : c'est le bit 9 (sources 2 et 3) qui divise par 8. */
    if (index == 0u)
        return (source & 1u) != 0u ? PSX_TIMER_CLOCK_DOT : PSX_TIMER_CLOCK_SYSTEM;
    if (index == 1u)
        return (source & 1u) != 0u ? PSX_TIMER_CLOCK_HBLANK : PSX_TIMER_CLOCK_SYSTEM;
    return (source & 2u) != 0u ? PSX_TIMER_CLOCK_SYSTEM_DIV8 : PSX_TIMER_CLOCK_SYSTEM;
}

bool psx_timers_running(const PsxTimers *timers, unsigned timer)
{
    return timers && timer < PSX_TIMER_COUNT && timer_sync_allows_ticks(&timers->timer[timer], timer);
}

bool psx_timers_advance_clock(PsxTimers *timers, unsigned index,
                              PsxTimerClock clock, uint32_t ticks,
                              uint8_t *irq_sources)
{
    if (!timers || index >= PSX_TIMER_COUNT ||
        clock > PSX_TIMER_CLOCK_SYSTEM_DIV8)
        return false;
    if (irq_sources) *irq_sources = 0u;
    PsxTimer *timer = &timers->timer[index];
    if (selected_clock(index, timer->mode) != clock ||
        !timer_sync_allows_ticks(timer, index))
        return true;

    while (ticks != 0u) {
        /* Saut en bloc : tant qu'on n'atteint ni la cible ni le debordement, les ticks ne font qu'incrementer le compteur. */
        {
            uint32_t to_target = (uint32_t)(uint16_t)(timer->target - timer->counter);
            uint32_t to_wrap = 0x10000u - (uint32_t)timer->counter;
            uint32_t quiet = to_target == 0u ? to_wrap : (to_target < to_wrap ? to_target : to_wrap);
            quiet -= 1u;                              /* le tick qui provoque l'evenement est traite normalement */
            if (quiet > ticks) quiet = ticks;
            if (quiet != 0u) {
                timer->counter = (uint16_t)(timer->counter + quiet);
                ticks -= quiet;
                if (ticks == 0u) break;
            }
        }
        ticks--;
        const uint16_t previous = timer->counter;
        timer->counter = (uint16_t)(previous + 1u);
        bool target = false;
        bool overflow = false;

        if (timer->counter == timer->target) {
            target = true;
            timer->mode |= PSX_TIMER_MODE_REACHED_TARGET;
            if ((timer->mode & PSX_TIMER_MODE_RESET_AT_TARGET) != 0u)
                timer->counter = 0u;
        }
        if (previous == 0xffffu) {
            overflow = true;
            timer->mode |= PSX_TIMER_MODE_REACHED_OVERFLOW;
        }

        const bool irq_event =
            (target && (timer->mode & PSX_TIMER_MODE_IRQ_TARGET) != 0u) ||
            (overflow && (timer->mode & PSX_TIMER_MODE_IRQ_OVERFLOW) != 0u);
        if (irq_event &&
            ((timer->mode & PSX_TIMER_MODE_IRQ_REPEAT) != 0u ||
             !timer->irq_fired)) {
            timer->irq_fired = true;
            if (irq_sources) *irq_sources |= (uint8_t)(1u << index);
        }
    }
    return true;
}

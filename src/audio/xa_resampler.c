#include "dreampsx/xa_resampler.h"
#include <string.h>

bool psx_xa_resampler_init(PsxXaResampler *resampler, uint32_t input_rate_hz)
{
    if (!resampler ||
        (input_rate_hz != 18900u && input_rate_hz != 37800u))
        return false;
    memset(resampler, 0, sizeof(*resampler));
    resampler->input_rate_hz = input_rate_hz;
    return true;
}

bool psx_xa_resampler_set_rate(PsxXaResampler *resampler,
                               uint32_t input_rate_hz)
{
    uint32_t phase;
    if (!resampler ||
        (input_rate_hz != 18900u && input_rate_hz != 37800u))
        return false;
    if (resampler->input_rate_hz == 0u)
        return psx_xa_resampler_init(resampler, input_rate_hz);

    /* XA sectors may switch coding cadence abruptly. Never interpolate
     * across two sectors with different rates: keep the fractional output
     * clock, but start a fresh two-sample window in the new segment. */
    phase = resampler->phase;
    memset(resampler, 0, sizeof(*resampler));
    resampler->input_rate_hz = input_rate_hz;
    resampler->phase = phase;
    return true;
}

void psx_xa_resampler_reset(PsxXaResampler *resampler)
{
    if (resampler) memset(resampler, 0, sizeof(*resampler));
}

bool psx_xa_resampler_needs_input(const PsxXaResampler *resampler)
{
    return resampler &&
           (!resampler->have_previous || !resampler->have_next);
}

bool psx_xa_resampler_push(PsxXaResampler *resampler,
                           int16_t left, int16_t right)
{
    if (!resampler || resampler->input_rate_hz == 0u) return false;
    if (!resampler->have_previous) {
        resampler->previous_left = left;
        resampler->previous_right = right;
        resampler->have_previous = true;
        return true;
    }
    if (resampler->have_next) return false;
    resampler->next_left = left;
    resampler->next_right = right;
    resampler->have_next = true;
    return true;
}

static int16_t interpolate(int16_t previous, int16_t next, uint32_t phase)
{
    const int64_t delta = (int32_t)next - (int32_t)previous;
    int64_t scaled = delta * (int64_t)phase;
    const int64_t half_rate =
        (int64_t)PSX_XA_RESAMPLER_OUTPUT_RATE_HZ / 2;
    scaled += scaled >= 0 ? half_rate : -half_rate;
    return (int16_t)((int32_t)previous +
        (int32_t)(scaled /
                 (int64_t)PSX_XA_RESAMPLER_OUTPUT_RATE_HZ));
}

bool psx_xa_resampler_read(PsxXaResampler *resampler,
                           int16_t *left, int16_t *right)
{
    if (!resampler || !left || !right ||
        !resampler->have_previous || !resampler->have_next)
        return false;

    *left = interpolate(resampler->previous_left,
                        resampler->next_left, resampler->phase);
    *right = interpolate(resampler->previous_right,
                         resampler->next_right, resampler->phase);
    resampler->phase += resampler->input_rate_hz;
    if (resampler->phase >= PSX_XA_RESAMPLER_OUTPUT_RATE_HZ) {
        resampler->phase -= PSX_XA_RESAMPLER_OUTPUT_RATE_HZ;
        resampler->previous_left = resampler->next_left;
        resampler->previous_right = resampler->next_right;
        resampler->have_next = false;
    }
    return true;
}

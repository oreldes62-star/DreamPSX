#ifndef DREAMPSX_XA_RESAMPLER_H
#define DREAMPSX_XA_RESAMPLER_H

#include <stdbool.h>
#include <stdint.h>

#define PSX_XA_RESAMPLER_OUTPUT_RATE_HZ 44100u

typedef struct {
    int16_t previous_left;
    int16_t previous_right;
    int16_t next_left;
    int16_t next_right;
    uint32_t input_rate_hz;
    uint32_t phase;
    bool have_previous;
    bool have_next;
} PsxXaResampler;

bool psx_xa_resampler_init(PsxXaResampler *resampler, uint32_t input_rate_hz);
/* Change source cadence while preserving the interpolation boundary. */
bool psx_xa_resampler_set_rate(PsxXaResampler *resampler,
                               uint32_t input_rate_hz);
void psx_xa_resampler_reset(PsxXaResampler *resampler);
bool psx_xa_resampler_needs_input(const PsxXaResampler *resampler);
bool psx_xa_resampler_push(PsxXaResampler *resampler,
                           int16_t left, int16_t right);
bool psx_xa_resampler_read(PsxXaResampler *resampler,
                           int16_t *left, int16_t *right);

#endif

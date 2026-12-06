#include "dreampsx/xa_resampler.h"
#include <assert.h>

static void test_18900(void)
{
    PsxXaResampler r;
    int16_t l = 0, right = 0;
    assert(psx_xa_resampler_init(&r, 18900u));
    assert(psx_xa_resampler_push(&r, 0, 0));
    assert(!psx_xa_resampler_read(&r, &l, &right));
    assert(psx_xa_resampler_push(&r, 1000, -1000));
    assert(psx_xa_resampler_read(&r, &l, &right));
    assert(l == 0 && right == 0);
    assert(psx_xa_resampler_read(&r, &l, &right));
    assert(l == 429 && right == -429);
    assert(psx_xa_resampler_read(&r, &l, &right));
    assert(l == 857 && right == -857);
    assert(!psx_xa_resampler_read(&r, &l, &right));
    assert(psx_xa_resampler_push(&r, 2000, -2000));
    assert(psx_xa_resampler_read(&r, &l, &right));
    assert(l == 1286 && right == -1286);
    assert(psx_xa_resampler_read(&r, &l, &right));
    assert(l == 1714 && right == -1714);
}

static void test_37800(void)
{
    PsxXaResampler r;
    int16_t l = 0, right = 0;
    assert(!psx_xa_resampler_init(&r, 44100u));
    assert(psx_xa_resampler_init(&r, 37800u));
    assert(psx_xa_resampler_push(&r, -1200, 1200));
    assert(psx_xa_resampler_push(&r, 1200, -1200));
    assert(psx_xa_resampler_read(&r, &l, &right));
    assert(l == -1200 && right == 1200);
    assert(psx_xa_resampler_read(&r, &l, &right));
    assert(l == 857 && right == -857);
    assert(!psx_xa_resampler_read(&r, &l, &right));
}

static void test_long_run_cadence(uint32_t input_rate_hz)
{
    PsxXaResampler r;
    const uint32_t output_frames = 44100u;
    uint32_t source_frames = 0u;
    int16_t left = 0;
    int16_t right = 0;

    assert(psx_xa_resampler_init(&r, input_rate_hz));
    for (uint32_t frame = 0u; frame < output_frames; ++frame) {
        while (psx_xa_resampler_needs_input(&r)) {
            assert(psx_xa_resampler_push(&r, 1234, -1234));
            ++source_frames;
        }
        assert(psx_xa_resampler_read(&r, &left, &right));
        assert(left == 1234 && right == -1234);
    }

    /* One output second must consume exactly the source-rate count plus
     * the interpolation look-ahead frame, with no accumulated drift. */
    assert(source_frames ==
           (uint32_t)(((uint64_t)output_frames * input_rate_hz) /
                      PSX_XA_RESAMPLER_OUTPUT_RATE_HZ) + 1u);
    assert(r.phase == 0u);
}

static void test_rate_transition_preserves_boundary(void)
{
    PsxXaResampler r;
    int16_t left = 0;
    int16_t right = 0;

    assert(psx_xa_resampler_init(&r, 18900u));
    assert(psx_xa_resampler_push(&r, 0, 0));
    assert(psx_xa_resampler_push(&r, 1000, -1000));
    /* Consume exactly the old-rate interval until its final sample is
     * retained as the left endpoint of the next interpolation interval. */
    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(r.have_previous && !r.have_next);
    assert(r.previous_left == 1000 && r.previous_right == -1000);
    assert(r.phase == 12600u);

    assert(psx_xa_resampler_set_rate(&r, 37800u));
    assert(r.input_rate_hz == 37800u);
    assert(r.have_previous && !r.have_next);
    assert(r.previous_left == 1000 && r.phase == 12600u);
    assert(psx_xa_resampler_push(&r, 2000, -2000));
    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(left == 1286 && right == -1286);
    assert(!psx_xa_resampler_set_rate(&r, 44100u));
}

int main(void)
{
    test_18900();
    test_37800();
    test_rate_transition_preserves_boundary();
    test_long_run_cadence(18900u);
    test_long_run_cadence(37800u);
    return 0;
}

#include "dreampsx/xa_resampler.h"
#include <assert.h>
#include <limits.h>
#include <stddef.h>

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

static void test_reset_and_input_backpressure(void)
{
    PsxXaResampler r;
    int16_t left = 123;
    int16_t right = -123;

    assert(psx_xa_resampler_init(&r, 18900u));
    assert(psx_xa_resampler_push(&r, 100, -100));
    assert(psx_xa_resampler_push(&r, 200, -200));
    /* A third source frame must not overwrite the interpolation window. */
    assert(!psx_xa_resampler_push(&r, 300, -300));
    assert(!psx_xa_resampler_read(&r, NULL, &right));
    assert(!psx_xa_resampler_read(&r, &left, NULL));
    assert(left == 123 && right == -123);

    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(left == 100 && right == -100);
    psx_xa_resampler_reset(&r);
    assert(r.input_rate_hz == 0u);
    assert(r.phase == 0u);
    assert(!r.have_previous && !r.have_next);
    assert(psx_xa_resampler_needs_input(&r));
    assert(!psx_xa_resampler_push(&r, 400, -400));
    assert(!psx_xa_resampler_read(&r, &left, &right));

    /* A new stream starts with no samples or phase carried from the old one. */
    assert(psx_xa_resampler_init(&r, 37800u));
    assert(psx_xa_resampler_push(&r, -500, 500));
    assert(psx_xa_resampler_push(&r, 500, -500));
    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(left == -500 && right == 500);
    psx_xa_resampler_reset(NULL);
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


static void test_extreme_signed_stereo_interpolation(void)
{
    PsxXaResampler r;
    int16_t left = 0;
    int16_t right = 0;

    assert(psx_xa_resampler_init(&r, 37800u));
    assert(psx_xa_resampler_push(&r, INT16_MIN, INT16_MAX));
    assert(psx_xa_resampler_push(&r, INT16_MAX, INT16_MIN));

    /* Phase zero must preserve both signed endpoints exactly. */
    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(left == INT16_MIN && right == INT16_MAX);

    /* The second output is 6/7 of the way through the source interval.
     * Wide intermediate arithmetic must keep opposite-polarity channels
     * symmetric without overflowing a 16-bit or signed 32-bit product. */
    assert(psx_xa_resampler_read(&r, &left, &right));
    assert(left == 23405 && right == -23405);
}

int main(void)
{
    test_18900();
    test_37800();
    test_extreme_signed_stereo_interpolation();
    test_reset_and_input_backpressure();
    test_long_run_cadence(18900u);
    test_long_run_cadence(37800u);
    return 0;
}

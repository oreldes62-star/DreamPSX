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

int main(void)
{
    test_18900();
    test_37800();
    return 0;
}

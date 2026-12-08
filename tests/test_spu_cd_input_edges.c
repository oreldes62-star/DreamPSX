#include "dreampsx/spu.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void write_register(PsxSpu *spu, uint32_t offset, uint16_t value)
{
    assert(psx_spu_write16(spu, PSX_SPU_BASE_ADDR + offset, value));
}

int main(void)
{
    PsxSpu spu;
    int16_t left = 0;
    int16_t right = 0;

    assert(psx_spu_init(&spu));

    /* Signed Q15 minimum is a valid -1.0 gain. Multiplying the most
     * negative input by it must not overflow a 16-bit intermediate. */
    write_register(&spu, PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu);
    write_register(&spu, PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu);
    write_register(&spu, PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x8000u);
    write_register(&spu, PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu);
    write_register(&spu, PSX_SPU_CONTROL_OFFSET, PSX_SPU_CD_AUDIO_ENABLE);
    assert(psx_spu_push_cd_audio_sample(&spu, INT16_MIN, INT16_MAX));
    assert(psx_spu_mix_sample(&spu, &left, &right));
    assert(left == 32766);
    assert(right == 32764);
    assert(!spu.cd_audio_pending);

    /* Negative AVOL reverses polarity independently on each channel.
     * The Q15 divisions truncate toward zero at both mixer stages. */
    psx_spu_reset(&spu);
    write_register(&spu, PSX_SPU_MASTER_VOLUME_LEFT_OFFSET, 0x3fffu);
    write_register(&spu, PSX_SPU_MASTER_VOLUME_RIGHT_OFFSET, 0x3fffu);
    write_register(&spu, PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0xc000u);
    write_register(&spu, PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x4000u);
    write_register(&spu, PSX_SPU_CONTROL_OFFSET, PSX_SPU_CD_AUDIO_ENABLE);
    assert(psx_spu_push_cd_audio_sample(&spu, 16000, -16000));
    assert(psx_spu_mix_sample(&spu, &left, &right));
    assert(left == -7999);
    assert(right == -7999);

    /* Disabled input is still consumed exactly once, never replayed after
     * software enables the CD input on a later frame. */
    psx_spu_reset(&spu);
    write_register(&spu, PSX_SPU_CD_VOLUME_LEFT_OFFSET, 0x7fffu);
    write_register(&spu, PSX_SPU_CD_VOLUME_RIGHT_OFFSET, 0x7fffu);
    assert(psx_spu_push_cd_audio_sample(&spu, 12000, 12000));
    assert(!psx_spu_mix_sample(&spu, &left, &right));
    assert(!spu.cd_audio_pending);
    write_register(&spu, PSX_SPU_CONTROL_OFFSET, PSX_SPU_CD_AUDIO_ENABLE);
    assert(!psx_spu_mix_sample(&spu, &left, &right));
    assert(left == 0 && right == 0);

    puts("DreamPSX SPU CD input edge tests: OK");
    return 0;
}

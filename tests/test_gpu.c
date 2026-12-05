#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "dreampsx/gpu.h"

int main(void)
{
    PsxGpu gpu;
    static uint16_t vram[PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT];
    uint16_t pixel = 0xffffu;
    uint32_t status = 0u;

    assert(psx_gpu_init(&gpu, vram, PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT));
    /* Fill timing estimator retains fractional per-pixel cost and
     * accounts for the command's 16-pixel width alignment and VRAM clipping. */
    assert(psx_gpu_estimate_fill_cycles_x100(0u, 0u, 1u, 2u) == 2256u);
    assert(psx_gpu_estimate_fill_cycles_x100(1008u, 511u, 31u, 3u) ==
           1628u);
    assert(psx_gpu_estimate_fill_cycles_x100(0u, 0u, 0u, 10u) == 0u);
    assert(psx_gpu_estimate_fill_cycles_x100(0u, 0u, 16u, 0u) == 0u);
    /* GP0(80h) wraps at VRAM edges; zero width/height encode full extents. */
    assert(psx_gpu_estimate_vram_copy_cycles_x100(2u, 1u) == 7352u);
    assert(psx_gpu_estimate_vram_copy_cycles_x100(0u, 1u) == 136124u);
    assert(psx_gpu_estimate_vram_copy_cycles_x100(1u, 0u) == 1144712u);
    /* Flat rectangle estimate applies draw-area clipping and fractional cost. */
    assert(psx_gpu_estimate_flat_rectangle_cycles_x100(
               &gpu, 0u, 1u, 2u) == 5506u);
    assert(psx_gpu_estimate_flat_rectangle_cycles_x100(
               &gpu, 1023u, 2u, 2u) == 5506u);
    assert(psx_gpu_estimate_flat_rectangle_cycles_x100(
               &gpu, 0u, 0u, 2u) == 0u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & 0x1c000000u) == 0x14000000u); /* ready cmd + DMA block */
    assert((status & (1u << 27u)) == 0u);

    /* GP0(1Fh) raises GPUSTAT IRQ and GP1(02h) acknowledges it. */
    assert(psx_gpu_gp0_write(&gpu, 0x1f000000u));
    assert(psx_gpu_irq_output(&gpu));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 24u)) != 0u);
    assert(psx_gpu_gp1_write(&gpu, 0x02000000u));
    assert(!psx_gpu_irq_output(&gpu));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 24u)) == 0u);

    /* GP1(04h): direction is mirrored in GPUSTAT bits 29-30 and
     * selects the meaning of the DMA request bit 25. */
    assert(psx_gpu_gp1_write(&gpu, 0x04000000u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (3u << 29u)) == 0u);
    assert((status & (1u << 25u)) == 0u);
    assert(psx_gpu_gp1_write(&gpu, 0x04000001u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (3u << 29u)) == (1u << 29u));
    assert((status & (1u << 25u)) != 0u); /* FIFO: GP0 accepts data */
    assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (3u << 29u)) == (2u << 29u));
    assert((status & (1u << 25u)) != 0u); /* CPU-to-GP0: write-ready */
    assert(psx_gpu_gp1_write(&gpu, 0x04000003u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (3u << 29u)) == (3u << 29u));
    assert((status & (1u << 25u)) == 0u); /* no GPUREAD data yet */
    assert(psx_gpu_gp1_write(&gpu, 0x04000000u));

    /* GPUSTAT readiness and DMA request must drop when the staging FIFO
     * is full, then return as soon as one slot is released. */
    assert(psx_gpu_gp1_write(&gpu, 0x04000001u));
    for (unsigned i = 0u; i < PSX_GPU_GP0_FIFO_CAPACITY; ++i)
        assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000000u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 25u)) == 0u);
    assert((status & (1u << 26u)) == 0u);
    assert((status & (1u << 28u)) == 0u);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 25u)) != 0u);
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, PSX_GPU_GP0_FIFO_CAPACITY,
                                   &serviced));
        assert(serviced == PSX_GPU_GP0_FIFO_CAPACITY - 1u);
    }
    assert(psx_gpu_gp1_write(&gpu, 0x04000002u));

    /* Exercise FIFO ring wrap-around: partially drain a full queue, refill
     * the freed slots, then verify the final state command remains last. */
    assert(psx_gpu_gp1_write(&gpu, 0x04000001u));
    for (unsigned i = 0u; i < PSX_GPU_GP0_FIFO_CAPACITY - 1u; ++i)
        assert(psx_gpu_gp0_enqueue(&gpu,
                                   (i & 1u) != 0u ? 0xe6000001u :
                                                    0xe6000000u));
    {
        const size_t first_batch = PSX_GPU_GP0_FIFO_CAPACITY / 2u;
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, first_batch, &serviced));
        assert(serviced == first_batch);
        for (size_t i = 0u; i < first_batch; ++i)
            assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000002u));
        assert(psx_gpu_gp0_pending(&gpu) ==
               PSX_GPU_GP0_FIFO_CAPACITY - 1u);
        assert(psx_gpu_gp0_service(&gpu, PSX_GPU_GP0_FIFO_CAPACITY,
                                   &serviced));
        assert(serviced == PSX_GPU_GP0_FIFO_CAPACITY - 1u);
    }
    assert(psx_gpu_gp0_pending(&gpu) == 0u);
    assert(!gpu.force_mask_bit);
    assert(gpu.check_mask_bit);
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp1_write(&gpu, 0x04000002u));

    /* An incomplete command is waiting for parameters, not a new command. */
    assert(psx_gpu_gp0_write(&gpu, 0x020000ffu));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) == 0u);
    assert((status & (1u << 28u)) == 0u);
    assert(psx_gpu_gp1_write(&gpu, 0x04000001u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 25u)) != 0u); /* FIFO mode has no modeled full state */
    assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 25u)) == 0u); /* write-FIFO-empty is not asserted */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & 0x14000000u) == 0x14000000u);

    /* GP0(02h): fill a 16-pixel-aligned VRAM rectangle. */
    assert(psx_gpu_gp0_write(&gpu, 0x020000ffu)); /* Red */
    assert(psx_gpu_gp0_write(&gpu, 3u | (4u << 16u))); /* XY */
    assert(psx_gpu_gp0_write(&gpu, 1u | (2u << 16u))); /* WH */
    assert(psx_gpu_vram_read(&gpu, 0u, 4u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 15u, 5u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 16u, 4u, &pixel));
    assert(pixel == 0u);
    assert(psx_gpu_vram_read(&gpu, 0u, 6u, &pixel));
    assert(pixel == 0u);

    /* GP1 command-buffer reset discards an incomplete command. */
    assert(psx_gpu_gp0_write(&gpu, 0x0200ff00u));
    assert(psx_gpu_gp0_write(&gpu, 0u));
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0u));
    assert(psx_gpu_vram_read(&gpu, 0u, 0u, &pixel));
    assert(pixel == 0u);

    /* A0 uploads an odd number of pixels, low halfword first. */
    assert(psx_gpu_gp1_write(&gpu, 0x04000002u));
    assert(psx_gpu_gp0_write(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_write(&gpu, 10u | (20u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 3u | (1u << 16u)));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) == 0u); /* image stream occupies GP0 */
    assert((status & (1u << 28u)) != 0u); /* DMA block can feed A0h pixels */
    assert((status & (1u << 25u)) != 0u); /* direction 2 requests upload */
    assert(psx_gpu_gp0_write(&gpu, 0x22221111u));
    assert(psx_gpu_gp0_write(&gpu, 0xdead3333u));
    assert(psx_gpu_vram_read(&gpu, 10u, 20u, &pixel) && pixel == 0x1111u);
    assert(psx_gpu_vram_read(&gpu, 11u, 20u, &pixel) && pixel == 0x2222u);
    assert(psx_gpu_vram_read(&gpu, 12u, 20u, &pixel) && pixel == 0x3333u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 25u)) != 0u); /* direction 2 can accept the next DMA block */
    assert((status & (1u << 26u)) != 0u); /* GP0 command port is available */
    assert((status & (1u << 28u)) != 0u); /* another DMA block may be accepted */

    /* E6 force/check mask controls also apply to CPU-to-VRAM uploads. */
    vram[21u * PSX_GPU_VRAM_WIDTH + 13u] = 0x8123u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000003u));
    assert(psx_gpu_gp0_write(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_write(&gpu, 12u | (21u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x22221111u));
    assert(psx_gpu_vram_read(&gpu, 12u, 21u, &pixel));
    assert(pixel == 0x9111u);
    assert(psx_gpu_vram_read(&gpu, 13u, 21u, &pixel));
    assert(pixel == 0x8123u);

    /* With force off, the uploaded source STP bit is retained. */
    vram[21u * PSX_GPU_VRAM_WIDTH + 14u] = 0u;
    vram[21u * PSX_GPU_VRAM_WIDTH + 15u] = 0x8123u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000002u));
    assert(psx_gpu_gp0_write(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_write(&gpu, 14u | (21u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x80018002u));
    assert(psx_gpu_vram_read(&gpu, 14u, 21u, &pixel));
    assert(pixel == 0x8002u);
    assert(psx_gpu_vram_read(&gpu, 15u, 21u, &pixel));
    assert(pixel == 0x8123u);
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));

    /* GP0(02h) fill explicitly ignores both E6 mask controls. */
    vram[22u * PSX_GPU_VRAM_WIDTH + 32u] = 0x8123u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000003u));
    assert(psx_gpu_gp0_write(&gpu, 0x020000ffu));
    assert(psx_gpu_gp0_write(&gpu, 32u | (22u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 32u, 22u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));

    /* GPUSTAT readiness follows the active GP0 transfer state. */
    assert(psx_gpu_gp0_write(&gpu, 0xc0000000u));
    assert(psx_gpu_gp0_write(&gpu, 10u | (20u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 3u | (1u << 16u)));
    assert(psx_gpu_gp1_write(&gpu, 0x04000003u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 27u)) != 0u); /* VRAM data available */
    assert((status & (1u << 25u)) != 0u); /* GPUREAD-to-CPU request */
    assert((status & (1u << 26u)) == 0u); /* command port occupied */
    assert((status & (1u << 28u)) == 0u); /* no new DMA block */
    { uint32_t data = 0u;
      assert(psx_gpu_read_data(&gpu, &data) && data == 0x22221111u);
      assert(psx_gpu_read_status(&gpu, &status));
      assert((status & (1u << 27u)) != 0u);
      assert(psx_gpu_read_data(&gpu, &data) && data == 0x00003333u);
      assert(psx_gpu_read_status(&gpu, &status));
      assert((status & (1u << 27u)) == 0u);
      assert((status & (1u << 25u)) == 0u);
      assert((status & 0x14000000u) == 0x14000000u); }
    assert(psx_gpu_gp1_write(&gpu, 0x04000000u));

    /* GP0(C0h) wraps both VRAM axes and packs an odd final pixel safely. */
    vram[511u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x1357u;
    vram[511u * PSX_GPU_VRAM_WIDTH] = 0x2468u;
    vram[0u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x369au;
    assert(psx_gpu_gp0_write(&gpu, 0xc0000000u));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (511u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (2u << 16u)));
    { uint32_t data = 0u;
      assert(psx_gpu_read_data(&gpu, &data));
      assert(data == 0x24681357u);
      assert(psx_gpu_read_data(&gpu, &data));
      assert(data == 0x0000369au);
      assert(psx_gpu_read_status(&gpu, &status));
      assert((status & (1u << 27u)) == 0u); }

    /* GP1(01h) aborts an unfinished VRAM-to-CPU read transfer. */
    assert(psx_gpu_gp0_write(&gpu, 0xc0000000u));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (511u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (2u << 16u)));
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 27u)) == 0u);
    assert((status & (1u << 26u)) != 0u);

    /* GP0 20h rasterizes a flat-shaded triangle at pixel centers. */
    assert(psx_gpu_gp0_write(&gpu, 0x2000ff00u)); /* Green */
    assert(psx_gpu_gp0_write(&gpu, 100u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 104u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 100u | (104u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 101u, 101u, &pixel));
    assert(pixel == 0x03e0u);
    assert(psx_gpu_vram_read(&gpu, 103u, 103u, &pixel));
    assert(pixel == 0u);

    /* Signed 11-bit coordinates are decoded and clipped at the VRAM edge. */
    assert(psx_gpu_gp0_write(&gpu, 0x200000ffu)); /* Red */
    assert(psx_gpu_gp0_write(&gpu, 0x7feu | (200u << 16u))); /* (-2,200) */
    assert(psx_gpu_gp0_write(&gpu, 2u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x7feu | (204u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 0u, 200u, &pixel));
    assert(pixel == 0x001fu);

    /* E3/E4 restrict primitive writes to the inclusive drawing area. */
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u | 201u | (201u << 10u)));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 202u | (202u << 10u)));
    assert(psx_gpu_gp0_write(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_write(&gpu, 200u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 204u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 200u | (204u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 201u, 201u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 200u, 200u, &pixel));
    assert(pixel == 0u);

    /* E5 signed offsets translate all three submitted vertices. */
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 1023u | (511u << 10u)));
    assert(psx_gpu_gp0_write(&gpu, 0xe5000000u | 10u | (20u << 11u)));
    assert(psx_gpu_gp0_write(&gpu, 0x2000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 100u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 104u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 100u | (104u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 111u, 121u, &pixel));
    assert(pixel == 0x03e0u);
    assert(psx_gpu_vram_read(&gpu, 101u, 101u, &pixel));
    assert(pixel == 0x03e0u); /* Existing primitive remains untouched. */

    /* Shared diagonal pixels belong to exactly one triangle. */
    assert(psx_gpu_gp0_write(&gpu, 0xe5000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x200000ffu)); /* First triangle red. */
    assert(psx_gpu_gp0_write(&gpu, 300u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 304u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 300u | (304u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x2000ff00u)); /* Second triangle green. */
    assert(psx_gpu_gp0_write(&gpu, 304u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 304u | (304u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 300u | (304u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 302u, 301u, &pixel));
    assert(pixel == 0x03e0u);

    /* GP0 40h draws a flat-shaded line, including both endpoints. */
    assert(psx_gpu_gp0_write(&gpu, 0x400000ffu));
    assert(psx_gpu_gp0_write(&gpu, 700u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 705u | (105u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 700u, 100u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 702u, 102u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 705u, 105u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 706u, 106u, &pixel));
    assert(pixel == 0u);

    /* GP0 50h interpolates RGB between the endpoints of a line. */
    assert(psx_gpu_gp0_write(&gpu, 0x500000ffu)); /* Red start. */
    assert(psx_gpu_gp0_write(&gpu, 720u | (120u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00ff0000u)); /* Blue end. */
    assert(psx_gpu_gp0_write(&gpu, 724u | (120u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 720u, 120u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 722u, 120u, &pixel));
    assert(pixel == 0x3c0fu);
    assert(psx_gpu_vram_read(&gpu, 724u, 120u, &pixel));
    assert(pixel == 0x7c00u);

    /* GP0(E1h).9 enables the documented 4x4 ordered dither matrix. */
    assert(psx_gpu_gp0_write(&gpu, 0xe1000200u));
    assert(psx_gpu_gp0_write(&gpu, 0x407f7f7fu));
    assert(psx_gpu_gp0_write(&gpu, 732u | (128u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 735u | (128u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 735u, 128u, &pixel));
    assert(pixel == 0x4210u); /* Matrix offset +1 lifts 127 to 128. */

    /* Gouraud polygons use the same matrix when dithering is enabled. */
    assert(psx_gpu_gp0_write(&gpu, 0x307f7f7fu));
    assert(psx_gpu_gp0_write(&gpu, 740u | (128u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x007f7f7fu));
    assert(psx_gpu_gp0_write(&gpu, 748u | (128u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x007f7f7fu));
    assert(psx_gpu_gp0_write(&gpu, 740u | (136u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 742u, 129u, &pixel));
    assert(pixel == 0x4210u); /* Matrix offset +3 lifts 127 to 130. */

    /* Rectangles remain undithered even while E1h.9 is set. */
    assert(psx_gpu_gp0_write(&gpu, 0x607f7f7fu));
    assert(psx_gpu_gp0_write(&gpu, 750u | (128u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 750u, 128u, &pixel));
    assert(pixel == 0x3defu);

    /* Restore dithering off for following baseline primitive checks. */
    assert(psx_gpu_gp0_write(&gpu, 0xe1000000u));

    /* GP0(E6h): force the destination mask bit on drawn line pixels. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000001u));
    assert(psx_gpu_gp0_write(&gpu, 0x4000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 780u | (150u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 782u | (150u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 781u, 150u, &pixel));
    assert(pixel == 0x83e0u);

    /* With check-mask enabled, an existing masked pixel is preserved. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000002u));
    assert(psx_gpu_gp0_write(&gpu, 0x400000ffu));
    assert(psx_gpu_gp0_write(&gpu, 780u | (150u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 782u | (150u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 781u, 150u, &pixel));
    assert(pixel == 0x83e0u);

    /* Clearing both E6h controls restores ordinary unmasked drawing. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x400000ffu));
    assert(psx_gpu_gp0_write(&gpu, 780u | (150u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 782u | (150u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 781u, 150u, &pixel));
    assert(pixel == 0x001fu);

    /* Gouraud triangles share the same destination mask pipeline. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000001u));
    assert(psx_gpu_gp0_write(&gpu, 0x3000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 790u | (150u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 794u | (150u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 790u | (154u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 791u, 151u, &pixel));
    assert(pixel == 0x83e0u);

    vram[151u * PSX_GPU_VRAM_WIDTH + 791u] = 0x8123u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000002u));
    assert(psx_gpu_gp0_write(&gpu, 0x3000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 790u | (150u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 794u | (150u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0000ff00u));
    assert(psx_gpu_gp0_write(&gpu, 790u | (154u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 791u, 151u, &pixel));
    assert(pixel == 0x8123u);
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));

    /* E6 mask controls also apply to textured rectangles. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0xe1000100u)); /* Direct 15-bit page. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000001u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 870u | (170u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 870u, 170u, &pixel));
    assert(pixel == 0xffffu);

    /* A masked destination blocks a textured rectangle write. */
    vram[170u * PSX_GPU_VRAM_WIDTH + 870u] = 0x8123u;
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x03e0u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000002u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 870u | (170u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 870u, 170u, &pixel));
    assert(pixel == 0x8123u);

    /* The same force/check behavior is shared by textured triangles. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000001u));
    assert(psx_gpu_gp0_write(&gpu, 0x25000000u));
    assert(psx_gpu_gp0_write(&gpu, 880u | (170u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 884u | (170u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 880u | (174u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 881u, 171u, &pixel));
    assert(pixel == 0xffffu);

    vram[171u * PSX_GPU_VRAM_WIDTH + 881u] = 0x8456u;
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x03e0u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000002u));
    assert(psx_gpu_gp0_write(&gpu, 0x25000000u));
    assert(psx_gpu_gp0_write(&gpu, 880u | (170u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 884u | (170u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 880u | (174u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 881u, 171u, &pixel));
    assert(pixel == 0x8456u);

    /* STP enables semi-transparency only for textured pixels that carry it. */
    assert(psx_gpu_gp0_write(&gpu, 0xe1000100u)); /* 16-bit texture page, ABR 0. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u)); /* Flush after texture VRAM update. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x801fu; /* Red texel, STP set. */
    vram[180u * PSX_GPU_VRAM_WIDTH + 890u] = 0x7c00u; /* Blue background. */
    assert(psx_gpu_gp0_write(&gpu, 0x67000000u)); /* Raw, semi-transparent. */
    assert(psx_gpu_gp0_write(&gpu, 890u | (180u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 890u, 180u, &pixel));
    assert(pixel == 0xbc0fu); /* Blended RGB retains the source STP mask bit. */

    /* Opaque textured drawing also copies STP into the destination mask bit. */
    vram[184u * PSX_GPU_VRAM_WIDTH + 890u] = 0u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u)); /* Raw, opaque. */
    assert(psx_gpu_gp0_write(&gpu, 890u | (184u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 890u, 184u, &pixel));
    assert(pixel == 0x801fu);

    /* The same command must not blend when the sampled texel has no STP. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x001fu;
    vram[181u * PSX_GPU_VRAM_WIDTH + 890u] = 0x7c00u;
    assert(psx_gpu_gp0_write(&gpu, 0x67000000u));
    assert(psx_gpu_gp0_write(&gpu, 890u | (181u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 890u, 181u, &pixel));
    assert(pixel == 0x001fu);

    /* E6 force-mask is applied after texture blending; check-mask blocks it. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x801fu;
    vram[182u * PSX_GPU_VRAM_WIDTH + 890u] = 0x7c00u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000001u));
    assert(psx_gpu_gp0_write(&gpu, 0x67000000u));
    assert(psx_gpu_gp0_write(&gpu, 890u | (182u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 890u, 182u, &pixel));
    assert(pixel == 0xbc0fu);

    vram[183u * PSX_GPU_VRAM_WIDTH + 890u] = 0xfc00u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000002u));
    assert(psx_gpu_gp0_write(&gpu, 0x67000000u));
    assert(psx_gpu_gp0_write(&gpu, 890u | (183u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 890u, 183u, &pixel));
    assert(pixel == 0xfc00u);

    /* Restore ordinary drawing before the following primitive tests. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));

    /* GP0(48h) draws a variable-length flat polyline until its end marker. */
    assert(psx_gpu_gp0_write(&gpu, 0x4800ff00u)); /* Green polyline. */
    assert(psx_gpu_gp0_write(&gpu, 730u | (130u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 734u | (130u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 734u | (134u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x50005000u));
    assert(psx_gpu_vram_read(&gpu, 732u, 130u, &pixel));
    assert(pixel == 0x03e0u);
    assert(psx_gpu_vram_read(&gpu, 734u, 132u, &pixel));
    assert(pixel == 0x03e0u);
    assert(psx_gpu_vram_read(&gpu, 735u, 133u, &pixel));
    assert(pixel == 0u);
    /* The end marker restores normal command decoding immediately. */
    assert(psx_gpu_gp0_write(&gpu, 0x680000ffu));
    assert(psx_gpu_gp0_write(&gpu, 740u | (130u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 740u, 130u, &pixel));
    assert(pixel == 0x001fu);

    /* GP0(58h) interpolates colors across each segment of a Gouraud polyline. */
    assert(psx_gpu_gp0_write(&gpu, 0x580000ffu)); /* Red first vertex. */
    assert(psx_gpu_gp0_write(&gpu, 760u | (140u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00ff0000u)); /* Blue second vertex. */
    assert(psx_gpu_gp0_write(&gpu, 764u | (140u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0000ff00u)); /* Green third vertex. */
    assert(psx_gpu_gp0_write(&gpu, 764u | (144u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x50005000u));
    assert(psx_gpu_vram_read(&gpu, 760u, 140u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 762u, 140u, &pixel));
    assert(pixel == 0x3c0fu);
    assert(psx_gpu_vram_read(&gpu, 764u, 140u, &pixel));
    assert(pixel == 0x7c00u);
    assert(psx_gpu_vram_read(&gpu, 764u, 142u, &pixel));
    assert(pixel == 0x3de0u);
    assert(psx_gpu_vram_read(&gpu, 764u, 144u, &pixel));
    assert(pixel == 0x03e0u);
    /* Normal GP0 commands are accepted after the Gouraud terminator. */
    assert(psx_gpu_gp0_write(&gpu, 0x680000ffu));
    assert(psx_gpu_gp0_write(&gpu, 770u | (140u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 770u, 140u, &pixel));
    assert(pixel == 0x001fu);

    /* Semi-transparent flat polyline uses the selected ABR blend mode. */
    vram[160u * PSX_GPU_VRAM_WIDTH + 791u] = 0x7c00u;
    assert(psx_gpu_gp0_write(&gpu, 0x4a0000ffu));
    assert(psx_gpu_gp0_write(&gpu, 790u | (160u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 792u | (160u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x55555555u));
    assert(psx_gpu_vram_read(&gpu, 791u, 160u, &pixel));
    assert(pixel == 0x3c0fu);

    /* Semi-transparent Gouraud polyline blends interpolated line colors. */
    vram[161u * PSX_GPU_VRAM_WIDTH + 801u] = 0x7c00u;
    assert(psx_gpu_gp0_write(&gpu, 0x5a0000ffu));
    assert(psx_gpu_gp0_write(&gpu, 800u | (161u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x000000ffu));
    assert(psx_gpu_gp0_write(&gpu, 802u | (161u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x55555555u));
    assert(psx_gpu_vram_read(&gpu, 801u, 161u, &pixel));
    assert(pixel == 0x3c0fu);

    /* GP1 command-buffer reset aborts an unfinished Gouraud polyline. */
    assert(psx_gpu_gp0_write(&gpu, 0x580000ffu));
    assert(psx_gpu_gp0_write(&gpu, 780u | (150u << 16u)));
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x680000ffu));
    assert(psx_gpu_gp0_write(&gpu, 782u | (150u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 782u, 150u, &pixel));
    assert(pixel == 0x001fu);

    /* GP0 30h interpolates the three vertex colors across a triangle. */
    assert(psx_gpu_gp0_write(&gpu, 0x300000ffu)); /* Vertex 0 red. */
    assert(psx_gpu_gp0_write(&gpu, 400u | (400u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0000ff00u)); /* Vertex 1 green. */
    assert(psx_gpu_gp0_write(&gpu, 404u | (400u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00ff0000u)); /* Vertex 2 blue. */
    assert(psx_gpu_gp0_write(&gpu, 400u | (404u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 401u, 401u, &pixel));
    assert(pixel == 0x2d67u);

    /* GP0 25h samples a direct 15-bit texture page. */
    vram[2u * PSX_GPU_VRAM_WIDTH + 2u] = 0x7c00u;
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 500u | (500u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 504u | (500u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 5u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 500u | (504u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (5u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 501u, 501u, &pixel));
    assert(pixel == 0x7c00u);

    /* Transparent zero texels leave the destination pixel untouched. */
    vram[10u * PSX_GPU_VRAM_WIDTH + 10u] = 0u;
    vram[451u * PSX_GPU_VRAM_WIDTH + 601u] = 0x1234u;
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 600u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 10u | (10u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 604u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 10u | (10u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 600u | (454u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 10u | (10u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 601u, 451u, &pixel));
    assert(pixel == 0x1234u);

    /* 24h modulates a white texel by the command's red vertex color. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0x240000ffu));
    assert(psx_gpu_gp0_write(&gpu, 750u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 754u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 750u | (454u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 751u, 451u, &pixel));
    assert(pixel == 0x001fu);

    /* Semi-transparency mode 0: average background and foreground. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0xffffu;
    vram[461u * PSX_GPU_VRAM_WIDTH + 461u] = 0u;
    assert(psx_gpu_gp0_write(&gpu, 0xe1000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 460u | (460u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 804u | (460u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 460u | (804u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 461u, 461u, &pixel));
    assert(pixel == 0xbdefu);

    /* Semi-transparency mode 1: saturated addition. */
    vram[471u * PSX_GPU_VRAM_WIDTH + 461u] = 0u;
    assert(psx_gpu_gp0_write(&gpu, 0xe1000020u));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 460u | (470u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 804u | (470u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01200000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 460u | (814u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 461u, 471u, &pixel));
    assert(pixel == 0xffffu);

    /* Semi-transparency mode 2: background minus foreground. */
    vram[481u * PSX_GPU_VRAM_WIDTH + 461u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0xe1000040u));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 460u | (480u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 804u | (480u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01400000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 460u | (824u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 461u, 481u, &pixel));
    assert(pixel == 0x8000u);

    /* Semi-transparency mode 3: quarter foreground plus background. */
    vram[491u * PSX_GPU_VRAM_WIDTH + 461u] = 0u;
    assert(psx_gpu_gp0_write(&gpu, 0xe1000060u));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 460u | (490u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 804u | (490u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01600000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 460u | (834u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 461u, 491u, &pixel));
    assert(pixel == 0x9ce7u);

    /* 4-bit indexed texture: packed nibble is resolved through CLUT. */
    vram[257u * PSX_GPU_VRAM_WIDTH] = 0x0030u;
    vram[30u * PSX_GPU_VRAM_WIDTH + 3u] = 0x4210u;
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 650u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, (30u << 22u) | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 654u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00100000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 650u | (454u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 651u, 451u, &pixel));
    assert(pixel == 0x4210u);

    /* 8-bit indexed texture: byte index is resolved through CLUT. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0500u;
    vram[50u * PSX_GPU_VRAM_WIDTH + 5u] = 0x6318u;
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 700u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, (50u << 22u) | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 704u | (450u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00800000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 700u | (454u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 701u, 451u, &pixel));
    assert(pixel == 0x6318u);
    /* 8bpp cache mapping: U=1,V=1 occupies entry row 1, column 0. */
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_depth[8u] == 1u);
    assert(gpu.texture_cache_block[8u] == 0u);
    assert(gpu.texture_cache_data[8u][0] == 0x0500u);


    /* GP0(E2h) remaps direct 15-bit texture coordinates before sampling. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    vram[9u * PSX_GPU_VRAM_WIDTH + 9u] = 0x4210u;
    assert(psx_gpu_gp0_write(&gpu, 0xe2000000u | 1u | (1u << 5u) |
                             (1u << 10u) | (1u << 15u)));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 800u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 804u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 800u | (104u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 801u, 101u, &pixel));
    assert(pixel == 0x4210u);

    /* Texture-window offsets are ANDed with their masks before shifting. */
    assert(psx_gpu_gp0_write(&gpu, 0xe2000000u | 1u | (1u << 5u) |
                             (3u << 10u) | (3u << 15u)));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 860u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 864u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 860u | (104u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 861u, 101u, &pixel));
    assert(pixel == 0x4210u);

    /* Variable textured rectangles must apply the same texture window. */
    vram[9u * PSX_GPU_VRAM_WIDTH + 9u] = 0x4210u;
    assert(psx_gpu_gp0_write(&gpu, 0xe1000100u)); /* 15-bit texture page. */
    assert(psx_gpu_gp0_write(&gpu, 0xe2000000u | 1u | (1u << 5u) |
                             (1u << 10u) | (1u << 15u)));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 880u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 880u, 100u, &pixel));
    assert(pixel == 0x4210u);

    /* Modulated textured rectangle: half intensity in all RGB channels. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    assert(!gpu.texture_cache_valid[74u]);
    vram[9u * PSX_GPU_VRAM_WIDTH + 9u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0x64404040u));
    assert(psx_gpu_gp0_write(&gpu, 890u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(gpu.texture_cache_valid[74u]);
    assert(gpu.texture_cache_data[74u][1] == 0x7fffu);
    assert(psx_gpu_vram_read(&gpu, 890u, 100u, &pixel));
    assert(pixel == 0x3defu);

    /* Modulation must happen before STP semi-transparency blending. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    vram[9u * PSX_GPU_VRAM_WIDTH + 9u] = 0xffffu;
    vram[100u * PSX_GPU_VRAM_WIDTH + 900u] = 0x001fu;
    assert(psx_gpu_gp0_write(&gpu, 0x66404040u));
    assert(psx_gpu_gp0_write(&gpu, 900u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 900u, 100u, &pixel));
    assert(pixel == 0x9cf7u);

    /* The same transform is applied before indexed 4-bit CLUT lookup. */
    vram[265u * PSX_GPU_VRAM_WIDTH + 2u] = 0x0030u;
    vram[30u * PSX_GPU_VRAM_WIDTH + 3u] = 0x4210u;
    assert(psx_gpu_gp0_write(&gpu, 0xe2000000u | 1u | (1u << 5u) |
                             (1u << 10u) | (1u << 15u)));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 820u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, (30u << 22u) | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 824u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00100000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 820u | (104u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 821u, 101u, &pixel));
    assert(pixel == 0x4210u);

    /* 8-bit indexed textures use the same remapped U/V coordinates. */
    vram[265u * PSX_GPU_VRAM_WIDTH + 4u] = 0x0500u;
    vram[50u * PSX_GPU_VRAM_WIDTH + 5u] = 0x6318u;
    assert(psx_gpu_gp0_write(&gpu, 0xe2000000u | 1u | (1u << 5u) |
                             (1u << 10u) | (1u << 15u)));
    assert(psx_gpu_gp0_write(&gpu, 0x27000000u));
    assert(psx_gpu_gp0_write(&gpu, 840u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, (50u << 22u) | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 844u | (100u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00900000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 840u | (104u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 841u, 101u, &pixel));
    assert(pixel == 0x6318u);

    /* GP0(34h) interpolates vertex colors while sampling a textured triangle. */
    /* Clear the texture window left enabled by the preceding E2h tests. */
    assert(psx_gpu_gp0_write(&gpu, 0xe2000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0x340000ffu)); /* Red vertex 0. */
    assert(psx_gpu_gp0_write(&gpu, 900u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0000ff00u)); /* Green vertex 1. */
    assert(psx_gpu_gp0_write(&gpu, 904u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00ff0000u)); /* Blue vertex 2. */
    assert(psx_gpu_gp0_write(&gpu, 900u | (304u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 901u, 300u, &pixel));
    assert(pixel == 0x1efeu);

    /* Modulated 4-bit CLUT triangle: palette white becomes red. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0010u; /* U=1 selects nibble 1. */
    vram[30u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0x240000ffu));
    assert(psx_gpu_gp0_write(&gpu, 920u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
                             (30u << 22u) | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 924u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 920u | (304u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 921u, 301u, &pixel));
    assert(pixel == 0x001fu);

    /* Modulated 8-bit CLUT triangle uses the same RGB path. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0500u;
    vram[30u * PSX_GPU_VRAM_WIDTH + 5u] = 0x7fffu;
    assert(psx_gpu_gp0_write(&gpu, 0x240000ffu));
    assert(psx_gpu_gp0_write(&gpu, 928u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
                             (30u << 22u) | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 932u | (300u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x00800000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 928u | (304u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_vram_read(&gpu, 929u, 301u, &pixel));
    assert(pixel == 0x001fu);

    /* Indexed CLUT STP texels blend after RGB modulation. */
    {
        static const uint16_t expected_indexed_blends[4] = {
            0xbdffu, 0xffffu, 0x8000u, 0x9cffu
        };

        /* 4-bit CLUT: U=1 selects index 1, whose palette entry has STP. */
        vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0010u;
        vram[30u * PSX_GPU_VRAM_WIDTH + 1u] = 0xffffu;
        vram[321u * PSX_GPU_VRAM_WIDTH + 941u] = 0x001fu;
        assert(psx_gpu_gp0_write(&gpu, 0x26808080u));
        assert(psx_gpu_gp0_write(&gpu, 940u | (320u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, (30u << 22u) | 1u | (1u << 8u)));
        assert(psx_gpu_gp0_write(&gpu, 944u | (320u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
        assert(psx_gpu_gp0_write(&gpu, 940u | (324u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
        assert(psx_gpu_vram_read(&gpu, 941u, 321u, &pixel));
        assert(pixel == expected_indexed_blends[0]);

        /* 8-bit CLUT: verify each of the four TPage blend modes. */
        vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0500u;
        vram[30u * PSX_GPU_VRAM_WIDTH + 5u] = 0xffffu;
        for (unsigned mode = 0u; mode < 4u; ++mode) {
            const unsigned x = 950u + mode * 8u;
            vram[321u * PSX_GPU_VRAM_WIDTH + x + 1u] = 0x001fu;
            assert(psx_gpu_gp0_write(&gpu, 0x26808080u));
            assert(psx_gpu_gp0_write(&gpu, x | (320u << 16u)));
            assert(psx_gpu_gp0_write(&gpu,
                                     (30u << 22u) | 1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, (x + 4u) | (320u << 16u)));
            assert(psx_gpu_gp0_write(&gpu,
                                     0x00800000u | (mode << 21u) |
                                     1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, x | (324u << 16u)));
            assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
            assert(psx_gpu_vram_read(&gpu, x + 1u, 321u, &pixel));
            assert(pixel == expected_indexed_blends[mode]);
        }
    }

    /* GP0(36h): Gouraud modulation and STP blending in all four modes. */
    {
        static const uint16_t expected_blends[4] = {
            0xbdffu, 0xffffu, 0x8000u, 0x9cffu
        };
        assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
        vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0xffffu;
        for (unsigned mode = 0u; mode < 4u; ++mode) {
            vram[461u * PSX_GPU_VRAM_WIDTH + 961u] = 0x001fu;
            assert(psx_gpu_gp0_write(&gpu,
                                     0xe1000000u | ((3u - mode) << 5u)));
            assert(psx_gpu_gp0_write(&gpu, 0x36808080u));
            assert(psx_gpu_gp0_write(&gpu, 960u | (460u << 16u)));
            assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
            assert(psx_gpu_gp0_write(&gpu, 964u | (460u << 16u)));
            assert(psx_gpu_gp0_write(&gpu,
                                     0x01000000u | (mode << 21u) |
                                     1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
            assert(psx_gpu_gp0_write(&gpu, 960u | (464u << 16u)));
            assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
            assert(psx_gpu_vram_read(&gpu, 961u, 461u, &pixel));
            assert(pixel == expected_blends[mode]);
        }

        /* An STP-clear texel is copied without blending, even in mode 1. */
        assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
        vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
        vram[461u * PSX_GPU_VRAM_WIDTH + 961u] = 0x001fu;
        assert(psx_gpu_gp0_write(&gpu, 0xe1000000u));
        assert(psx_gpu_gp0_write(&gpu, 0x36808080u));
        assert(psx_gpu_gp0_write(&gpu, 960u | (460u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
        assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
        assert(psx_gpu_gp0_write(&gpu, 964u | (460u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, 0x01000000u | (1u << 21u) |
                                 1u | (1u << 8u)));
        assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
        assert(psx_gpu_gp0_write(&gpu, 960u | (464u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
        assert(psx_gpu_vram_read(&gpu, 961u, 461u, &pixel));
        assert(pixel == 0x7fffu);
    }

    /* Gouraud-shaded indexed textures: CLUT, modulation and STP blend. */
    {
        static const uint16_t expected_gouraud_indexed[4] = {
            0xbdffu, 0xffffu, 0x8000u, 0x9cffu
        };

        /* 4-bit CLUT index 1 points to an STP white texel. */
        vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0010u;
        vram[30u * PSX_GPU_VRAM_WIDTH + 1u] = 0xffffu;
        for (unsigned mode = 0u; mode < 4u; ++mode) {
            const unsigned x = 960u + mode * 8u;
            vram[501u * PSX_GPU_VRAM_WIDTH + x + 1u] = 0x001fu;
            assert(psx_gpu_gp0_write(&gpu, 0x36808080u));
            assert(psx_gpu_gp0_write(&gpu, x | (500u << 16u)));
            assert(psx_gpu_gp0_write(&gpu,
                                     (30u << 22u) | 1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
            assert(psx_gpu_gp0_write(&gpu, (x + 4u) | (500u << 16u)));
            assert(psx_gpu_gp0_write(&gpu,
                                     (mode << 21u) | 1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
            assert(psx_gpu_gp0_write(&gpu, x | (504u << 16u)));
            assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
            assert(psx_gpu_vram_read(&gpu, x + 1u, 501u, &pixel));
            assert(pixel == expected_gouraud_indexed[mode]);
        }

        /* 8-bit CLUT index 5 exercises the indexed Gouraud path too. */
        vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0500u;
        vram[30u * PSX_GPU_VRAM_WIDTH + 5u] = 0xffffu;
        for (unsigned mode = 0u; mode < 4u; ++mode) {
            const unsigned x = 960u + mode * 8u;
            vram[481u * PSX_GPU_VRAM_WIDTH + x + 1u] = 0x001fu;
            assert(psx_gpu_gp0_write(&gpu, 0x36808080u));
            assert(psx_gpu_gp0_write(&gpu, x | (480u << 16u)));
            assert(psx_gpu_gp0_write(&gpu,
                                     (30u << 22u) | 1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
            assert(psx_gpu_gp0_write(&gpu, (x + 4u) | (480u << 16u)));
            assert(psx_gpu_gp0_write(&gpu,
                                     0x00800000u | (mode << 21u) |
                                     1u | (1u << 8u)));
            assert(psx_gpu_gp0_write(&gpu, 0x00808080u));
            assert(psx_gpu_gp0_write(&gpu, x | (484u << 16u)));
            assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
            assert(psx_gpu_vram_read(&gpu, x + 1u, 481u, &pixel));
            assert(pixel == expected_gouraud_indexed[mode]);
        }
    }

    /* GP0(80h) copies VRAM rectangles without draw-area clipping. */
    vram[40u * PSX_GPU_VRAM_WIDTH + 400u] = 0x1234u;
    vram[40u * PSX_GPU_VRAM_WIDTH + 401u] = 0x8002u;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 400u | (40u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 500u | (41u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 500u, 41u, &pixel));
    assert(pixel == 0x1234u);
    assert(psx_gpu_vram_read(&gpu, 501u, 41u, &pixel));
    assert(pixel == 0x8002u);

    /* E6 force/check controls apply independently to copied halfwords. */
    vram[40u * PSX_GPU_VRAM_WIDTH + 410u] = 0x3456u;
    vram[40u * PSX_GPU_VRAM_WIDTH + 411u] = 0x4567u;
    vram[41u * PSX_GPU_VRAM_WIDTH + 510u] = 0x8123u;
    vram[41u * PSX_GPU_VRAM_WIDTH + 511u] = 0u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000003u));
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 410u | (40u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 510u | (41u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 510u, 41u, &pixel));
    assert(pixel == 0x8123u);
    assert(psx_gpu_vram_read(&gpu, 511u, 41u, &pixel));
    assert(pixel == 0xc567u);

    /* A horizontal overlap uses the original source row, not smeared data. */
    vram[42u * PSX_GPU_VRAM_WIDTH + 600u] = 0x1111u;
    vram[42u * PSX_GPU_VRAM_WIDTH + 601u] = 0x2222u;
    vram[42u * PSX_GPU_VRAM_WIDTH + 602u] = 0x3333u;
    vram[42u * PSX_GPU_VRAM_WIDTH + 603u] = 0x4444u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 600u | (42u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 601u | (42u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 4u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 601u, 42u, &pixel));
    assert(pixel == 0x1111u);
    assert(psx_gpu_vram_read(&gpu, 602u, 42u, &pixel));
    assert(pixel == 0x2222u);
    assert(psx_gpu_vram_read(&gpu, 603u, 42u, &pixel));
    assert(pixel == 0x3333u);
    assert(psx_gpu_vram_read(&gpu, 604u, 42u, &pixel));
    assert(pixel == 0x4444u);

    /* Vertical overlap is traversed bottom-up to preserve source rows. */
    vram[44u * PSX_GPU_VRAM_WIDTH + 620u] = 0x1111u;
    vram[45u * PSX_GPU_VRAM_WIDTH + 620u] = 0x2222u;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 620u | (44u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 620u | (45u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (2u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 620u, 45u, &pixel));
    assert(pixel == 0x1111u);
    assert(psx_gpu_vram_read(&gpu, 620u, 46u, &pixel));
    assert(pixel == 0x2222u);

    /* Wrapped source/destination rectangles can overlap across VRAM edges. */
    vram[511u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x1357u;
    vram[511u * PSX_GPU_VRAM_WIDTH] = 0x2468u;
    vram[0u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x369au;
    vram[0u * PSX_GPU_VRAM_WIDTH] = 0x48bcu;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (511u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0u));
    assert(psx_gpu_gp0_write(&gpu, 2u | (2u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 0u, 0u, &pixel));
    assert(pixel == 0x1357u);
    assert(psx_gpu_vram_read(&gpu, 1u, 0u, &pixel));
    assert(pixel == 0x2468u);
    assert(psx_gpu_vram_read(&gpu, 0u, 1u, &pixel));
    assert(pixel == 0x369au);
    assert(psx_gpu_vram_read(&gpu, 1u, 1u, &pixel));
    assert(pixel == 0x48bcu);

    /* A zero GP0(80h) width encodes the full 1024-pixel VRAM row. */
    vram[50u * PSX_GPU_VRAM_WIDTH] = 0x5a5au;
    vram[50u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x6b6bu;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 0u | (50u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 100u | (51u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 16u));
    assert(psx_gpu_vram_read(&gpu, 100u, 51u, &pixel));
    assert(pixel == 0x5a5au);
    assert(psx_gpu_vram_read(&gpu, 99u, 51u, &pixel));
    assert(pixel == 0x6b6bu);

    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));

    /* GPU reset clears texture-window state. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(gpu.texture_window_mask_x == 0u);
    assert(gpu.texture_window_mask_y == 0u);
    assert(gpu.texture_window_offset_x == 0u);
    assert(gpu.texture_window_offset_y == 0u);

    /* GPU reset preserves VRAM but restores status and parser state. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_read_status(&gpu, &status));
    assert(status == 0x14802000u);
    assert(psx_gpu_vram_read(&gpu, 0u, 4u, &pixel));
    assert(pixel == 0x001fu);
    assert(!psx_gpu_vram_read(&gpu, 1024u, 0u, &pixel));

    /* A full GPU reset aborts a partially consumed GPUREAD transfer,
     * restores port readiness, and leaves VRAM contents untouched. */
    vram[60u * PSX_GPU_VRAM_WIDTH + 40u] = 0x1111u;
    vram[60u * PSX_GPU_VRAM_WIDTH + 41u] = 0x2222u;
    vram[60u * PSX_GPU_VRAM_WIDTH + 42u] = 0x3333u;
    vram[60u * PSX_GPU_VRAM_WIDTH + 43u] = 0x4444u;
    assert(psx_gpu_gp0_write(&gpu, 0xc0000000u));
    assert(psx_gpu_gp0_write(&gpu, 40u | (60u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 4u | (1u << 16u)));
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 27u)) != 0u);
    {
        uint32_t data = 0u;
        assert(psx_gpu_read_data(&gpu, &data));
        assert(data == 0x22221111u);
        assert(psx_gpu_read_status(&gpu, &status));
        assert((status & (1u << 27u)) != 0u);
        assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
        assert(psx_gpu_read_status(&gpu, &status));
        assert((status & (1u << 27u)) == 0u);
        assert((status & (1u << 26u)) != 0u);
        assert(psx_gpu_read_data(&gpu, &data));
        assert(data == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 42u, 60u, &pixel));
    assert(pixel == 0x3333u);
    assert(psx_gpu_vram_read(&gpu, 43u, 60u, &pixel));
    assert(pixel == 0x4444u);

    /* Bounded GP0 queue: capacity, saturation, wrap-around and ordered drain. */
    assert(psx_gpu_gp0_pending(&gpu) == 0u);
    for (unsigned i = 0u; i < 16u; ++i)
        assert(psx_gpu_gp0_enqueue(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_pending(&gpu) == 16u);
    assert(!psx_gpu_gp0_enqueue(&gpu, 0x00000000u));
    {
        size_t serviced = 99u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(psx_gpu_gp0_pending(&gpu) == 9u);
        for (unsigned i = 0u; i < 7u; ++i)
            assert(psx_gpu_gp0_enqueue(&gpu, 0x00000000u));
        assert(psx_gpu_gp0_pending(&gpu) == 16u);
        assert(psx_gpu_gp0_service(&gpu, 32u, &serviced));
        assert(serviced == 16u);
        assert(psx_gpu_gp0_pending(&gpu) == 0u);
    }

    /* A queued fill is parsed, then holds the execution engine busy until
     * its fractional timing estimate expires. Later FIFO commands wait and
     * VRAM remains unchanged until the fill completion edge. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[100u * PSX_GPU_VRAM_WIDTH + 700u] = 0x7777u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x020000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 700u | (100u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 3u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
        assert(gpu.gp0_fill_busy);
        assert(gpu.gp0_busy_cycles_x100 == 1628u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 700u, 100u, &pixel));
    assert(pixel == 0x7777u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) == 0u);
    assert((status & (1u << 28u)) == 0u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1600u));
    assert(gpu.gp0_fill_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 27u));
    assert(gpu.gp0_fill_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1u));
    assert(!gpu.gp0_fill_busy);
    assert(psx_gpu_vram_read(&gpu, 700u, 100u, &pixel));
    assert(pixel == 0x001fu);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(gpu.force_mask_bit);
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));

    /* A queued 80h copy remains invisible until its measured busy interval
     * completes; wrapped source coordinates and the captured descriptor are
     * retained while later GP0 commands wait in the FIFO. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[200u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x1357u;
    vram[200u * PSX_GPU_VRAM_WIDTH] = 0x2468u;
    vram[201u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x369au;
    vram[201u * PSX_GPU_VRAM_WIDTH] = 0x48bcu;
    vram[210u * PSX_GPU_VRAM_WIDTH + 10u] = 0xaaaau;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 1023u | (200u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (210u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 2u | (2u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 5u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_copy_busy);
        assert(gpu.gp0_busy_cycles_x100 == 9704u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 10u, 210u, &pixel) && pixel == 0xaaaau);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) == 0u);
    assert((status & (1u << 28u)) == 0u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 9703u));
    assert(gpu.gp0_copy_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1u));
    assert(!gpu.gp0_copy_busy);
    assert(psx_gpu_vram_read(&gpu, 10u, 210u, &pixel) && pixel == 0x1357u);
    assert(psx_gpu_vram_read(&gpu, 11u, 210u, &pixel) && pixel == 0x2468u);
    assert(psx_gpu_vram_read(&gpu, 10u, 211u, &pixel) && pixel == 0x369au);
    assert(psx_gpu_vram_read(&gpu, 11u, 211u, &pixel) && pixel == 0x48bcu);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(gpu.force_mask_bit);
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));

    /* A deferred copy whose destination overlaps the source vertically
     * must retain memmove-like row ordering: bottom rows are copied first. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[300u * PSX_GPU_VRAM_WIDTH + 100u] = 0x1111u;
    vram[300u * PSX_GPU_VRAM_WIDTH + 101u] = 0x2222u;
    vram[300u * PSX_GPU_VRAM_WIDTH + 102u] = 0x3333u;
    vram[301u * PSX_GPU_VRAM_WIDTH + 100u] = 0x4444u;
    vram[301u * PSX_GPU_VRAM_WIDTH + 101u] = 0x5555u;
    vram[301u * PSX_GPU_VRAM_WIDTH + 102u] = 0x6666u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 100u | (300u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 100u | (301u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 3u | (2u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_copy_busy);
    }
    assert(psx_gpu_vram_read(&gpu, 100u, 301u, &pixel) &&
           pixel == 0x4444u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 9955u));
    assert(gpu.gp0_copy_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1u));
    assert(!gpu.gp0_copy_busy);
    assert(psx_gpu_vram_read(&gpu, 100u, 301u, &pixel) &&
           pixel == 0x1111u);
    assert(psx_gpu_vram_read(&gpu, 101u, 301u, &pixel) &&
           pixel == 0x2222u);
    assert(psx_gpu_vram_read(&gpu, 102u, 301u, &pixel) &&
           pixel == 0x3333u);
    assert(psx_gpu_vram_read(&gpu, 100u, 302u, &pixel) &&
           pixel == 0x4444u);
    assert(psx_gpu_vram_read(&gpu, 101u, 302u, &pixel) &&
           pixel == 0x5555u);
    assert(psx_gpu_vram_read(&gpu, 102u, 302u, &pixel) &&
           pixel == 0x6666u);

    /* Queued A0 upload changes VRAM only when the GPU services its words. */
    vram[100u * PSX_GPU_VRAM_WIDTH + 700u] = 0x7777u;
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 700u | (100u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 2u | (1u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x56781234u));
    assert(psx_gpu_vram_read(&gpu, 700u, 100u, &pixel));
    assert(pixel == 0x7777u);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 3u, &serviced));
        assert(serviced == 3u);
        assert(psx_gpu_vram_read(&gpu, 700u, 100u, &pixel));
        assert(pixel == 0x7777u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(psx_gpu_vram_read(&gpu, 700u, 100u, &pixel));
    assert(pixel == 0x1234u);
    assert(psx_gpu_vram_read(&gpu, 701u, 100u, &pixel));
    assert(pixel == 0x5678u);

    /* GP1 reset discards queued words without touching their destination. */
    vram[100u * PSX_GPU_VRAM_WIDTH + 710u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 710u | (100u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x0000abcdu));
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_pending(&gpu) == 0u);
    assert(psx_gpu_vram_read(&gpu, 710u, 100u, &pixel));
    assert(pixel == 0x5555u);

    /* Flat 1x1 rectangle is staged as a timed operation. The pixel stays
     * unchanged until its 52.53-cycle busy interval completes, and later
     * FIFO commands cannot execute early. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[120u * PSX_GPU_VRAM_WIDTH + 800u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x680000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 800u | (120u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 3u, &serviced));
        assert(serviced == 2u);
        assert(gpu.gp0_rectangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 5253u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 800u, 120u, &pixel));
    assert(pixel == 0x5555u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) == 0u);
    assert((status & (1u << 28u)) == 0u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 5252u));
    assert(gpu.gp0_rectangle_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1u));
    assert(!gpu.gp0_rectangle_busy);
    assert(psx_gpu_vram_read(&gpu, 800u, 120u, &pixel));
    assert(pixel == 0x001fu);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(gpu.force_mask_bit);

    /* Flat triangle timing counts actual pixel-center coverage: this
     * right triangle covers six pixels inside a 5-row clipped bounding box.
     * Its v2 baseline cost is 50 + 6*5 + 6*0.51 = 83.06 cycles. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[10u * PSX_GPU_VRAM_WIDTH + 10u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 14u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (14u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u)); /* Must wait for draw completion. */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 5u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 8306u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
        assert(!gpu.force_mask_bit);
        /* Readiness stays low until the final raster cycle, even though
         * the complete triangle packet has already left the FIFO. */
        assert(psx_gpu_read_status(&gpu, &status));
        assert((status & (1u << 26u)) == 0u);
        assert((status & (1u << 28u)) == 0u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
        assert(!gpu.force_mask_bit);
    }
    assert(psx_gpu_vram_read(&gpu, 10u, 10u, &pixel));
    assert(pixel == 0x5555u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 8305u));
    assert(gpu.gp0_triangle_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1u));
    assert(!gpu.gp0_triangle_busy);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
        assert(gpu.force_mask_bit);
    }
    /* Once the queued state command is consumed, both intake paths recover. */
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);
    assert(psx_gpu_vram_read(&gpu, 10u, 10u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 12u, 10u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 11u, 11u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 13u, 10u, &pixel));
    assert(pixel == 0x0000u);

    /* Two flat triangles queued back-to-back must execute in FIFO order.
     * Servicing stops at the first timed draw, then resumes at the second. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 40u | (40u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 44u | (40u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 40u | (44u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x2000ff00u));
    assert(psx_gpu_gp0_enqueue(&gpu, 50u | (50u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 54u | (50u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 50u | (54u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(psx_gpu_gp0_pending(&gpu) == 4u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_triangle_busy);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(psx_gpu_gp0_pending(&gpu) == 0u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_triangle_busy);
    assert(psx_gpu_vram_read(&gpu, 40u, 40u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 50u, 50u, &pixel));
    assert(pixel == 0x03e0u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);

    /* A flat draw followed by a Gouraud draw must preserve packet boundaries
     * and dispatch the second primitive with its own timed pipeline. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[60u * PSX_GPU_VRAM_WIDTH + 60u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 60u | (60u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 64u | (60u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 60u | (64u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x300000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 70u | (70u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x0000ff00u));
    assert(psx_gpu_gp0_enqueue(&gpu, 74u | (70u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x00ff0000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 70u | (74u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 10u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(!gpu.gp0_gouraud_triangle_busy);
        assert(psx_gpu_gp0_pending(&gpu) == 6u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_triangle_busy);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 6u, &serviced));
        assert(serviced == 6u);
        assert(gpu.gp0_gouraud_triangle_busy);
        assert(!gpu.gp0_triangle_busy);
        assert(psx_gpu_gp0_pending(&gpu) == 0u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_gouraud_triangle_busy);
    assert(psx_gpu_vram_read(&gpu, 60u, 60u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 70u, 70u, &pixel));
    assert(pixel != 0x5555u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);

    /* A flat draw followed by a raw textured draw must preserve the
     * seven-word textured packet and dispatch it only after the first draw. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x1234u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 80u | (80u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 84u | (80u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 80u | (84u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x25000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 90u | (90u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 94u | (90u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 90u | (94u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 11u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(!gpu.gp0_textured_triangle_busy);
        assert(psx_gpu_gp0_pending(&gpu) == 7u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_triangle_busy);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(gpu.gp0_textured_triangle_busy);
        assert(!gpu.gp0_triangle_busy);
        assert(psx_gpu_gp0_pending(&gpu) == 0u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(psx_gpu_vram_read(&gpu, 80u, 80u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 90u, 90u, &pixel));
    assert(pixel == 0x1234u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);

    /* Reversing triangle winding must preserve both pixel-center coverage
     * and the incremental-edge timing estimate. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (14u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 14u | (10u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 8306u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, 8306u));
    assert(!gpu.gp0_triangle_busy);
    assert(psx_gpu_vram_read(&gpu, 10u, 10u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 11u, 11u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 13u, 10u, &pixel));
    assert(pixel == 0u);

    /* A triangle extending beyond the draw-area window must only
     * rasterize pixel centers inside the clipped 3x3 box. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u | 10u | (10u << 10u)));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 12u | (12u << 10u)));
    for (unsigned y = 10u; y <= 12u; ++y)
        for (unsigned x = 10u; x <= 12u; ++x)
            vram[y * PSX_GPU_VRAM_WIDTH + x] = 0u;
    vram[10u * PSX_GPU_VRAM_WIDTH + 9u] = 0u;
    vram[10u * PSX_GPU_VRAM_WIDTH + 13u] = 0u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 6u | (6u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 20u | (6u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 6u | (20u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 > 0u);
        assert(psx_gpu_advance_cycles_x100(
            &gpu, gpu.gp0_busy_cycles_x100));
    }

    assert(!gpu.gp0_triangle_busy);
    for (unsigned y = 10u; y <= 12u; ++y)
        for (unsigned x = 10u; x <= 12u; ++x) {
            assert(psx_gpu_vram_read(&gpu, x, y, &pixel));
            assert(pixel == 0x001fu);
        }
    assert(psx_gpu_vram_read(&gpu, 9u, 10u, &pixel));
    assert(pixel == 0u);
    assert(psx_gpu_vram_read(&gpu, 13u, 10u, &pixel));
    assert(pixel == 0u);
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));

    /* A collinear flat triangle has zero area: it must complete without
     * consuming raster cycles or changing any VRAM pixel. */
    vram[22u * PSX_GPU_VRAM_WIDTH + 22u] = 0x5aa5u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 20u | (20u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 24u | (24u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 28u | (28u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(!gpu.gp0_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 22u, 22u, &pixel));
    assert(pixel == 0x5aa5u);

    /* A flat triangle with two coincident vertices is also zero-area. */
    vram[26u * PSX_GPU_VRAM_WIDTH + 26u] = 0x3cc3u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 26u | (26u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 26u | (26u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 31u | (26u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(!gpu.gp0_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 26u, 26u, &pixel));
    assert(pixel == 0x3cc3u);

    /* Gouraud triangles with duplicate vertices must also be discarded
     * without entering the timed FIFO busy state. */
    vram[36u * PSX_GPU_VRAM_WIDTH + 36u] = 0x6996u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x30ff0000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 36u | (36u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x0000ff00u));
    assert(psx_gpu_gp0_enqueue(&gpu, 36u | (36u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x000000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 42u | (36u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 6u, &serviced));
        assert(serviced == 6u);
        assert(!gpu.gp0_gouraud_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 36u, 36u, &pixel));
    assert(pixel == 0x6996u);

    /* A triangle fully outside the draw area is discarded immediately. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u | 10u | (10u << 10u)));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 12u | (12u << 10u)));
    vram[11u * PSX_GPU_VRAM_WIDTH + 11u] = 0x4bb4u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 30u | (30u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 34u | (30u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 30u | (34u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(!gpu.gp0_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 11u, 11u, &pixel));
    assert(pixel == 0x4bb4u);

    /* Negative vertex coordinates must clip against the VRAM draw area,
     * not wrap around to the opposite edge of VRAM. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 2u | (2u << 10u)));
    for (unsigned y = 0u; y <= 2u; ++y)
        for (unsigned x = 0u; x <= 2u; ++x)
            vram[y * PSX_GPU_VRAM_WIDTH + x] = 0u;
    vram[1u * PSX_GPU_VRAM_WIDTH + 3u] = 0x6cc6u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x7f6u | (0x7f6u << 16u))); /* -10,-10 */
    assert(psx_gpu_gp0_enqueue(&gpu, 20u | (0x7f6u << 16u)));    /* 20,-10 */
    assert(psx_gpu_gp0_enqueue(&gpu, 0x7f6u | (20u << 16u)));    /* -10,20 */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(psx_gpu_advance_cycles_x100(
            &gpu, gpu.gp0_busy_cycles_x100));
    }
    for (unsigned y = 0u; y <= 2u; ++y)
        for (unsigned x = 0u; x <= 2u; ++x) {
            assert(psx_gpu_vram_read(&gpu, x, y, &pixel));
            assert(pixel == 0x001fu);
        }
    assert(psx_gpu_vram_read(&gpu, 3u, 1u, &pixel));
    assert(pixel == 0x6cc6u);

    /* Clipping at the rightmost VRAM draw-area edge must retain the
     * final in-range pixel and leave the pixel just outside untouched. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u | 1021u | (400u << 10u)));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 1023u | (402u << 10u)));
    vram[400u * PSX_GPU_VRAM_WIDTH + 1020u] = 0x6cc6u;
    vram[400u * PSX_GPU_VRAM_WIDTH + 1021u] = 0u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 900u | (400u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1023u | (400u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 900u | (623u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(psx_gpu_advance_cycles_x100(
            &gpu, gpu.gp0_busy_cycles_x100));
    }
    assert(psx_gpu_vram_read(&gpu, 1021u, 400u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 1020u, 400u, &pixel));
    assert(pixel == 0x6cc6u);

    /* Top-edge clipping keeps the first VRAM row and does not wrap. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u | 100u));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 102u | (1u << 10u)));
    vram[0u * PSX_GPU_VRAM_WIDTH + 100u] = 0u;
    vram[0u * PSX_GPU_VRAM_WIDTH + 99u] = 0x6cc6u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 100u | (0x7f6u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 102u | (0x7f6u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 100u | (10u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(psx_gpu_advance_cycles_x100(
            &gpu, gpu.gp0_busy_cycles_x100));
    }
    assert(psx_gpu_vram_read(&gpu, 100u, 0u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 99u, 0u, &pixel));
    assert(pixel == 0x6cc6u);

    /* Bottom-edge clipping retains the final VRAM row without wrapping. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe3000000u | 900u | (510u << 10u)));
    assert(psx_gpu_gp0_write(&gpu, 0xe4000000u | 902u | (511u << 10u)));
    vram[511u * PSX_GPU_VRAM_WIDTH + 900u] = 0u;
    vram[511u * PSX_GPU_VRAM_WIDTH + 899u] = 0x6cc6u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 900u | (501u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 902u | (501u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 900u | (521u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(psx_gpu_advance_cycles_x100(
            &gpu, gpu.gp0_busy_cycles_x100));
    }
    assert(psx_gpu_vram_read(&gpu, 900u, 511u, &pixel));
    assert(pixel == 0x001fu);
    assert(psx_gpu_vram_read(&gpu, 899u, 511u, &pixel));
    assert(pixel == 0x6cc6u);

    /* Gouraud triangle GP0(30h): the five interleaved color/XY
     * parameters are retained while the primitive is busy. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[10u * PSX_GPU_VRAM_WIDTH + 10u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x300000ffu)); /* red vertex 0 */
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x0000ff00u)); /* green vertex 1 */
    assert(psx_gpu_gp0_enqueue(&gpu, 14u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x00ff0000u)); /* blue vertex 2 */
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (14u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u)); /* later state command */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 6u);
        assert(gpu.gp0_gouraud_triangle_busy);
        /* Both GP0 command intake and DMA block intake pause during draw. */
        assert(psx_gpu_read_status(&gpu, &status));
        assert((status & (1u << 26u)) == 0u);
        assert((status & (1u << 28u)) == 0u);
        assert(gpu.gp0_busy_cycles_x100 == 8306u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 10u, 10u, &pixel));
    assert(pixel == 0x5555u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 8305u));
    assert(gpu.gp0_gouraud_triangle_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1u));
    assert(!gpu.gp0_gouraud_triangle_busy);
    assert(psx_gpu_vram_read(&gpu, 10u, 10u, &pixel));
    assert(pixel != 0x5555u);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(gpu.force_mask_bit);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);

    /* Textured GP0(25h): defer texture sampling and preserve the full
     * command descriptor until the busy interval expires. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x1234u;
    vram[10u * PSX_GPU_VRAM_WIDTH + 10u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x25000000u)); /* Raw textured triangle. */
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 14u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (14u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u)); /* Later state command. */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(gpu.gp0_textured_triangle_busy);
        /* Textured rasterization applies the same GPUSTAT backpressure. */
        assert(psx_gpu_read_status(&gpu, &status));
        assert((status & (1u << 26u)) == 0u);
        assert((status & (1u << 28u)) == 0u);
        /* v2 cold 15bpp: 130 + 4*5 + 6*3.48 = 170.88 cycles. */
        assert(gpu.gp0_busy_cycles_x100 == 17088u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 10u, 10u, &pixel));
    assert(pixel == 0x5555u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 17087u));
    assert(gpu.gp0_textured_triangle_busy);
    assert(psx_gpu_advance_cycles_x100(&gpu, 1u));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(psx_gpu_vram_read(&gpu, 10u, 10u, &pixel));
    assert(pixel == 0x1234u);
    /* Six covered samples use one texel-cache entry: one cold miss,
     * followed by five warm hits. These counters are diagnostic only. */
    assert(gpu.texture_cache_last_draw_misses == 1u);
    assert(gpu.texture_cache_last_draw_hits == 5u);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);

    /* A second draw sampling the same six texels should reuse the resident
     * cache entry completely: six hits and no reload. */
    assert(psx_gpu_gp0_enqueue(&gpu, 0x25000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 30u | (30u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 34u | (30u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 30u | (34u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(gpu.gp0_textured_triangle_busy);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, 17088u));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(gpu.texture_cache_last_draw_misses == 0u);
    assert(gpu.texture_cache_last_draw_hits == 6u);

    /* GP0(01h) must invalidate the resident entry in FIFO order. The next
     * draw returns to one cold miss followed by five hits; cumulative
     * counters remain useful while the per-draw counters report this draw. */
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x25000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 30u | (30u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 34u | (30u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 30u | (34u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 8u);
        assert(gpu.gp0_textured_triangle_busy);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, 17088u));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(gpu.texture_cache_last_draw_misses == 1u);
    assert(gpu.texture_cache_last_draw_hits == 5u);

    assert(gpu.force_mask_bit);

    /* A textured triangle with duplicate vertices has zero area: it must
     * not start a timed draw or touch the destination VRAM. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
    vram[44u * PSX_GPU_VRAM_WIDTH + 44u] = 0x4664u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x25000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 44u | (44u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 44u | (44u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 50u | (44u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(!gpu.gp0_textured_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 0u);
    }
    assert(psx_gpu_vram_read(&gpu, 44u, 44u, &pixel));
    assert(pixel == 0x4664u);

    /* Gouraud-textured triangles share the same zero-area rejection. */
    vram[52u * PSX_GPU_VRAM_WIDTH + 52u] = 0x5775u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x34ffffffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 52u | (52u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x00ffffffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 52u | (52u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x00ffffffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 58u | (52u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u)); /* Following state command. */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 10u, &serviced));
        assert(serviced == 10u);
        assert(!gpu.gp0_textured_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 0u);
        assert(gpu.force_mask_bit);
    }
    assert(psx_gpu_vram_read(&gpu, 52u, 52u, &pixel));
    assert(pixel == 0x5775u);

    /* A textured triangle can overwrite the VRAM texel it just sampled.
     * FIFO execution must keep the sampled cache snapshot until GP0(01h). */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x001fu; /* Red texture texel. */
    vram[11u * PSX_GPU_VRAM_WIDTH + 11u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x2400ff00u)); /* Modulate red by green. */
    assert(psx_gpu_gp0_enqueue(&gpu, 0u | (0u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 4u | (0u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0u | (4u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(gpu.gp0_textured_triangle_busy);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(vram[1u * PSX_GPU_VRAM_WIDTH + 1u] == 0u);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_data[8u][1] == 0x001fu);

    /* The next FIFO draw still samples the cached red texel, even though
     * the first triangle changed its backing VRAM word to transparent black. */
    assert(psx_gpu_gp0_enqueue(&gpu, 0x2400ff00u));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 14u | (10u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 10u | (14u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(gpu.gp0_textured_triangle_busy);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(vram[11u * PSX_GPU_VRAM_WIDTH + 11u] == 0u);
    assert(gpu.texture_cache_last_draw_misses == 0u);
    assert(gpu.texture_cache_last_draw_hits == 6u);

    /* A FIFO-ordered GP0(01h) exposes the updated VRAM texel: transparent
     * source pixels leave the destination untouched and reload as zero. */
    vram[21u * PSX_GPU_VRAM_WIDTH + 21u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x2400ff00u));
    assert(psx_gpu_gp0_enqueue(&gpu, 20u | (20u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 24u | (20u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 20u | (24u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 8u, &serviced));
        assert(serviced == 8u);
        assert(gpu.gp0_textured_triangle_busy);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(vram[21u * PSX_GPU_VRAM_WIDTH + 21u] == 0x5555u);
    assert(gpu.texture_cache_data[8u][1] == 0u);

    /* Gouraud textured GP0(34h): verify the eight-word interleaved
     * color/XY/UV layout is also deferred through the same GPU pipeline. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u)); /* Clear destination mask. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x7fffu;
    vram[20u * PSX_GPU_VRAM_WIDTH + 20u] = 0x5555u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x34ffffffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 20u | (20u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x00ffffffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 24u | (20u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u | 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x00ffffffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 20u | (24u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u)); /* Wait behind textured draw. */
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 10u, &serviced));
        assert(serviced == 9u);
        assert(gpu.gp0_textured_triangle_busy);
        assert(gpu.gp0_busy_cycles_x100 == 31100u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
        assert(!gpu.force_mask_bit);
        /* GPUSTAT must report that neither GP0 commands nor DMA blocks can
         * be accepted while the Gouraud-textured rasterizer is occupied. */
        assert(psx_gpu_read_status(&gpu, &status));
        assert((status & (1u << 26u)) == 0u);
        assert((status & (1u << 28u)) == 0u);
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
        assert(!gpu.force_mask_bit);
    }
    assert(psx_gpu_vram_read(&gpu, 20u, 20u, &pixel));
    assert(pixel == 0x5555u);
    assert(psx_gpu_advance_cycles_x100(&gpu, 31100u));
    assert(!gpu.gp0_textured_triangle_busy);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
        assert(gpu.force_mask_bit);
    }
    assert(psx_gpu_vram_read(&gpu, 20u, 20u, &pixel));
    assert(pixel == 0x7fffu);
    /* Gouraud-textured draws expose their own counters, independent of the
     * preceding raw-textured primitive and cumulative cache history. */
    assert(gpu.texture_cache_last_draw_misses == 1u);
    assert(gpu.texture_cache_last_draw_hits == 5u);

    /* Published v2 cold-cache timing matrix for flat textured triangles.
     * Same six-pixel/five-row geometry, with texture depth in UV1.TPage. */
    gpu.parameters[0] = 10u | (10u << 16u);
    gpu.parameters[2] = 14u | (10u << 16u);
    gpu.parameters[4] = 10u | (14u << 16u);
    gpu.parameters[3] = 1u | (1u << 8u); /* 4bpp */
    assert(psx_gpu_estimate_textured_triangle_cycles_x100(
               &gpu, false, false) == 21472u);
    gpu.parameters[3] = 0x00800000u | 1u | (1u << 8u); /* 8bpp */
    assert(psx_gpu_estimate_textured_triangle_cycles_x100(
               &gpu, false, false) == 45850u);
    gpu.parameters[3] = 0x01000000u | 1u | (1u << 8u); /* 15bpp */
    assert(psx_gpu_estimate_textured_triangle_cycles_x100(
               &gpu, false, false) == 17088u);
    assert(psx_gpu_estimate_textured_triangle_cycles_x100(
               &gpu, false, true) == 21828u);

    /* The CLUT cache survives drawing commands, but changing the CLUT
     * selection or issuing GP0(01h)/GP1(01h) reloads it from VRAM. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000000u)); /* 4bpp texture page. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0010u; /* U=1 selects texel index 1 */
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x001fu; /* CLUT A[1], X=5 */
    vram[5u * PSX_GPU_VRAM_WIDTH + 97u] = 0x03e0u; /* CLUT B[1], X=6 */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u)); /* Raw textured rectangle. */
    assert(psx_gpu_gp0_write(&gpu, 900u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 900u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.clut_cache_valid && gpu.clut_cache_entries == 16u);

    /* A write to the CLUT backing VRAM is not visible while the same
     * CLUT remains cached. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x7c00u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 901u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 901u, 200u, &pixel));
    assert(pixel == 0x001fu);

    /* Selecting a different CLUT reloads the one-entry CLUT cache. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 902u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u) | ((6u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 902u, 200u, &pixel));
    assert(pixel == 0x03e0u);

    /* GP0(01h) clears the CLUT cache in FIFO order. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 97u] = 0x7c00u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(!gpu.clut_cache_valid);
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 903u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u) | ((6u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 903u, 200u, &pixel));
    assert(pixel == 0x7c00u);

    /* GP1(01h) also invalidates the CLUT cache. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 97u] = 0x03e0u;
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(!gpu.clut_cache_valid);
    assert(psx_gpu_gp0_write(&gpu, 0xe1000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 904u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u) | ((6u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 904u, 200u, &pixel));
    assert(pixel == 0x03e0u);

    /* The 2 KiB texel cache keeps the four-word entry snapshot after VRAM
     * is modified. GP0(01h) invalidates it and the next sample reloads it. */
    assert(gpu.texture_cache_valid[4u]);
    assert(gpu.texture_cache_depth[4u] == 0u);
    assert(gpu.texture_cache_block[4u] == 0u);
    assert(gpu.texture_cache_data[4u][0] == 0x0010u);
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0020u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 905u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u) | ((6u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(gpu.texture_cache_data[4u][0] == 0x0010u);
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(!gpu.texture_cache_valid[4u]);
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 906u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u) | ((6u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(gpu.texture_cache_valid[4u]);
    assert(gpu.texture_cache_data[4u][0] == 0x0020u);

    /* Different 15-bit texture blocks can map to the same cache entry.
     * The block tag must force a miss and replace the old eight-byte entry. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000100u)); /* 15-bit texture page. */
    vram[0u] = 0x001fu;
    vram[32u] = 0x03e0u;
    {
        const uint64_t misses_before = gpu.texture_cache_misses;
        assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
        assert(psx_gpu_gp0_write(&gpu, 920u | (200u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, 0u));
        assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
        assert(gpu.texture_cache_valid[0u]);
        assert(gpu.texture_cache_depth[0u] == 2u);
        assert(gpu.texture_cache_block[0u] == 0u);
        assert(gpu.texture_cache_data[0u][0] == 0x001fu);
        assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
        assert(psx_gpu_gp0_write(&gpu, 921u | (200u << 16u)));
        assert(psx_gpu_gp0_write(&gpu, 32u));
        assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
        assert(gpu.texture_cache_block[0u] == 1u);
        assert(gpu.texture_cache_data[0u][0] == 0x03e0u);
        assert(gpu.texture_cache_misses == misses_before + 2u);
        assert(psx_gpu_vram_read(&gpu, 920u, 200u, &pixel));
        assert(pixel == 0x001fu);
        assert(psx_gpu_vram_read(&gpu, 921u, 200u, &pixel));
        assert(pixel == 0x03e0u);
    }

    /* 8bpp texture sampling uses byte lanes within the cached VRAM word.
     * U=1 selects the high byte (index 1), and the cache entry is tagged
     * with depth 1 rather than reusing the 4bpp interpretation. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000080u)); /* 8bpp texture page. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0100u; /* V=1, U=1: high byte of row 1 word 0. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x03e0u; /* CLUT X=5*16, entry 1. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 910u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        1u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 910u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_depth[8u] == 1u);
    assert(gpu.texture_cache_data[8u][0] == 0x0100u);

    /* Changing the 8bpp texture page must not reuse the previous page's
     * cached words, even when U/V map to the same cache entry. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000081u)); /* 8bpp page X=64. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 64u] = 0x0200u;
    vram[5u * PSX_GPU_VRAM_WIDTH + 82u] = 0x001fu; /* CLUT entry 2. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 911u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        1u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 911u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_page_x[8u] == 64u);
    assert(gpu.texture_cache_data[8u][0] == 0x0200u);

    /* A 4bpp page switch must replace the cached word at the same U/V. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000001u)); /* 4bpp page X=64. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 64u] = 0x0020u; /* U=1 -> CLUT index 2. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 82u] = 0x001fu;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 912u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        1u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 912u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_valid[4u]);
    assert(gpu.texture_cache_page_x[4u] == 64u);
    assert(gpu.texture_cache_data[4u][0] == 0x0020u);

    /* A 15bpp page switch must not reuse the previous page's direct texel. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000101u)); /* 15bpp page X=64. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 65u] = 0x7c00u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 913u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 913u, 200u, &pixel));
    assert(pixel == 0x7c00u);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_page_x[8u] == 64u);
    assert(gpu.texture_cache_data[8u][1] == 0x7c00u);

    /* 8bpp blocks U=0 and U=64 share cache entry zero but are distinct
     * blocks. Sampling the second must replace the first entry's tag/data. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000080u)); /* 8bpp, page X=0. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0001u; /* U=0 -> palette index 1. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 32u] = 0x0002u; /* U=64 -> index 2. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x001fu;
    vram[5u * PSX_GPU_VRAM_WIDTH + 82u] = 0x03e0u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 914u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        0u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 914u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_block[8u] == 0u);

    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 915u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        64u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 915u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_block[8u] == 1u);
    assert(gpu.texture_cache_data[8u][0] == 0x0002u);

    /* 4bpp U=0 and U=64 also alias cache entry four at V=1.
     * Their block tags must distinguish the packed-nibble source words. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000000u)); /* 4bpp, page X=0. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0001u; /* U=0 -> palette index 1. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 16u] = 0x0002u; /* U=64 -> index 2. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x001fu;
    vram[5u * PSX_GPU_VRAM_WIDTH + 82u] = 0x03e0u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 916u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        0u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 916u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_valid[4u]);
    assert(gpu.texture_cache_block[4u] == 0u);

    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 917u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        64u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 917u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_valid[4u]);
    assert(gpu.texture_cache_block[4u] == 1u);
    assert(gpu.texture_cache_data[4u][0] == 0x0002u);

    /* The texture-page Y origin is part of the cache key too. Switching
     * from page Y=0 to page Y=256 must reload the same U/V entry. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000000u)); /* 4bpp, page Y=0. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0001u;
    vram[257u * PSX_GPU_VRAM_WIDTH] = 0x0002u;
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x001fu;
    vram[5u * PSX_GPU_VRAM_WIDTH + 82u] = 0x03e0u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 918u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        0u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 918u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_page_y[4u] == 0u);

    assert(psx_gpu_gp0_write(&gpu, 0xe1000010u)); /* Same page X, Y=256. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 919u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        0u | (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 919u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_page_y[4u] == 256u);
    assert(gpu.texture_cache_data[4u][0] == 0x0002u);

    /* An 8bpp CLUT starting at VRAM X=1008 wraps its 256 entries at
     * the right edge. Index 16 must be fetched from X=0, not overread. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000080u)); /* 8bpp texture page. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0010u; /* U=0 -> palette index 16. */
    vram[5u * PSX_GPU_VRAM_WIDTH] = 0x03e0u; /* Wrapped CLUT entry 16. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 920u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        0u | (1u << 8u) | ((63u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 920u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.clut_cache_valid);
    assert(gpu.clut_cache_entries == 256u);
    assert(gpu.clut_cache[16u] == 0x03e0u);

    /* CPU-to-VRAM uploads update backing VRAM but do not silently
     * rewrite the resident hardware-like texel-cache snapshot. GP0(01h)
     * explicitly flushes it, after which the new texel becomes visible. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000000u)); /* 4bpp, page X/Y=0. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0001u;
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x001fu; /* CLUT index 1: red. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 82u] = 0x03e0u; /* index 2: green. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 83u] = 0x7c00u; /* index 3: blue. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 930u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 930u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_valid[4u]);
    assert(gpu.texture_cache_data[4u][0] == 0x0001u);

    /* GP0(A0h): upload index 2 over the cached source texel. */
    assert(psx_gpu_gp0_write(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_write(&gpu, 0u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x0002u));
    assert(vram[1u * PSX_GPU_VRAM_WIDTH] == 0x0002u);
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 931u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 931u, 200u, &pixel));
    assert(pixel == 0x001fu); /* Resident index 1 remains visible. */
    assert(gpu.texture_cache_data[4u][0] == 0x0001u);

    assert(psx_gpu_gp0_write(&gpu, 0x01000000u)); /* Explicit cache flush. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 932u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 932u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_data[4u][0] == 0x0002u);

    /* GP0(80h): a VRAM-to-VRAM copy has the same cache-snapshot rule. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 100u] = 0x0003u;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 100u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(vram[1u * PSX_GPU_VRAM_WIDTH] == 0x0003u);
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 933u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 933u, 200u, &pixel));
    assert(pixel == 0x03e0u); /* Cache still contains index 2. */
    assert(gpu.texture_cache_data[4u][0] == 0x0002u);

    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 934u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu,
        (1u << 8u) | ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 934u, 200u, &pixel));
    assert(pixel == 0x7c00u);
    assert(gpu.texture_cache_data[4u][0] == 0x0003u);

    /* GP0(02h) fill writes VRAM without mutating a resident texture
     * snapshot. A cache flush exposes the newly filled 15bpp texel. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000100u)); /* 15bpp, page origin 0,0. */
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x001fu; /* Initial red texel. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 940u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u)); /* U=0, V=1. */
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 940u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_data[8u][0] == 0x001fu);

    assert(psx_gpu_gp0_write(&gpu, 0x0200ff00u)); /* Fill green. */
    assert(psx_gpu_gp0_write(&gpu, 0u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(vram[1u * PSX_GPU_VRAM_WIDTH] == 0x03e0u);
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 941u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 941u, 200u, &pixel));
    assert(pixel == 0x001fu); /* Old cache snapshot remains resident. */
    assert(gpu.texture_cache_data[8u][0] == 0x001fu);

    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 942u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 942u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_data[8u][0] == 0x03e0u);

    /* A flat GP0(60h) rectangle also changes backing VRAM, while the
     * cached texel remains unchanged until GP0(01h) invalidates it. */
    assert(psx_gpu_gp0_write(&gpu, 0x600000ffu)); /* Red flat rectangle. */
    assert(psx_gpu_gp0_write(&gpu, 0u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(vram[1u * PSX_GPU_VRAM_WIDTH] == 0x001fu);
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 943u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 943u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_data[8u][0] == 0x03e0u);

    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 944u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 944u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_data[8u][0] == 0x001fu);



    /* Flat GP0(20h) triangles must use the shared mask-bit write path.
     * Their VRAM writes also leave an already resident texture snapshot
     * untouched until the explicit GP0(01h) cache invalidation. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u)); /* Flush texture cache. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u)); /* Clear mask controls. */
    assert(psx_gpu_gp0_write(&gpu, 0xe1000100u)); /* Direct 15bpp page. */
    vram[1u * PSX_GPU_VRAM_WIDTH + 1u] = 0x001fu; /* Red source texel. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 950u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 950u, 200u, &pixel));
    assert(pixel == 0x001fu);
    assert(gpu.texture_cache_valid[8u]);

    assert(psx_gpu_gp0_write(&gpu, 0xe6000001u)); /* Force destination mask. */
    assert(psx_gpu_gp0_write(&gpu, 0x2000ff00u)); /* Green flat triangle. */
    assert(psx_gpu_gp0_write(&gpu, 0u | (0u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 4u | (0u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0u | (4u << 16u)));
    assert(vram[1u * PSX_GPU_VRAM_WIDTH + 1u] == 0x83e0u);
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u)); /* Clear forced mask for sampling. */
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 951u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 951u, 200u, &pixel));
    assert(pixel == 0x001fu); /* The resident texture snapshot is still red. */
    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 952u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 952u, 200u, &pixel));
    assert(pixel == 0x83e0u); /* Forced mask bit is stored with the texel. */

    /* With check-mask enabled, a flat triangle must preserve a marked
     * destination instead of overwriting its RGB or mask bit. */
    assert(psx_gpu_gp0_write(&gpu, 0xe6000002u));
    assert(psx_gpu_gp0_write(&gpu, 0x200000ffu)); /* Red flat triangle. */
    assert(psx_gpu_gp0_write(&gpu, 0u));
    assert(psx_gpu_gp0_write(&gpu, 4u));
    assert(psx_gpu_gp0_write(&gpu, 4u << 16u));
    assert(vram[1u * PSX_GPU_VRAM_WIDTH + 1u] == 0x83e0u);
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));

    /* FIFO must not let a following primitive's CLUT selection leak
     * into a textured triangle that is still executing. The second triangle
     * waits behind the first, then switches from CLUT A (red) to CLUT B
     * (green) only after the first raster operation completes. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x0010u; /* U=1 -> 4bpp index 1. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 81u] = 0x001fu; /* CLUT A[1]: red. */
    vram[5u * PSX_GPU_VRAM_WIDTH + 97u] = 0x03e0u; /* CLUT B[1]: green. */
    assert(psx_gpu_gp0_enqueue(&gpu, 0x25000000u)); /* Raw textured triangle. */
    assert(psx_gpu_gp0_enqueue(&gpu, 100u | (100u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u) |
                               ((5u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 104u | (100u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 100u | (104u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(gpu.gp0_textured_triangle_busy);
    }

    /* Queue the next triangle with another CLUT while the first is busy.
     * Service must leave every word pending until the current draw finishes. */
    assert(psx_gpu_gp0_enqueue(&gpu, 0x25000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 110u | (100u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u) |
                               ((6u | (5u << 6u)) << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 114u | (100u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 110u | (104u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 8u)));
    {
        size_t serviced = 99u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 0u);
        assert(psx_gpu_gp0_pending(&gpu) == 7u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(gpu.clut_cache_valid);
    assert(gpu.clut_cache_index == (5u | (5u << 6u)));
    assert(psx_gpu_vram_read(&gpu, 101u, 101u, &pixel));
    assert(pixel == 0x001fu);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 7u, &serviced));
        assert(serviced == 7u);
        assert(gpu.gp0_textured_triangle_busy);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_textured_triangle_busy);
    assert(gpu.clut_cache_index == (6u | (5u << 6u)));
    assert(psx_gpu_vram_read(&gpu, 111u, 101u, &pixel));
    assert(pixel == 0x03e0u);
    assert(psx_gpu_gp0_pending(&gpu) == 0u);

    /* A CPU-to-VRAM image upload queued behind a busy primitive must not
     * consume its payload early or overwrite VRAM before the draw completes. */
    vram[300u * PSX_GPU_VRAM_WIDTH + 300u] = 0x001fu;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 200u | (200u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 204u | (200u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 200u | (204u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
    }
    assert(psx_gpu_gp0_enqueue(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 300u | (300u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 2u | (1u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0x1234abcdu));
    {
        size_t serviced = 99u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 0u);
        assert(psx_gpu_gp0_pending(&gpu) == 4u);
        assert(vram[300u * PSX_GPU_VRAM_WIDTH + 300u] == 0x001fu);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_triangle_busy);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
    }
    assert(vram[300u * PSX_GPU_VRAM_WIDTH + 300u] == 0xabcdu);
    assert(vram[300u * PSX_GPU_VRAM_WIDTH + 301u] == 0x1234u);
    assert(gpu.transfer_mode == PSX_GPU_TRANSFER_IDLE);
    assert(psx_gpu_gp0_pending(&gpu) == 0u);

    /* A VRAM-to-VRAM copy queued behind a draw is itself deferred. A later
     * cache-flush command must remain queued until the copy has completed. */
    vram[310u * PSX_GPU_VRAM_WIDTH + 310u] = 0x7c00u;
    vram[320u * PSX_GPU_VRAM_WIDTH + 320u] = 0x001fu;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 210u | (210u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 214u | (210u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 210u | (214u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
    }
    assert(psx_gpu_gp0_enqueue(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_enqueue(&gpu, 310u | (310u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 320u | (320u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 1u | (1u << 16u)));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 0u);
        assert(psx_gpu_gp0_pending(&gpu) == 4u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_triangle_busy);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_copy_busy);
    }
    assert(vram[320u * PSX_GPU_VRAM_WIDTH + 320u] == 0x001fu);
    assert(psx_gpu_gp0_enqueue(&gpu, 0x01000000u));
    {
        size_t serviced = 99u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 0u);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
    }
    assert(psx_gpu_advance_cycles_x100(&gpu, gpu.gp0_busy_cycles_x100));
    assert(!gpu.gp0_copy_busy);
    assert(vram[320u * PSX_GPU_VRAM_WIDTH + 320u] == 0x7c00u);
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 1u, &serviced));
        assert(serviced == 1u);
    }
    assert(psx_gpu_gp0_pending(&gpu) == 0u);

    /* Image uploads wrap at both VRAM edges: pixels advance across X=1023
     * to X=0, then continue on the next row across Y=511 to Y=0. */
    assert(psx_gpu_gp0_write(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (511u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (2u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x22221111u));
    assert(psx_gpu_gp0_write(&gpu, 0x44443333u));
    assert(vram[511u * PSX_GPU_VRAM_WIDTH + 1023u] == 0x1111u);
    assert(vram[511u * PSX_GPU_VRAM_WIDTH] == 0x2222u);
    assert(vram[0u * PSX_GPU_VRAM_WIDTH + 1023u] == 0x3333u);
    assert(vram[0u] == 0x4444u);
    assert(gpu.transfer_mode == PSX_GPU_TRANSFER_IDLE);

    /* A horizontally overlapping VRAM copy must snapshot its source row
     * before writing, rather than smearing the first pixel across the row. */
    vram[50u * PSX_GPU_VRAM_WIDTH + 40u] = 0x1001u;
    vram[50u * PSX_GPU_VRAM_WIDTH + 41u] = 0x1002u;
    vram[50u * PSX_GPU_VRAM_WIDTH + 42u] = 0x1003u;
    vram[50u * PSX_GPU_VRAM_WIDTH + 43u] = 0x1004u;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 40u | (50u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 41u | (50u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 4u | (1u << 16u)));
    assert(vram[50u * PSX_GPU_VRAM_WIDTH + 41u] == 0x1001u);
    assert(vram[50u * PSX_GPU_VRAM_WIDTH + 42u] == 0x1002u);
    assert(vram[50u * PSX_GPU_VRAM_WIDTH + 43u] == 0x1003u);
    assert(vram[50u * PSX_GPU_VRAM_WIDTH + 44u] == 0x1004u);

    /* A downward overlapping copy must process rows bottom-up so that
     * earlier destination writes cannot corrupt later source rows. */
    for (unsigned row = 0u; row < 3u; ++row) {
        vram[(60u + row) * PSX_GPU_VRAM_WIDTH + 60u] =
            (uint16_t)(0x2000u + row);
        vram[(60u + row) * PSX_GPU_VRAM_WIDTH + 61u] =
            (uint16_t)(0x2100u + row);
    }
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 60u | (60u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 60u | (61u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (3u << 16u)));
    for (unsigned row = 0u; row < 3u; ++row) {
        assert(vram[(61u + row) * PSX_GPU_VRAM_WIDTH + 60u] ==
               (uint16_t)(0x2000u + row));
        assert(vram[(61u + row) * PSX_GPU_VRAM_WIDTH + 61u] ==
               (uint16_t)(0x2100u + row));
    }

    /* Copying a rectangle that crosses the bottom and right edges must
     * wrap both source coordinates without reading outside VRAM. */
    vram[511u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x3101u;
    vram[511u * PSX_GPU_VRAM_WIDTH] = 0x3102u;
    vram[1023u] = 0x3103u;
    vram[0u] = 0x3104u;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (511u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 700u | (400u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (2u << 16u)));
    assert(vram[400u * PSX_GPU_VRAM_WIDTH + 700u] == 0x3101u);
    assert(vram[400u * PSX_GPU_VRAM_WIDTH + 701u] == 0x3102u);
    assert(vram[401u * PSX_GPU_VRAM_WIDTH + 700u] == 0x3103u);
    assert(vram[401u * PSX_GPU_VRAM_WIDTH + 701u] == 0x3104u);

    /* Mask-bit controls apply to CPU uploads even when the transfer wraps
     * from the final VRAM column to column zero. */
    vram[70u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x8123u;
    vram[70u * PSX_GPU_VRAM_WIDTH] = 0x0456u;
    assert(psx_gpu_gp0_write(&gpu, 0xe6000003u));
    assert(psx_gpu_gp0_write(&gpu, 0xa0000000u));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (70u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 2u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0x22221111u));
    assert(vram[70u * PSX_GPU_VRAM_WIDTH + 1023u] == 0x8123u);
    assert(vram[70u * PSX_GPU_VRAM_WIDTH] == 0xa222u);
    assert(gpu.transfer_mode == PSX_GPU_TRANSFER_IDLE);
    assert(psx_gpu_gp0_write(&gpu, 0xe6000000u));

    /* Horizontal overlap across X=1023 must preserve the wrapped source
     * pixel at X=0 before the destination overwrites it. */
    vram[80u * PSX_GPU_VRAM_WIDTH + 1022u] = 0x4101u;
    vram[80u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x4102u;
    vram[80u * PSX_GPU_VRAM_WIDTH] = 0x4103u;
    vram[80u * PSX_GPU_VRAM_WIDTH + 1u] = 0x4104u;
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 1022u | (80u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (80u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 4u | (1u << 16u)));
    assert(vram[80u * PSX_GPU_VRAM_WIDTH + 1023u] == 0x4101u);
    assert(vram[80u * PSX_GPU_VRAM_WIDTH] == 0x4102u);
    assert(vram[80u * PSX_GPU_VRAM_WIDTH + 1u] == 0x4103u);
    assert(vram[80u * PSX_GPU_VRAM_WIDTH + 2u] == 0x4104u);

    /* Vertical overlap across Y=511 must traverse the wrapped rows in
     * reverse order, preserving the original pixels from rows 0 and 1. */
    for (unsigned row = 0u; row < 4u; ++row) {
        const unsigned y = (510u + row) % PSX_GPU_VRAM_HEIGHT;
        vram[y * PSX_GPU_VRAM_WIDTH + 90u] =
            (uint16_t)(0x4200u + row);
    }
    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 90u | (510u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 90u | (511u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (4u << 16u)));
    for (unsigned row = 0u; row < 4u; ++row) {
        const unsigned y = (511u + row) % PSX_GPU_VRAM_HEIGHT;
        assert(vram[y * PSX_GPU_VRAM_WIDTH + 90u] ==
               (uint16_t)(0x4200u + row));
    }

    /* A wrapped VRAM copy updates backing memory but preserves the
     * resident texture snapshot until the explicit GP0(01h) cache flush. */
    assert(psx_gpu_gp1_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0xe1000100u)); /* 15bpp, page origin 0,0. */
    vram[511u * PSX_GPU_VRAM_WIDTH + 1023u] = 0x001fu;
    vram[1u * PSX_GPU_VRAM_WIDTH] = 0x03e0u;
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 940u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u)); /* U=0, V=1. */
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 940u, 200u, &pixel));
    assert(pixel == 0x03e0u);
    assert(gpu.texture_cache_valid[8u]);
    assert(gpu.texture_cache_data[8u][0] == 0x03e0u);

    assert(psx_gpu_gp0_write(&gpu, 0x80000000u));
    assert(psx_gpu_gp0_write(&gpu, 1023u | (511u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 0u | (1u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(vram[1u * PSX_GPU_VRAM_WIDTH] == 0x001fu);
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 941u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 941u, 200u, &pixel));
    assert(pixel == 0x03e0u); /* Old cached texel remains visible. */
    assert(gpu.texture_cache_data[8u][0] == 0x03e0u);

    assert(psx_gpu_gp0_write(&gpu, 0x01000000u));
    assert(psx_gpu_gp0_write(&gpu, 0x65000000u));
    assert(psx_gpu_gp0_write(&gpu, 942u | (200u << 16u)));
    assert(psx_gpu_gp0_write(&gpu, 1u << 8u));
    assert(psx_gpu_gp0_write(&gpu, 1u | (1u << 16u)));
    assert(psx_gpu_vram_read(&gpu, 942u, 200u, &pixel));
    assert(pixel == 0x001fu); /* Flush exposes the wrapped copy's new texel. */
    assert(gpu.texture_cache_data[8u][0] == 0x001fu);

    assert(gpu.texture_cache_hits > 0u);
    assert(gpu.texture_cache_misses > 0u);

    /* GP1(00h) reset must discard both an in-flight primitive and commands
     * still waiting behind it in the GP0 staging FIFO. */
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    vram[120u * PSX_GPU_VRAM_WIDTH + 120u] = 0x5aa5u;
    assert(psx_gpu_gp0_enqueue(&gpu, 0x200000ffu));
    assert(psx_gpu_gp0_enqueue(&gpu, 120u | (120u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 124u | (120u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 120u | (124u << 16u)));
    assert(psx_gpu_gp0_enqueue(&gpu, 0xe6000001u));
    {
        size_t serviced = 0u;
        assert(psx_gpu_gp0_service(&gpu, 4u, &serviced));
        assert(serviced == 4u);
        assert(gpu.gp0_triangle_busy);
        assert(psx_gpu_gp0_pending(&gpu) == 1u);
    }
    assert(psx_gpu_gp1_write(&gpu, 0x00000000u));
    assert(!gpu.gp0_triangle_busy);
    assert(!gpu.gp0_gouraud_triangle_busy);
    assert(!gpu.gp0_textured_triangle_busy);
    assert(gpu.gp0_busy_cycles_x100 == 0u);
    assert(psx_gpu_gp0_pending(&gpu) == 0u);
    assert(psx_gpu_read_status(&gpu, &status));
    assert((status & (1u << 26u)) != 0u);
    assert((status & (1u << 28u)) != 0u);
    assert(psx_gpu_advance_cycles_x100(&gpu, UINT64_MAX));
    assert(vram[120u * PSX_GPU_VRAM_WIDTH + 120u] == 0x5aa5u);

    puts("GPU tests passed");
    return 0;
}

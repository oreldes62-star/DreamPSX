#ifndef DREAMPSX_GPU_H
#define DREAMPSX_GPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PSX_GPU_VRAM_WIDTH  1024u
#define PSX_GPU_VRAM_HEIGHT 512u
#define PSX_GPU_GP0_FIFO_CAPACITY 16u

typedef struct {
    unsigned width;
    unsigned height;
    bool pal;
    bool color_24bit;
    bool interlaced;
    bool reverse;
    unsigned range_width;
    unsigned range_height;
    bool range_valid;
    bool field_odd;
    bool field_valid;
} PsxGpuDisplayModeInfo;

typedef struct {
    unsigned scanline;
    unsigned lines_per_field;
    uint64_t frame_counter;
    bool pal;
    bool interlaced;
    bool field_odd;
    bool vblank;
    bool hblank_pulse;
    bool field_started;
    bool frame_started;
    bool vblank_started;
    bool vblank_ended;
} PsxGpuVideoState;

typedef struct {
    unsigned start_x;
    unsigned start_y;
    unsigned horizontal_start;
    unsigned horizontal_end;
    unsigned vertical_start;
    unsigned vertical_end;
    unsigned mode;
    bool disabled;
    bool field_odd;
    unsigned video_scanline;
    uint64_t video_frame_counter;
    bool video_vblank;
} PsxGpuDisplay;

typedef enum {
    PSX_GPU_TRANSFER_IDLE = 0,
    PSX_GPU_TRANSFER_CPU_TO_VRAM,
    PSX_GPU_TRANSFER_VRAM_TO_CPU
} PsxGpuTransferMode;

/* VRAM storage is supplied by the owner (1 MiB) to avoid a large machine
 * object or stack allocation on embedded targets.
 */
typedef struct {
    uint16_t *vram;
    size_t vram_pixels;
    uint32_t gp0_fifo[PSX_GPU_GP0_FIFO_CAPACITY];
    unsigned gp0_fifo_read;
    unsigned gp0_fifo_write;
    unsigned gp0_fifo_count;
    bool gp0_servicing_fifo;
    bool gp0_fill_busy;
    bool gp0_copy_busy;
    bool gp0_rectangle_busy;
    bool gp0_triangle_busy;
    bool gp0_gouraud_triangle_busy;
    bool gp0_textured_triangle_busy;
    uint64_t gp0_busy_cycles_x100;
    uint32_t gp0_fill_command;
    uint32_t gp0_fill_xy;
    uint32_t gp0_fill_wh;
    uint32_t gp0_copy_source;
    uint32_t gp0_copy_destination;
    uint32_t gp0_copy_size;
    uint32_t gp0_rectangle_command;
    uint32_t gp0_rectangle_xy;
    unsigned gp0_rectangle_width;
    unsigned gp0_rectangle_height;
    uint32_t gp0_triangle_command;
    uint32_t gp0_triangle_xy[3];
    uint32_t gp0_gouraud_triangle_command;
    uint32_t gp0_gouraud_triangle_parameters[5];
    uint32_t gp0_textured_triangle_command;
    uint32_t gp0_textured_triangle_parameters[8];
    uint16_t clut_cache[256];
    unsigned clut_cache_index;
    unsigned clut_cache_entries;
    bool clut_cache_valid;
    /* 2 KiB texture cache: 256 independently tagged 8-byte entries. */
    uint16_t texture_cache_data[256][4];
    uint16_t texture_cache_block[256];
    uint16_t texture_cache_page_x[256];
    uint16_t texture_cache_page_y[256];
    uint8_t texture_cache_depth[256];
    bool texture_cache_valid[256];
    uint64_t texture_cache_hits;
    uint64_t texture_cache_misses;
    /* Lookup outcomes for the most recently completed textured triangle. */
    uint64_t texture_cache_last_draw_hits;
    uint64_t texture_cache_last_draw_misses;
    uint32_t status;
    unsigned dma_direction;
    uint32_t command;
    uint32_t parameters[12];
    unsigned draw_area_left;
    unsigned draw_area_top;
    unsigned draw_area_right;
    unsigned draw_area_bottom;
    int draw_offset_x;
    int draw_offset_y;
    unsigned draw_mode;
    bool force_mask_bit;
    bool check_mask_bit;
    unsigned texture_window_mask_x;
    unsigned texture_window_mask_y;
    unsigned texture_window_offset_x;
    unsigned texture_window_offset_y;
    unsigned parameter_count;
    unsigned parameter_expected;
    bool polyline_active;
    bool polyline_has_vertex;
    bool polyline_gouraud;
    bool polyline_expect_color;
    uint32_t polyline_last_color;
    uint32_t polyline_pending_color;
    uint32_t polyline_last_xy;
    unsigned polyline_vertex_count;
    PsxGpuTransferMode transfer_mode;
    unsigned transfer_x;
    unsigned transfer_y;
    unsigned transfer_width;
    unsigned transfer_height;
    size_t transfer_pixel_index;
    unsigned transfer_column, transfer_row;    /* position courante dans l'image (evite deux divisions par pixel) */
    size_t transfer_pixel_count;
    bool transfer_changed;                     /* l'image recue differe de ce qui etait deja dans la VRAM */
    PsxGpuDisplay display;
    uint32_t display_mode_generation;
    bool initialized;
    struct PsxGpuHw *hw;   /* rendu materiel (NULL = rasterisation logicielle) */
} PsxGpu;

bool psx_gpu_init(PsxGpu *gpu, uint16_t *vram, size_t vram_pixels);
void psx_gpu_reset(PsxGpu *gpu);
bool psx_gpu_gp0_write(PsxGpu *gpu, uint32_t value);
/* Bounded GP0 staging queue. Service consumes at most max_words in FIFO order.
 * The legacy immediate write API remains available during integration.
 */
/* Mode allege : execute tout de suite des mots GP0 consecutifs (la file d'attente est d'abord videe). */
/* Vrai si rien n'est en cours et que le tampon d'image vise est connu : les polygones peuvent alors aller droit a psx_gpu_hw_poly, et tant qu'il n'y a que
 * des polygones cela reste vrai. */
bool psx_gpu_gp0_polys_only(const PsxGpu *gpu);
extern const uint8_t psx_gpu_poly_words[8];      /* nombre de mots, selon les bits 26 a 28 de la commande */
bool psx_gpu_gp0_direct(PsxGpu *gpu, const uint32_t *words, uint32_t count);
bool psx_gpu_gp0_enqueue(PsxGpu *gpu, uint32_t value);
bool psx_gpu_gp0_service(PsxGpu *gpu, size_t max_words, size_t *serviced);
size_t psx_gpu_gp0_pending(const PsxGpu *gpu);
/* Advance a deferred GP0 operation in hundredths of PS1 master-clock cycles. */
bool psx_gpu_advance_cycles_x100(PsxGpu *gpu, uint64_t elapsed_cycles_x100);
/* Estimated GP0(02h) fill execution cost in hundredths of PS1 master-clock cycles. */
uint64_t psx_gpu_estimate_fill_cycles_x100(unsigned x, unsigned y,
                                           unsigned encoded_width,
                                           unsigned height);
/* Estimated GP0(80h) VRAM-copy cost in hundredths of master-clock cycles. */
uint64_t psx_gpu_estimate_vram_copy_cycles_x100(unsigned encoded_width,
                                                unsigned encoded_height);
/* Estimated flat GP0 rectangle cost, clipped using the GPU draw area. */
uint64_t psx_gpu_estimate_flat_rectangle_cycles_x100(
    const PsxGpu *gpu, uint32_t xy, unsigned width, unsigned height);
/* Estimated flat triangle cost using the rasterizer's exact pixel coverage. */
uint64_t psx_gpu_estimate_flat_triangle_cycles_x100(const PsxGpu *gpu);
/* Estimated Gouraud GP0(30h) triangle cost using exact pixel coverage. */
uint64_t psx_gpu_estimate_gouraud_triangle_cycles_x100(const PsxGpu *gpu);
/* Provisional raster-work estimate for textured triangle families. */
uint64_t psx_gpu_estimate_textured_triangle_cycles_x100(const PsxGpu *gpu,
                                                         bool gouraud,
                                                         bool semi_transparent);
bool psx_gpu_gp1_write(PsxGpu *gpu, uint32_t value);
bool psx_gpu_read_data(PsxGpu *gpu, uint32_t *value);
bool psx_gpu_read_status(const PsxGpu *gpu, uint32_t *value);
/* GPU IRQ1 output, asserted by GP0(1Fh) until GP1(02h) acknowledges it. */
bool psx_gpu_irq_output(const PsxGpu *gpu);
bool psx_gpu_get_display(const PsxGpu *gpu, PsxGpuDisplay *display);
bool psx_gpu_get_display_mode_info(const PsxGpu *gpu,
                                  PsxGpuDisplayModeInfo *info);
/* Set the externally clocked odd/even field for 480-line interlace.
 * Returns false unless 480-line interlace is selected.
 */
bool psx_gpu_set_display_field(PsxGpu *gpu, bool odd_field);
/* Advance the raster by one scanline and report one abstract HBlank pulse.
 * This pulse is line-based; horizontal phase and exact dot timing are not
 * modeled yet. Interlaced 480-line output alternates
 * integer field lengths (262/263 NTSC, 312/313 PAL); half-line phase is
 * intentionally outside this first scheduler API.
 */
bool psx_gpu_video_advance_scanline(PsxGpu *gpu,
                                    PsxGpuVideoState *state);
bool psx_gpu_vram_read(const PsxGpu *gpu, unsigned x, unsigned y,
                       uint16_t *value);
/* Convert a rectangular RGB555 VRAM region to packed RGB565 output.
 * dst_stride is measured in uint16_t pixels and may exceed width.
 */
bool psx_gpu_copy_rgb565(const PsxGpu *gpu, unsigned x, unsigned y,
                         unsigned width, unsigned height,
                         uint16_t *dst, size_t dst_stride);
/* Read the configured display origin into RGB565 output. Supports PS1
 * 15-bit pixels and byte-packed 24-bit pixels; width/height and destination
 * stride are supplied by the frontend.
 */
bool psx_gpu_scanout_rgb565(const PsxGpu *gpu, unsigned width,
                            unsigned height, uint16_t *dst,
                            size_t dst_stride);

#endif

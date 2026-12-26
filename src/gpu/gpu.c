#include "dreampsx/gpu.h"
#include "dreampsx/gpu_hw.h"

#include <string.h>

#define GPU_STATUS_RESET 0x14802000u

static uint16_t rgb24_to_rgb15(uint32_t color)
{
    return (uint16_t)(((color & 0x000000f8u) >> 3u) |
                      ((color & 0x0000f800u) >> 6u) |
                      ((color & 0x00f80000u) >> 9u));
}

static int gpu_dither_offset(unsigned x, unsigned y)
{
    static const int8_t matrix[16] = {
        -4,  0, -3,  1,
         2, -2,  3, -1,
        -3,  1, -4,  0,
         3, -1,  2, -2
    };
    return matrix[((y & 3u) << 2u) | (x & 3u)];
}

static unsigned quantize_dithered_channel(unsigned channel, int offset)
{
    int adjusted = (int)channel + offset;
    if (adjusted < 0) adjusted = 0;
    if (adjusted > 255) adjusted = 255;
    return (unsigned)adjusted >> 3u;
}

static uint16_t rgb24_to_rgb15_dithered(uint32_t color, unsigned x,
                                        unsigned y, bool enabled)
{
    if (!enabled)
        return rgb24_to_rgb15(color);
    const int offset = gpu_dither_offset(x, y);
    const unsigned red = quantize_dithered_channel(color & 0xffu, offset);
    const unsigned green = quantize_dithered_channel(
        (color >> 8u) & 0xffu, offset);
    const unsigned blue = quantize_dithered_channel(
        (color >> 16u) & 0xffu, offset);
    return (uint16_t)(red | (green << 5u) | (blue << 10u));
}

static unsigned modulate_texture_channel(unsigned texel_channel,
                                         unsigned modulation,
                                         int dither_offset)
{
    unsigned value = (texel_channel * modulation) >> 4u;
    if (value > 255u) value = 255u;
    return quantize_dithered_channel(value, dither_offset);
}

static unsigned transfer_extent(uint32_t encoded, unsigned mask,
                                unsigned maximum)
{
    const unsigned extent = (unsigned)(encoded & mask);
    return extent == 0u ? maximum : extent;
}

static uint16_t blend_semitransparent(uint16_t background,
                                         uint16_t foreground,
                                         unsigned mode);

static void write_draw_pixel_mode(PsxGpu *gpu, unsigned x, unsigned y,
                                  uint16_t color, bool semi_transparent,
                                  unsigned blend_mode)
{
    const size_t destination = (size_t)y * PSX_GPU_VRAM_WIDTH + x;
    const uint16_t background = gpu->vram[destination];
    if (gpu->check_mask_bit && (background & 0x8000u) != 0u)
        return;

    /* The written mask bit comes from the source texel's STP bit unless
     * GP0(E6h).0 explicitly forces it. Blending changes RGB, not this flag. */
    const uint16_t mask_bit = gpu->force_mask_bit ? 0x8000u :
                              (uint16_t)(color & 0x8000u);
    if (semi_transparent)
        color = blend_semitransparent(background, color, blend_mode);
    color = (uint16_t)((color & 0x7fffu) | mask_bit);
    gpu->vram[destination] = color;
}

static void write_draw_pixel(PsxGpu *gpu, unsigned x, unsigned y,
                             uint16_t color, bool semi_transparent)
{
    write_draw_pixel_mode(gpu, x, y, color, semi_transparent,
                          (gpu->draw_mode >> 5u) & 3u);
}

uint64_t psx_gpu_estimate_fill_cycles_x100(unsigned x, unsigned y,
                                                   unsigned encoded_width,
                                                   unsigned height)
{
    unsigned width;
    unsigned rows;
    unsigned pixels;

    x = (x & 0x3ffu) & ~15u;
    y &= 0x1ffu;
    width = ((encoded_width & 0x3ffu) + 15u) & ~15u;
    height &= 0x1ffu;

    if (width == 0u || height == 0u || x >= PSX_GPU_VRAM_WIDTH ||
        y >= PSX_GPU_VRAM_HEIGHT)
        return 0u;

    /* GP0(02h) clips at the VRAM right and bottom edges. Count the pixels
     * that this implementation will actually touch, not the unclipped box. */
    if (width > PSX_GPU_VRAM_WIDTH - x)
        width = PSX_GPU_VRAM_WIDTH - x;
    rows = height;
    if (rows > PSX_GPU_VRAM_HEIGHT - y)
        rows = PSX_GPU_VRAM_HEIGHT - y;
    pixels = width * rows;

    /* SCPH-5501 v2 reference: 10 cycles setup, 5 per row and
     * 0.08 per pixel. Keep hundredths to avoid rounding each pixel. */
    return 1000u + (uint64_t)rows * 500u + (uint64_t)pixels * 8u;
}

uint64_t psx_gpu_estimate_vram_copy_cycles_x100(unsigned encoded_width,
                                                        unsigned encoded_height)
{
    const unsigned width = (encoded_width & 0x3ffu) != 0u ?
        (encoded_width & 0x3ffu) : PSX_GPU_VRAM_WIDTH;
    const unsigned height = (encoded_height & 0x1ffu) != 0u ?
        (encoded_height & 0x1ffu) : PSX_GPU_VRAM_HEIGHT;
    const uint64_t pixels = (uint64_t)width * height;

    /* GP0(80h) wraps in both VRAM dimensions. SCPH-5501 v2 reference:
     * 50 cycles setup, 21 per row and 1.26 per pixel. */
    return 5000u + (uint64_t)height * 2100u + pixels * 126u;
}

static void execute_fill_rectangle(PsxGpu *gpu, uint32_t command,
                                    uint32_t xy, uint32_t wh)
{
    const unsigned x = (xy & 0x3ffu) & ~15u;
    const unsigned y = (xy >> 16u) & 0x1ffu;
    const unsigned width = ((wh & 0x3ffu) + 15u) & ~15u;
    const unsigned height = (wh >> 16u) & 0x1ffu;
    const uint16_t color = rgb24_to_rgb15(command);
    if (gpu->hw && psx_gpu_hw_fill(gpu, command, xy, wh, color)) return;

    /* x et width sont multiples de 16 : premiere ligne ecrite pixel par pixel, les suivantes copiees */
    const unsigned columns = width > PSX_GPU_VRAM_WIDTH - x ? PSX_GPU_VRAM_WIDTH - x : width;
    const uint16_t *const first = &gpu->vram[y * PSX_GPU_VRAM_WIDTH + x];
    for (unsigned column = 0; height != 0u && column < columns; ++column)
        gpu->vram[y * PSX_GPU_VRAM_WIDTH + x + column] = color;
    for (unsigned row = 1u; row < height && y + row < PSX_GPU_VRAM_HEIGHT; ++row)
        memcpy(&gpu->vram[(y + row) * PSX_GPU_VRAM_WIDTH + x], first, columns * sizeof *first);
}


static int sign_extend_11(uint32_t value)
{
    const unsigned bits = value & 0x7ffu;
    return (bits & 0x400u) != 0u ? (int)bits - 0x800 : (int)bits;
}

uint64_t psx_gpu_estimate_flat_rectangle_cycles_x100(
    const PsxGpu *gpu, uint32_t xy, unsigned width, unsigned height)
{
    int x, y;
    int64_t right, bottom;
    int start_x, start_y, end_x, end_y;
    uint64_t rows, pixels;

    if (!gpu || !gpu->initialized || width == 0u || height == 0u)
        return 0u;

    x = (int)(xy & 0x7ffu);
    y = (int)((xy >> 16u) & 0x7ffu);
    if ((x & 0x400) != 0) x -= 0x800;
    if ((y & 0x400) != 0) y -= 0x800;
    x += gpu->draw_offset_x;
    y += gpu->draw_offset_y;
    right = (int64_t)x + (int64_t)width - 1;
    bottom = (int64_t)y + (int64_t)height - 1;

    start_x = x < (int)gpu->draw_area_left ?
              (int)gpu->draw_area_left : x;
    start_y = y < (int)gpu->draw_area_top ?
              (int)gpu->draw_area_top : y;
    end_x = right > (int64_t)gpu->draw_area_right ?
            (int)gpu->draw_area_right : (int)right;
    end_y = bottom > (int64_t)gpu->draw_area_bottom ?
            (int)gpu->draw_area_bottom : (int)bottom;
    if (start_x < 0) start_x = 0;
    if (start_y < 0) start_y = 0;
    if (end_x >= (int)PSX_GPU_VRAM_WIDTH)
        end_x = (int)PSX_GPU_VRAM_WIDTH - 1;
    if (end_y >= (int)PSX_GPU_VRAM_HEIGHT)
        end_y = (int)PSX_GPU_VRAM_HEIGHT - 1;
    if (end_x < start_x || end_y < start_y)
        return 0u;

    rows = (uint64_t)(end_y - start_y + 1);
    pixels = rows * (uint64_t)(end_x - start_x + 1);
    /* SCPH-5501 v2 baseline: 50 setup + 2/row + 0.53/pixel. */
    return 5000u + rows * 200u + pixels * 53u;
}

static void execute_rectangle(PsxGpu *gpu, unsigned width,
                              unsigned height)
{
    if (gpu->hw && psx_gpu_hw_capture(gpu)) { psx_gpu_hw_rect(gpu, width, height); return; }
    const uint32_t xy = gpu->parameters[0];
    const int x = sign_extend_11(xy) + gpu->draw_offset_x;
    const int y = sign_extend_11(xy >> 16u) + gpu->draw_offset_y;
    const int64_t right = (int64_t)x + (int64_t)width - 1;
    const int64_t bottom = (int64_t)y + (int64_t)height - 1;
    const int start_x = x < (int)gpu->draw_area_left ?
                        (int)gpu->draw_area_left : x;
    const int start_y = y < (int)gpu->draw_area_top ?
                        (int)gpu->draw_area_top : y;
    const int end_x = right > (int64_t)gpu->draw_area_right ?
                      (int)gpu->draw_area_right : (int)right;
    const int end_y = bottom > (int64_t)gpu->draw_area_bottom ?
                      (int)gpu->draw_area_bottom : (int)bottom;
    const uint16_t color = rgb24_to_rgb15(gpu->command);

    if (width == 0u || height == 0u || end_x < start_x || end_y < start_y)
        return;

    for (int py = start_y; py <= end_y; ++py) {
        for (int px = start_x; px <= end_x; ++px) {
            write_draw_pixel(gpu, (unsigned)px, (unsigned)py, color,
                              (gpu->command & (1u << 25u)) != 0u);
        }
    }
}

static void write_line_pixel(PsxGpu *gpu, int x, int y, uint32_t color);

static void execute_flat_line(PsxGpu *gpu)
{
    if (gpu->hw && psx_gpu_hw_capture(gpu)) { psx_gpu_hw_line(gpu, gpu->parameters[0], gpu->command, gpu->parameters[1], gpu->command); return; }
    const uint32_t first = gpu->parameters[0];
    const uint32_t second = gpu->parameters[1];
    int x0 = sign_extend_11(first) + gpu->draw_offset_x;
    int y0 = sign_extend_11(first >> 16u) + gpu->draw_offset_y;
    const int x1 = sign_extend_11(second) + gpu->draw_offset_x;
    const int y1 = sign_extend_11(second >> 16u) + gpu->draw_offset_y;
    const int dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    const int sx = x0 < x1 ? 1 : -1;
    const int dy_abs = y1 >= y0 ? y1 - y0 : y0 - y1;
    const int dy = -dy_abs;
    const int sy = y0 < y1 ? 1 : -1;
    const uint32_t color = gpu->command;
    int error = dx + dy;

    /* GP0 flat lines include both endpoints and obey the drawing area. */
    for (;;) {
        if (x0 >= (int)gpu->draw_area_left &&
            x0 <= (int)gpu->draw_area_right &&
            y0 >= (int)gpu->draw_area_top &&
            y0 <= (int)gpu->draw_area_bottom &&
            x0 >= 0 && x0 < (int)PSX_GPU_VRAM_WIDTH &&
            y0 >= 0 && y0 < (int)PSX_GPU_VRAM_HEIGHT) {
            write_line_pixel(gpu, x0, y0, color);
        }
        if (x0 == x1 && y0 == y1) break;
        {
            const int twice_error = 2 * error;
            if (twice_error >= dy) {
                error += dy;
                x0 += sx;
            }
            if (twice_error <= dx) {
                error += dx;
                y0 += sy;
            }
        }
    }
}

static void execute_gouraud_line(PsxGpu *gpu)
{
    if (gpu->hw && psx_gpu_hw_capture(gpu)) { psx_gpu_hw_line(gpu, gpu->parameters[0], gpu->command, gpu->parameters[2], gpu->parameters[1]); return; }
    const uint32_t first = gpu->parameters[0];
    const uint32_t color1 = gpu->parameters[1];
    const uint32_t second = gpu->parameters[2];
    int x0 = sign_extend_11(first) + gpu->draw_offset_x;
    int y0 = sign_extend_11(first >> 16u) + gpu->draw_offset_y;
    const int x1 = sign_extend_11(second) + gpu->draw_offset_x;
    const int y1 = sign_extend_11(second >> 16u) + gpu->draw_offset_y;
    const int dx = x1 >= x0 ? x1 - x0 : x0 - x1;
    const int sx = x0 < x1 ? 1 : -1;
    const int dy_abs = y1 >= y0 ? y1 - y0 : y0 - y1;
    const int dy = -dy_abs;
    const int sy = y0 < y1 ? 1 : -1;
    const uint32_t color0 = gpu->command;
    const int steps = dx > dy_abs ? dx : dy_abs;
    int error = dx + dy;
    int step = 0;

    /* Interpolate RGB along the same inclusive Bresenham path as GP0(40h). */
    for (;;) {
        uint32_t color = color0;
        if (steps != 0) {
            unsigned channels[3];
            for (unsigned channel = 0u; channel < 3u; ++channel) {
                const unsigned shift = channel * 8u;
                const unsigned c0 = (color0 >> shift) & 0xffu;
                const unsigned c1 = (color1 >> shift) & 0xffu;
                channels[channel] =
                    (c0 * (unsigned)(steps - step) +
                     c1 * (unsigned)step) / (unsigned)steps;
            }
            color = channels[0] | (channels[1] << 8u) |
                    (channels[2] << 16u);
        }
        if (x0 >= (int)gpu->draw_area_left &&
            x0 <= (int)gpu->draw_area_right &&
            y0 >= (int)gpu->draw_area_top &&
            y0 <= (int)gpu->draw_area_bottom &&
            x0 >= 0 && x0 < (int)PSX_GPU_VRAM_WIDTH &&
            y0 >= 0 && y0 < (int)PSX_GPU_VRAM_HEIGHT) {
            write_line_pixel(gpu, x0, y0, color);
        }
        if (x0 == x1 && y0 == y1) break;
        {
            const int twice_error = 2 * error;
            if (twice_error >= dy) {
                error += dy;
                x0 += sx;
            }
            if (twice_error <= dx) {
                error += dx;
                y0 += sy;
            }
        }
        ++step;
    }
}

static void execute_variable_rectangle(PsxGpu *gpu)
{
    const uint32_t wh = gpu->parameters[1];
    execute_rectangle(gpu, wh & 0x3ffu, (wh >> 16u) & 0x1ffu);
}

static int64_t triangle_edge(int ax, int ay, int bx, int by,
                             int px2, int py2)
{
    return (int64_t)(px2 - 2 * ax) * (2 * by - 2 * ay) -
           (int64_t)(py2 - 2 * ay) * (2 * bx - 2 * ax);
}

static bool triangle_edge_is_top_left(int ax, int ay, int bx, int by,
                                      bool reverse)
{
    const int dx = reverse ? ax - bx : bx - ax;
    const int dy = reverse ? ay - by : by - ay;
    return dy < 0 || (dy == 0 && dx > 0);
}

static bool triangle_edge_inside(int64_t edge, int ax, int ay, int bx, int by,
                                 bool reverse, bool positive_area)
{
    if (positive_area)
        return edge > 0 || (edge == 0 &&
            triangle_edge_is_top_left(ax, ay, bx, by, reverse));
    return edge < 0 || (edge == 0 &&
        triangle_edge_is_top_left(ax, ay, bx, by, reverse));
}


/* Plage de k (0..n) ou les trois aretes sont satisfaites sur une ligne : evite de tester chaque pixel de la boite. */
static bool edge_k_range(int64_t e, int64_t step, bool positive, bool tl, int n, int *lo, int *hi)
{
    int64_t E = positive ? e : -e;
    const int64_t S = positive ? step : -step;
    const int64_t T = tl ? 0 : 1;
    if (S == 0) return E >= T;
    if (S > 0) {
        const int64_t need = T - E;
        const int64_t k = need <= 0 ? 0 : (need + S - 1) / S;
        if (k > *lo) *lo = k > n + 1 ? n + 1 : (int)k;
    } else {
        const int64_t room = E - T;
        if (room < 0) return false;
        const int64_t k = room / (-S);
        if (k < *hi) *hi = (int)k;
    }
    return true;
}

static bool triangle_row_span(int64_t e0, int64_t e1, int64_t e2,
                              int64_t s0, int64_t s1, int64_t s2,
                              bool positive, bool t0, bool t1, bool t2,
                              int n, int *k0, int *k1)
{
    *k0 = 0; *k1 = n;
    if (!edge_k_range(e0, s0, positive, t0, n, k0, k1)) return false;
    if (!edge_k_range(e1, s1, positive, t1, n, k0, k1)) return false;
    if (!edge_k_range(e2, s2, positive, t2, n, k0, k1)) return false;
    return *k0 <= *k1;
}


/* Interpolation par division incrementale exacte : quotient et reste de W/area, mis a jour par addition d'un pas.
 * Equivalent a clamp(trunc(W/area), 0, 255) (floor et trunc ne different que pour W/area dans ]-1,0[, ecrase a 0).
 * Evite une division 64 bits par pixel et par canal (tres couteuse sur SH4). */
typedef struct { int32_t q, r, dq, dr, d; } Stp;

static int64_t gpu_floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    if ((a % b) != 0 && a < 0) q--;
    return q;
}

static void stp_init(Stp *s, int64_t w, int64_t dw, int64_t area)
{
    int64_t d = area, q, dq;
    if (d < 0) { d = -d; w = -w; dw = -dw; }
    q = gpu_floor_div(w, d);
    dq = gpu_floor_div(dw, d);
    s->q = (int32_t)q;  s->r = (int32_t)(w - q * d);
    s->dq = (int32_t)dq; s->dr = (int32_t)(dw - dq * d);
    s->d = (int32_t)d;
}

static inline void stp_next(Stp *s)
{
    s->q += s->dq;
    s->r += s->dr;
    if (s->r >= s->d) { s->r -= s->d; s->q++; }
}

static inline unsigned stp_val(const Stp *s)
{
    return s->q < 0 ? 0u : (s->q > 255 ? 255u : (unsigned)s->q);
}

static void stp_init_ch(Stp *s, unsigned c0, unsigned c1, unsigned c2,
                        int64_t e0, int64_t e1, int64_t e2,
                        int64_t sx0, int64_t sx1, int64_t sx2, int64_t area)
{
    stp_init(s, (int64_t)c0 * e1 + (int64_t)c1 * e2 + (int64_t)c2 * e0,
             (int64_t)c0 * sx1 + (int64_t)c1 * sx2 + (int64_t)c2 * sx0, area);
}

static unsigned interpolate_color_channel(unsigned c0, unsigned c1,
                                                   unsigned c2, int64_t e0,
                                                   int64_t e1, int64_t e2,
                                                   int64_t area)
{
    const int64_t weighted = (int64_t)c0 * e1 +
                             (int64_t)c1 * e2 +
                             (int64_t)c2 * e0;
    int64_t result = weighted / area;
    if (result < 0) result = 0;
    if (result > 255) result = 255;
    return (unsigned)result;
}

static void execute_gouraud_triangle(PsxGpu *gpu)
{
    if (gpu->hw && psx_gpu_hw_capture(gpu)) { psx_gpu_hw_gouraud_tri(gpu); return; }
    const uint32_t color0 = gpu->command;
    const uint32_t xy0 = gpu->parameters[0];
    const uint32_t color1 = gpu->parameters[1];
    const uint32_t xy1 = gpu->parameters[2];
    const uint32_t color2 = gpu->parameters[3];
    const uint32_t xy2 = gpu->parameters[4];
    const int x0 = sign_extend_11(xy0) + gpu->draw_offset_x;
    const int y0 = sign_extend_11(xy0 >> 16u) + gpu->draw_offset_y;
    const int x1 = sign_extend_11(xy1) + gpu->draw_offset_x;
    const int y1 = sign_extend_11(xy1 >> 16u) + gpu->draw_offset_y;
    const int x2 = sign_extend_11(xy2) + gpu->draw_offset_x;
    const int y2 = sign_extend_11(xy2 >> 16u) + gpu->draw_offset_y;
    const int min_x = x0 < x1 ? (x0 < x2 ? x0 : x2) :
                                (x1 < x2 ? x1 : x2);
    const int max_x = x0 > x1 ? (x0 > x2 ? x0 : x2) :
                                (x1 > x2 ? x1 : x2);
    const int min_y = y0 < y1 ? (y0 < y2 ? y0 : y2) :
                                (y1 < y2 ? y1 : y2);
    const int max_y = y0 > y1 ? (y0 > y2 ? y0 : y2) :
                                (y1 > y2 ? y1 : y2);
    const int64_t area = triangle_edge(x0, y0, x1, y1, 2 * x2, 2 * y2);
    const bool reverse = area > 0;
    int start_x, end_x, start_y, end_y;

    if (area == 0 || max_x < (int)gpu->draw_area_left ||
        max_y < (int)gpu->draw_area_top ||
        min_x > (int)gpu->draw_area_right ||
        min_y > (int)gpu->draw_area_bottom)
        return;

    start_x = min_x < (int)gpu->draw_area_left ?
              (int)gpu->draw_area_left : min_x;
    end_x = max_x > (int)gpu->draw_area_right ?
            (int)gpu->draw_area_right : max_x;
    start_y = min_y < (int)gpu->draw_area_top ?
              (int)gpu->draw_area_top : min_y;
    end_y = max_y > (int)gpu->draw_area_bottom ?
            (int)gpu->draw_area_bottom : max_y;

    {
        const int64_t step_x0 = 4LL * (y1 - y0);
        const int64_t step_x1 = 4LL * (y2 - y1);
        const int64_t step_x2 = 4LL * (y0 - y2);
        const int64_t step_y0 = -4LL * (x1 - x0);
        const int64_t step_y1 = -4LL * (x2 - x1);
        const int64_t step_y2 = -4LL * (x0 - x2);
        const int first_px2 = 2 * start_x + 1;
        const int first_py2 = 2 * start_y + 1;
        int64_t row_e0 = triangle_edge(x0, y0, x1, y1, first_px2, first_py2);
        int64_t row_e1 = triangle_edge(x1, y1, x2, y2, first_px2, first_py2);
        int64_t row_e2 = triangle_edge(x2, y2, x0, y0, first_px2, first_py2);
        for (int y = start_y; y <= end_y; ++y) {
            int64_t e0 = row_e0, e1 = row_e1, e2 = row_e2;
            int kx0, kx1;
            if (!triangle_row_span(e0, e1, e2, step_x0, step_x1, step_x2, area > 0,
                    triangle_edge_is_top_left(x0, y0, x1, y1, area > 0),
                    triangle_edge_is_top_left(x1, y1, x2, y2, area > 0),
                    triangle_edge_is_top_left(x2, y2, x0, y0, area > 0),
                    end_x - start_x, &kx0, &kx1)) { kx0 = 1; kx1 = 0; }
            e0 += step_x0 * kx0; e1 += step_x1 * kx0; e2 += step_x2 * kx0;
            Stp s_r, s_g, s_b;
            stp_init_ch(&s_r, color0 & 0xffu, color1 & 0xffu, color2 & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
            stp_init_ch(&s_g, (color0 >> 8u) & 0xffu, (color1 >> 8u) & 0xffu, (color2 >> 8u) & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
            stp_init_ch(&s_b, (color0 >> 16u) & 0xffu, (color1 >> 16u) & 0xffu, (color2 >> 16u) & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
            for (int x = start_x + kx0; x <= start_x + kx1; ++x) {
            const bool inside = true;   /* la plage de la ligne garantit deja l'appartenance */
            if (inside) {
                const unsigned red = stp_val(&s_r), green = stp_val(&s_g), blue = stp_val(&s_b);
                const uint32_t color = red | (green << 8u) | (blue << 16u);
                const uint16_t output = rgb24_to_rgb15_dithered(
                    color, (unsigned)x, (unsigned)y,
                    (gpu->draw_mode & (1u << 9u)) != 0u);
                write_draw_pixel(gpu, (unsigned)x, (unsigned)y, output,
                                 (gpu->command & (1u << 25u)) != 0u);
            }
            stp_next(&s_r); stp_next(&s_g); stp_next(&s_b);
            e0 += step_x0;
            e1 += step_x1;
            e2 += step_x2;
            }
            row_e0 += step_y0;
            row_e1 += step_y1;
            row_e2 += step_y2;
        }
    }
}

static unsigned interpolate_uv(unsigned uv0, unsigned uv1, unsigned uv2,
                                    int64_t e0, int64_t e1, int64_t e2,
                                    int64_t area, unsigned shift)
{
    const unsigned c0 = (uv0 >> shift) & 0xffu;
    const unsigned c1 = (uv1 >> shift) & 0xffu;
    const unsigned c2 = (uv2 >> shift) & 0xffu;
    int64_t value = ((int64_t)c0 * e1 + (int64_t)c1 * e2 +
                     (int64_t)c2 * e0) / area;
    if (value < 0) value = 0;
    if (value > 255) value = 255;
    return (unsigned)value;
}

static unsigned apply_texture_window(unsigned coordinate, unsigned mask,
                                     unsigned offset)
{
    const unsigned window_mask = (mask & 0x1fu) << 3u;
    const unsigned window_offset = (offset & mask & 0x1fu) << 3u;
    return (coordinate & ~window_mask) | window_offset;
}

static void invalidate_clut_cache(PsxGpu *gpu)
{
    gpu->clut_cache_valid = false;
    gpu->clut_cache_index = 0u;
    gpu->clut_cache_entries = 0u;
}

static void invalidate_texture_cache(PsxGpu *gpu)
{
    memset(gpu->texture_cache_valid, 0, sizeof(gpu->texture_cache_valid));
}

/* The 2 KiB cache has 256 eight-byte entries. The entry number is shared
 * between texture blocks; a per-entry block tag decides whether it hits. */
static uint16_t sample_texture_cache(PsxGpu *gpu, unsigned page_x,
                                     unsigned page_y, unsigned depth,
                                     unsigned u, unsigned v)
{
    unsigned block;
    unsigned entry;
    unsigned word_x;
    unsigned local_x;

    if (depth == 0u) {
        block = (v >> 6u) * 4u + (u >> 6u);
        entry = (v & 63u) * 4u + ((u & 63u) >> 4u);
        word_x = page_x + ((u & ~15u) >> 2u);
        local_x = u & 15u;
    } else if (depth == 1u) {
        block = (v >> 5u) * 4u + (u >> 6u);
        entry = (v & 31u) * 8u + ((u & 63u) >> 3u);
        word_x = page_x + ((u & ~7u) >> 1u);
        local_x = u & 7u;
    } else {
        block = (v >> 5u) * 8u + (u >> 5u);
        entry = (v & 31u) * 8u + ((u & 31u) >> 2u);
        word_x = page_x + (u & ~3u);
        local_x = u & 3u;
    }

    if (!gpu->texture_cache_valid[entry] ||
        gpu->texture_cache_block[entry] != block ||
        gpu->texture_cache_depth[entry] != depth ||
        gpu->texture_cache_page_x[entry] != page_x ||
        gpu->texture_cache_page_y[entry] != page_y) {
        ++gpu->texture_cache_misses;
        const unsigned row = (page_y + v) % PSX_GPU_VRAM_HEIGHT;
        const unsigned base_x = word_x % PSX_GPU_VRAM_WIDTH;
        for (unsigned i = 0u; i < 4u; ++i) {
            gpu->texture_cache_data[entry][i] =
                gpu->vram[(size_t)row * PSX_GPU_VRAM_WIDTH +
                          ((base_x + i) % PSX_GPU_VRAM_WIDTH)];
        }
        gpu->texture_cache_block[entry] = (uint16_t)block;
        gpu->texture_cache_depth[entry] = (uint8_t)depth;
        gpu->texture_cache_page_x[entry] = (uint16_t)page_x;
        gpu->texture_cache_page_y[entry] = (uint16_t)page_y;
        gpu->texture_cache_valid[entry] = true;
    } else {
        ++gpu->texture_cache_hits;
    }

    if (depth == 0u) {
        const unsigned shift = (local_x & 3u) * 4u;
        return (uint16_t)((gpu->texture_cache_data[entry][local_x >> 2u]
                           >> shift) & 0x0fu);
    }
    if (depth == 1u) {
        const unsigned shift = (local_x & 1u) * 8u;
        return (uint16_t)((gpu->texture_cache_data[entry][local_x >> 1u]
                           >> shift) & 0xffu);
    }
    return gpu->texture_cache_data[entry][local_x];
}

static uint16_t sample_texture(PsxGpu *gpu, unsigned page_x,
                               unsigned page_y, unsigned depth,
                               unsigned u, unsigned v, unsigned clut)
{
    unsigned index;
    unsigned clut_x;
    unsigned clut_y;
    unsigned clut_index;
    unsigned clut_entries;

    if (depth == 2u)
        return sample_texture_cache(gpu, page_x, page_y, depth, u, v);

    if (depth == 0u)
        clut_entries = 16u;
    else if (depth == 1u)
        clut_entries = 256u;
    else
        return 0u;

    index = sample_texture_cache(gpu, page_x, page_y, depth, u, v);
    clut_index = clut & 0x7fffu;
    clut_x = (clut & 0x3fu) * 16u;
    clut_y = (clut >> 6u) & 0x1ffu;

    /* The GPU retains one CLUT between drawing commands. A new CLUT
     * selection replaces it; GP0(01h) and GP1(01h) invalidate it. */
    if (!gpu->clut_cache_valid ||
        gpu->clut_cache_index != clut_index ||
        gpu->clut_cache_entries != clut_entries) {
        for (unsigned i = 0u; i < clut_entries; ++i) {
            gpu->clut_cache[i] =
                gpu->vram[clut_y * PSX_GPU_VRAM_WIDTH +
                          ((clut_x + i) % PSX_GPU_VRAM_WIDTH)];
        }
        gpu->clut_cache_index = clut_index;
        gpu->clut_cache_entries = clut_entries;
        gpu->clut_cache_valid = true;
    }

    if (index >= gpu->clut_cache_entries) return 0u;
    return gpu->clut_cache[index];
}

static uint16_t blend_semitransparent(uint16_t background,
                                         uint16_t foreground,
                                         unsigned mode)
{
    uint16_t result = 0u;
    for (unsigned shift = 0u; shift <= 10u; shift += 5u) {
        const int back = (background >> shift) & 0x1fu;
        const int front = (foreground >> shift) & 0x1fu;
        int channel;
        switch (mode & 3u) {
        case 0u: channel = (back + front) / 2; break;
        case 1u: channel = back + front; break;
        case 2u: channel = back - front; break;
        default: channel = back + front / 4; break;
        }
        if (channel < 0) channel = 0;
        if (channel > 31) channel = 31;
        result |= (uint16_t)((unsigned)channel << shift);
    }
    return result;
}

static void write_line_pixel(PsxGpu *gpu, int x, int y, uint32_t color)
{
    const uint16_t output = rgb24_to_rgb15_dithered(
        color, (unsigned)x, (unsigned)y, (gpu->draw_mode & (1u << 9u)) != 0u);
    write_draw_pixel(gpu, (unsigned)x, (unsigned)y, output,
                     (gpu->command & (1u << 25u)) != 0u);
}

static void execute_textured_triangle(PsxGpu *gpu, bool modulate,
                                      bool semi_transparent, bool gouraud)
{
    /* la page de texture d'un polygone reste en place pour les sprites et la transparence des formes suivantes */
    gpu->draw_mode = (gpu->draw_mode & ~0x1ffu) | ((gpu->parameters[gouraud ? 4u : 3u] >> 16u) & 0x1ffu);
    if (gpu->hw && psx_gpu_hw_capture(gpu)) { psx_gpu_hw_textured_tri(gpu, modulate, semi_transparent, gouraud); return; }
    const uint32_t xy0 = gpu->parameters[0];
    const uint32_t uv0 = gpu->parameters[1];
    const uint32_t xy1 = gpu->parameters[gouraud ? 3u : 2u];
    const uint32_t uv1 = gpu->parameters[gouraud ? 4u : 3u];
    const uint32_t xy2 = gpu->parameters[gouraud ? 6u : 4u];
    const uint32_t uv2 = gpu->parameters[gouraud ? 7u : 5u];
    const uint32_t color1 = gouraud ? gpu->parameters[2] : gpu->command;
    const uint32_t color2 = gouraud ? gpu->parameters[5] : gpu->command;
    const unsigned tpage = uv1 >> 16u;
    const unsigned depth = (tpage >> 7u) & 3u;
    const unsigned page_x = (tpage & 0x0fu) * 64u;
    const unsigned page_y = ((tpage >> 4u) & 1u) * 256u;
    const int x0 = sign_extend_11(xy0) + gpu->draw_offset_x;
    const int y0 = sign_extend_11(xy0 >> 16u) + gpu->draw_offset_y;
    const int x1 = sign_extend_11(xy1) + gpu->draw_offset_x;
    const int y1 = sign_extend_11(xy1 >> 16u) + gpu->draw_offset_y;
    const int x2 = sign_extend_11(xy2) + gpu->draw_offset_x;
    const int y2 = sign_extend_11(xy2 >> 16u) + gpu->draw_offset_y;
    const int min_x = x0 < x1 ? (x0 < x2 ? x0 : x2) :
                                (x1 < x2 ? x1 : x2);
    const int max_x = x0 > x1 ? (x0 > x2 ? x0 : x2) :
                                (x1 > x2 ? x1 : x2);
    const int min_y = y0 < y1 ? (y0 < y2 ? y0 : y2) :
                                (y1 < y2 ? y1 : y2);
    const int max_y = y0 > y1 ? (y0 > y2 ? y0 : y2) :
                                (y1 > y2 ? y1 : y2);
    const int64_t area = triangle_edge(x0, y0, x1, y1, 2 * x2, 2 * y2);
    const bool reverse = area > 0;
    int start_x, end_x, start_y, end_y;

    const unsigned clut = uv0 >> 16u;

    /* Support 4-bit and 8-bit indexed pages through a VRAM CLUT. */
    if (depth == 3u || area == 0 ||
        max_x < (int)gpu->draw_area_left ||
        max_y < (int)gpu->draw_area_top ||
        min_x > (int)gpu->draw_area_right ||
        min_y > (int)gpu->draw_area_bottom)
        return;

    start_x = min_x < (int)gpu->draw_area_left ?
              (int)gpu->draw_area_left : min_x;
    end_x = max_x > (int)gpu->draw_area_right ?
            (int)gpu->draw_area_right : max_x;
    start_y = min_y < (int)gpu->draw_area_top ?
              (int)gpu->draw_area_top : min_y;
    end_y = max_y > (int)gpu->draw_area_bottom ?
            (int)gpu->draw_area_bottom : max_y;

    /* Edge functions are affine: advance them with constant deltas
     * across scanlines and pixels, avoiding repeated coordinate products. */
    {
        const int64_t step_x0 = 4LL * (y1 - y0);
        const int64_t step_x1 = 4LL * (y2 - y1);
        const int64_t step_x2 = 4LL * (y0 - y2);
        const int64_t step_y0 = -4LL * (x1 - x0);
        const int64_t step_y1 = -4LL * (x2 - x1);
        const int64_t step_y2 = -4LL * (x0 - x2);
        const int first_px2 = 2 * start_x + 1;
        const int first_py2 = 2 * start_y + 1;
        int64_t row_e0 = triangle_edge(x0, y0, x1, y1,
                                       first_px2, first_py2);
        int64_t row_e1 = triangle_edge(x1, y1, x2, y2,
                                       first_px2, first_py2);
        int64_t row_e2 = triangle_edge(x2, y2, x0, y0,
                                       first_px2, first_py2);
        for (int y = start_y; y <= end_y; ++y) {
            int64_t e0 = row_e0;
            int64_t e1 = row_e1;
            int64_t e2 = row_e2;
            int kx0, kx1;
            if (!triangle_row_span(e0, e1, e2, step_x0, step_x1, step_x2, area > 0,
                    triangle_edge_is_top_left(x0, y0, x1, y1, area > 0),
                    triangle_edge_is_top_left(x1, y1, x2, y2, area > 0),
                    triangle_edge_is_top_left(x2, y2, x0, y0, area > 0),
                    end_x - start_x, &kx0, &kx1)) { kx0 = 1; kx1 = 0; }
            e0 += step_x0 * kx0; e1 += step_x1 * kx0; e2 += step_x2 * kx0;
            Stp s_u, s_v, s_r, s_g, s_b;
            const bool shade_ = modulate && gouraud;
            stp_init_ch(&s_u, uv0 & 0xffu, uv1 & 0xffu, uv2 & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
            stp_init_ch(&s_v, (uv0 >> 8u) & 0xffu, (uv1 >> 8u) & 0xffu, (uv2 >> 8u) & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
            if (shade_) {
                stp_init_ch(&s_r, gpu->command & 0xffu, color1 & 0xffu, color2 & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
                stp_init_ch(&s_g, (gpu->command >> 8u) & 0xffu, (color1 >> 8u) & 0xffu, (color2 >> 8u) & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
                stp_init_ch(&s_b, (gpu->command >> 16u) & 0xffu, (color1 >> 16u) & 0xffu, (color2 >> 16u) & 0xffu, e0, e1, e2, step_x0, step_x1, step_x2, area);
            }
            for (int x = start_x + kx0; x <= start_x + kx1; ++x) {
            const bool inside = true;   /* la plage de la ligne garantit deja l'appartenance */
            if (inside) {
                const unsigned u = stp_val(&s_u);
                const unsigned v = stp_val(&s_v);
                const unsigned window_u = apply_texture_window(
                    u, gpu->texture_window_mask_x,
                    gpu->texture_window_offset_x);
                const unsigned window_v = apply_texture_window(
                    v, gpu->texture_window_mask_y,
                    gpu->texture_window_offset_y);
                const uint16_t texel = sample_texture(
                    gpu, page_x, page_y, depth, window_u, window_v, clut);
                if (texel != 0u) {
                    uint16_t output = texel;
                    if (modulate) {
                        const unsigned vertex_red = gouraud ? stp_val(&s_r) : (gpu->command & 0xffu);
                        const unsigned vertex_green = gouraud ? stp_val(&s_g) : ((gpu->command >> 8u) & 0xffu);
                        const unsigned vertex_blue = gouraud ? stp_val(&s_b) : ((gpu->command >> 16u) & 0xffu);
                        const int dither = (gpu->draw_mode & (1u << 9u)) != 0u ?
                            gpu_dither_offset((unsigned)x, (unsigned)y) : 0;
                        const unsigned r = modulate_texture_channel(
                            texel & 0x1fu, vertex_red, dither);
                        const unsigned g = modulate_texture_channel(
                            (texel >> 5u) & 0x1fu, vertex_green, dither);
                        const unsigned b = modulate_texture_channel(
                            (texel >> 10u) & 0x1fu, vertex_blue, dither);
                        output = (uint16_t)(r | (g << 5u) | (b << 10u) |
                                            (texel & 0x8000u));
                    }
                    write_draw_pixel_mode(
                        gpu, (unsigned)x, (unsigned)y, output,
                        semi_transparent && (texel & 0x8000u) != 0u,
                        (tpage >> 5u) & 3u);
                }
            }
                stp_next(&s_u); stp_next(&s_v);
                if (shade_) { stp_next(&s_r); stp_next(&s_g); stp_next(&s_b); }
                e0 += step_x0;
                e1 += step_x1;
                e2 += step_x2;
            }
            row_e0 += step_y0;
            row_e1 += step_y1;
            row_e2 += step_y2;
        }
    }
}

static void execute_textured_rectangle(PsxGpu *gpu, unsigned width,
                                         unsigned height, bool modulate,
                                         bool semi_transparent)
{
    if (gpu->hw && psx_gpu_hw_capture(gpu)) { psx_gpu_hw_textured_rect(gpu, width, height, modulate, semi_transparent); return; }
    const uint32_t xy = gpu->parameters[0];
    const uint32_t uv = gpu->parameters[1];
    const unsigned clut = uv >> 16u;
    const unsigned depth = (gpu->draw_mode >> 7u) & 3u;
    const unsigned page_x = (gpu->draw_mode & 0x0fu) * 64u;
    const unsigned page_y = ((gpu->draw_mode >> 4u) & 1u) * 256u;
    const int x = sign_extend_11(xy) + gpu->draw_offset_x;
    const int y = sign_extend_11(xy >> 16u) + gpu->draw_offset_y;
    const int64_t right = (int64_t)x + (int64_t)width - 1;
    const int64_t bottom = (int64_t)y + (int64_t)height - 1;
    const int start_x = x < (int)gpu->draw_area_left ?
                        (int)gpu->draw_area_left : x;
    const int start_y = y < (int)gpu->draw_area_top ?
                        (int)gpu->draw_area_top : y;
    const int end_x = right > (int64_t)gpu->draw_area_right ?
                      (int)gpu->draw_area_right : (int)right;
    const int end_y = bottom > (int64_t)gpu->draw_area_bottom ?
                      (int)gpu->draw_area_bottom : (int)bottom;
    const unsigned base_u = uv & 0xffu;
    const unsigned base_v = (uv >> 8u) & 0xffu;

    if (depth == 3u || width == 0u || height == 0u ||
        end_x < start_x || end_y < start_y)
        return;

    for (int py = start_y; py <= end_y; ++py) {
        for (int px = start_x; px <= end_x; ++px) {
            const unsigned u = (base_u + (unsigned)(px - x)) & 0xffu;
            const unsigned v = (base_v + (unsigned)(py - y)) & 0xffu;
            const unsigned window_u = apply_texture_window(
                u, gpu->texture_window_mask_x,
                gpu->texture_window_offset_x);
            const unsigned window_v = apply_texture_window(
                v, gpu->texture_window_mask_y,
                gpu->texture_window_offset_y);
            const uint16_t texel = sample_texture(
                gpu, page_x, page_y, depth, window_u, window_v, clut);
            if (texel != 0u) {
                uint16_t output = texel;
                if (modulate) {
                    const unsigned red = ((texel & 0x1fu) *
                                          (gpu->command & 0xffu)) >> 7u;
                    const unsigned green = (((texel >> 5u) & 0x1fu) *
                                            ((gpu->command >> 8u) & 0xffu)) >> 7u;
                    const unsigned blue = (((texel >> 10u) & 0x1fu) *
                                           ((gpu->command >> 16u) & 0xffu)) >> 7u;
                    const unsigned r = red > 31u ? 31u : red;
                    const unsigned g = green > 31u ? 31u : green;
                    const unsigned b = blue > 31u ? 31u : blue;
                    output = (uint16_t)(r | (g << 5u) | (b << 10u) |
                                        (texel & 0x8000u));
                }
                write_draw_pixel_mode(
                    gpu, (unsigned)px, (unsigned)py, output,
                    semi_transparent && (texel & 0x8000u) != 0u,
                    (gpu->draw_mode >> 5u) & 3u);
            }
        }
    }
}

static void execute_variable_textured_rectangle(PsxGpu *gpu, bool modulate,
                                                bool semi_transparent)
{
    const uint32_t wh = gpu->parameters[2];
    execute_textured_rectangle(gpu, wh & 0x3ffu,
                               (wh >> 16u) & 0x1ffu,
                               modulate, semi_transparent);
}

static void execute_flat_triangle(PsxGpu *gpu)
{
    if (gpu->hw && psx_gpu_hw_capture(gpu)) { psx_gpu_hw_flat_tri(gpu); return; }
    const uint32_t xy0 = gpu->parameters[0];
    const uint32_t xy1 = gpu->parameters[1];
    const uint32_t xy2 = gpu->parameters[2];
    const int x0 = sign_extend_11(xy0) + gpu->draw_offset_x;
    const int y0 = sign_extend_11(xy0 >> 16u) + gpu->draw_offset_y;
    const int x1 = sign_extend_11(xy1) + gpu->draw_offset_x;
    const int y1 = sign_extend_11(xy1 >> 16u) + gpu->draw_offset_y;
    const int x2 = sign_extend_11(xy2) + gpu->draw_offset_x;
    const int y2 = sign_extend_11(xy2 >> 16u) + gpu->draw_offset_y;
    const int min_x = (x0 < x1 ? (x0 < x2 ? x0 : x2) :
                                      (x1 < x2 ? x1 : x2));
    const int max_x = (x0 > x1 ? (x0 > x2 ? x0 : x2) :
                                      (x1 > x2 ? x1 : x2));
    const int min_y = (y0 < y1 ? (y0 < y2 ? y0 : y2) :
                                      (y1 < y2 ? y1 : y2));
    const int max_y = (y0 > y1 ? (y0 > y2 ? y0 : y2) :
                                      (y1 > y2 ? y1 : y2));
    const int64_t area = triangle_edge(x0, y0, x1, y1, 2 * x2, 2 * y2);
    const uint16_t color = rgb24_to_rgb15(gpu->command);
    int start_x, end_x, start_y, end_y;

    if (area == 0 || max_x < (int)gpu->draw_area_left ||
        max_y < (int)gpu->draw_area_top ||
        min_x > (int)gpu->draw_area_right ||
        min_y > (int)gpu->draw_area_bottom)
        return;

    start_x = min_x < (int)gpu->draw_area_left ?
              (int)gpu->draw_area_left : min_x;
    end_x = max_x > (int)gpu->draw_area_right ?
            (int)gpu->draw_area_right : max_x;
    start_y = min_y < (int)gpu->draw_area_top ?
              (int)gpu->draw_area_top : min_y;
    end_y = max_y > (int)gpu->draw_area_bottom ?
            (int)gpu->draw_area_bottom : max_y;

    {
        const int64_t step_x0 = 4LL * (y1 - y0);
        const int64_t step_x1 = 4LL * (y2 - y1);
        const int64_t step_x2 = 4LL * (y0 - y2);
        const int64_t step_y0 = -4LL * (x1 - x0);
        const int64_t step_y1 = -4LL * (x2 - x1);
        const int64_t step_y2 = -4LL * (x0 - x2);
        const int first_px2 = 2 * start_x + 1;
        const int first_py2 = 2 * start_y + 1;
        int64_t row_e0 = triangle_edge(x0, y0, x1, y1, first_px2, first_py2);
        int64_t row_e1 = triangle_edge(x1, y1, x2, y2, first_px2, first_py2);
        int64_t row_e2 = triangle_edge(x2, y2, x0, y0, first_px2, first_py2);
        for (int y = start_y; y <= end_y; ++y) {
            int64_t e0 = row_e0, e1 = row_e1, e2 = row_e2;
            int kx0, kx1;
            if (!triangle_row_span(e0, e1, e2, step_x0, step_x1, step_x2, area > 0,
                    triangle_edge_is_top_left(x0, y0, x1, y1, area > 0),
                    triangle_edge_is_top_left(x1, y1, x2, y2, area > 0),
                    triangle_edge_is_top_left(x2, y2, x0, y0, area > 0),
                    end_x - start_x, &kx0, &kx1)) { kx0 = 1; kx1 = 0; }
            e0 += step_x0 * kx0; e1 += step_x1 * kx0; e2 += step_x2 * kx0;
            for (int x = start_x + kx0; x <= start_x + kx1; ++x) {
            const bool reverse = area > 0;
            const bool positive_area = area > 0;
            const bool inside = true;   /* la plage de la ligne garantit deja l'appartenance */
            if (inside)
                write_draw_pixel_mode(gpu, (unsigned)x, (unsigned)y,
                                      color, (gpu->command & (1u << 25u)) != 0u,
                                      (gpu->draw_mode >> 5u) & 3u);
            e0 += step_x0;
            e1 += step_x1;
            e2 += step_x2;
            }
            row_e0 += step_y0;
            row_e1 += step_y1;
            row_e2 += step_y2;
        }
    }
}

uint64_t psx_gpu_estimate_flat_triangle_cycles_x100(const PsxGpu *gpu)
{
    if (gpu && gpu->hw) return 100u;      /* triangles dessines par le PowerVR : inutile de compter les pixels */
    int x0, y0, x1, y1, x2, y2;
    int min_x, max_x, min_y, max_y;
    int start_x, end_x, start_y, end_y;
    int64_t area;
    uint64_t pixels = 0u;
    unsigned rows;
    if (!gpu || !gpu->initialized) return 0u;
    x0 = sign_extend_11(gpu->parameters[0]) + gpu->draw_offset_x;
    y0 = sign_extend_11(gpu->parameters[0] >> 16u) + gpu->draw_offset_y;
    x1 = sign_extend_11(gpu->parameters[1]) + gpu->draw_offset_x;
    y1 = sign_extend_11(gpu->parameters[1] >> 16u) + gpu->draw_offset_y;
    x2 = sign_extend_11(gpu->parameters[2]) + gpu->draw_offset_x;
    y2 = sign_extend_11(gpu->parameters[2] >> 16u) + gpu->draw_offset_y;
    min_x = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    max_x = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    min_y = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    max_y = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    area = triangle_edge(x0, y0, x1, y1, 2 * x2, 2 * y2);
    if (area == 0 || max_x < (int)gpu->draw_area_left ||
        max_y < (int)gpu->draw_area_top ||
        min_x > (int)gpu->draw_area_right ||
        min_y > (int)gpu->draw_area_bottom) return 0u;
    start_x = min_x < (int)gpu->draw_area_left ? (int)gpu->draw_area_left : min_x;
    end_x = max_x > (int)gpu->draw_area_right ? (int)gpu->draw_area_right : max_x;
    start_y = min_y < (int)gpu->draw_area_top ? (int)gpu->draw_area_top : min_y;
    end_y = max_y > (int)gpu->draw_area_bottom ? (int)gpu->draw_area_bottom : max_y;
    rows = (unsigned)(end_y - start_y + 1);
    /* Count pixel centers using the exact same edge rule as rasterization. */
    {
        const int64_t step_x0 = 4LL * (y1 - y0);
        const int64_t step_x1 = 4LL * (y2 - y1);
        const int64_t step_x2 = 4LL * (y0 - y2);
        const int64_t step_y0 = -4LL * (x1 - x0);
        const int64_t step_y1 = -4LL * (x2 - x1);
        const int64_t step_y2 = -4LL * (x0 - x2);
        const int first_px2 = 2 * start_x + 1;
        const int first_py2 = 2 * start_y + 1;
        int64_t row_e0 = triangle_edge(x0, y0, x1, y1,
                                       first_px2, first_py2);
        int64_t row_e1 = triangle_edge(x1, y1, x2, y2,
                                       first_px2, first_py2);
        int64_t row_e2 = triangle_edge(x2, y2, x0, y0,
                                       first_px2, first_py2);
        for (int y = start_y; y <= end_y; ++y) {
            int64_t e0 = row_e0, e1 = row_e1, e2 = row_e2;
            int kx0, kx1;
            if (!triangle_row_span(e0, e1, e2, step_x0, step_x1, step_x2, area > 0,
                    triangle_edge_is_top_left(x0, y0, x1, y1, area > 0),
                    triangle_edge_is_top_left(x1, y1, x2, y2, area > 0),
                    triangle_edge_is_top_left(x2, y2, x0, y0, area > 0),
                    end_x - start_x, &kx0, &kx1)) { kx0 = 1; kx1 = 0; }
            e0 += step_x0 * kx0; e1 += step_x1 * kx0; e2 += step_x2 * kx0;
            for (int x = start_x + kx0; x <= start_x + kx1; ++x) {
                const bool covered =
                    triangle_edge_inside(e0, x0, y0, x1, y1,
                                         area > 0, area > 0) &&
                    triangle_edge_inside(e1, x1, y1, x2, y2,
                                         area > 0, area > 0) &&
                    triangle_edge_inside(e2, x2, y2, x0, y0,
                                         area > 0, area > 0);
                if (covered) ++pixels;
                e0 += step_x0;
                e1 += step_x1;
                e2 += step_x2;
            }
            row_e0 += step_y0;
            row_e1 += step_y1;
            row_e2 += step_y2;
        }
    }
    if (pixels == 0u) return 0u;
    return 5000u + (uint64_t)rows * 600u + pixels * 51u;
}

uint64_t psx_gpu_estimate_gouraud_triangle_cycles_x100(const PsxGpu *gpu)
{
    if (gpu && gpu->hw) return 100u;      /* triangles dessines par le PowerVR : inutile de compter les pixels */
    int x0, y0, x1, y1, x2, y2;
    int min_x, max_x, min_y, max_y;
    int start_x, end_x, start_y, end_y;
    int64_t area;
    uint64_t pixels = 0u;
    unsigned rows;
    if (!gpu || !gpu->initialized) return 0u;
    x0 = sign_extend_11(gpu->parameters[0]) + gpu->draw_offset_x;
    y0 = sign_extend_11(gpu->parameters[0] >> 16u) + gpu->draw_offset_y;
    x1 = sign_extend_11(gpu->parameters[2]) + gpu->draw_offset_x;
    y1 = sign_extend_11(gpu->parameters[2] >> 16u) + gpu->draw_offset_y;
    x2 = sign_extend_11(gpu->parameters[4]) + gpu->draw_offset_x;
    y2 = sign_extend_11(gpu->parameters[4] >> 16u) + gpu->draw_offset_y;
    min_x = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    max_x = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    min_y = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    max_y = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    area = triangle_edge(x0, y0, x1, y1, 2 * x2, 2 * y2);
    if (area == 0 || max_x < (int)gpu->draw_area_left ||
        max_y < (int)gpu->draw_area_top ||
        min_x > (int)gpu->draw_area_right ||
        min_y > (int)gpu->draw_area_bottom) return 0u;
    start_x = min_x < (int)gpu->draw_area_left ? (int)gpu->draw_area_left : min_x;
    end_x = max_x > (int)gpu->draw_area_right ? (int)gpu->draw_area_right : max_x;
    start_y = min_y < (int)gpu->draw_area_top ? (int)gpu->draw_area_top : min_y;
    end_y = max_y > (int)gpu->draw_area_bottom ? (int)gpu->draw_area_bottom : max_y;
    rows = (unsigned)(end_y - start_y + 1);
    {
        const int64_t step_x0 = 4LL * (y1 - y0);
        const int64_t step_x1 = 4LL * (y2 - y1);
        const int64_t step_x2 = 4LL * (y0 - y2);
        const int64_t step_y0 = -4LL * (x1 - x0);
        const int64_t step_y1 = -4LL * (x2 - x1);
        const int64_t step_y2 = -4LL * (x0 - x2);
        const int first_px2 = 2 * start_x + 1;
        const int first_py2 = 2 * start_y + 1;
        int64_t row_e0 = triangle_edge(x0, y0, x1, y1,
                                       first_px2, first_py2);
        int64_t row_e1 = triangle_edge(x1, y1, x2, y2,
                                       first_px2, first_py2);
        int64_t row_e2 = triangle_edge(x2, y2, x0, y0,
                                       first_px2, first_py2);
        for (int y = start_y; y <= end_y; ++y) {
            int64_t e0 = row_e0, e1 = row_e1, e2 = row_e2;
            int kx0, kx1;
            if (!triangle_row_span(e0, e1, e2, step_x0, step_x1, step_x2, area > 0,
                    triangle_edge_is_top_left(x0, y0, x1, y1, area > 0),
                    triangle_edge_is_top_left(x1, y1, x2, y2, area > 0),
                    triangle_edge_is_top_left(x2, y2, x0, y0, area > 0),
                    end_x - start_x, &kx0, &kx1)) { kx0 = 1; kx1 = 0; }
            e0 += step_x0 * kx0; e1 += step_x1 * kx0; e2 += step_x2 * kx0;
            for (int x = start_x + kx0; x <= start_x + kx1; ++x) {
                const bool covered =
                    triangle_edge_inside(e0, x0, y0, x1, y1,
                                         area > 0, area > 0) &&
                    triangle_edge_inside(e1, x1, y1, x2, y2,
                                         area > 0, area > 0) &&
                    triangle_edge_inside(e2, x2, y2, x0, y0,
                                         area > 0, area > 0);
                if (covered) ++pixels;
                e0 += step_x0;
                e1 += step_x1;
                e2 += step_x2;
            }
            row_e0 += step_y0;
            row_e1 += step_y1;
            row_e2 += step_y2;
        }
    }
    if (pixels == 0u) return 0u;
    /* Same v2 raster baseline as flat triangles; color interpolation is
     * performed during the final raster commit, not charged as extra pixels. */
    return 5000u + (uint64_t)rows * 600u + pixels * 51u;
}

uint64_t psx_gpu_estimate_textured_triangle_cycles_x100(const PsxGpu *gpu,
                                                         bool gouraud,
                                                         bool semi_transparent)
{
    if (gpu && gpu->hw) return 100u;      /* triangles dessines par le PowerVR : inutile de compter les pixels */
    const unsigned i0 = 0u;
    const unsigned i1 = gouraud ? 3u : 2u;
    const unsigned i2 = gouraud ? 6u : 4u;
    const unsigned uv1_index = gouraud ? 4u : 3u;
    unsigned depth, setup, per_row, per_pixel;
    int x0, y0, x1, y1, x2, y2;
    int min_x, max_x, min_y, max_y;
    int start_x, end_x, start_y, end_y;
    int64_t area;
    uint64_t pixels = 0u;
    unsigned rows;
    if (!gpu || !gpu->initialized) return 0u;
    depth = (gpu->parameters[uv1_index] >> 23u) & 3u;
    if (depth == 3u) return 0u;

    /* PSX-SPX v2/SCPH-7001 reference coefficients. The current estimator
     * deliberately uses published cold-cache figures for flat textured
     * triangles (and the published cached figure for Gouraud texturing).
     * Runtime cache hit/miss telemetry is diagnostic only; it is not yet a
     * calibrated per-primitive timing correction. */
    if (gouraud) {
        setup = 29500u;
        per_row = 200u;
        per_pixel = 100u;
    } else if (depth == 0u) {
        setup = 17000u;
        per_row = 700u;
        per_pixel = 162u;
    } else if (depth == 1u) {
        setup = 42000u;
        per_row = 500u;
        per_pixel = 225u;
    } else {
        setup = semi_transparent ? 16500u : 13000u;
        per_row = semi_transparent ? 600u : 400u;
        per_pixel = semi_transparent ? 388u : 348u;
    }
    x0 = sign_extend_11(gpu->parameters[i0]) + gpu->draw_offset_x;
    y0 = sign_extend_11(gpu->parameters[i0] >> 16u) + gpu->draw_offset_y;
    x1 = sign_extend_11(gpu->parameters[i1]) + gpu->draw_offset_x;
    y1 = sign_extend_11(gpu->parameters[i1] >> 16u) + gpu->draw_offset_y;
    x2 = sign_extend_11(gpu->parameters[i2]) + gpu->draw_offset_x;
    y2 = sign_extend_11(gpu->parameters[i2] >> 16u) + gpu->draw_offset_y;
    min_x = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    max_x = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    min_y = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    max_y = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    area = triangle_edge(x0, y0, x1, y1, 2 * x2, 2 * y2);
    if (area == 0 || max_x < (int)gpu->draw_area_left ||
        max_y < (int)gpu->draw_area_top ||
        min_x > (int)gpu->draw_area_right ||
        min_y > (int)gpu->draw_area_bottom) return 0u;
    start_x = min_x < (int)gpu->draw_area_left ? (int)gpu->draw_area_left : min_x;
    end_x = max_x > (int)gpu->draw_area_right ? (int)gpu->draw_area_right : max_x;
    start_y = min_y < (int)gpu->draw_area_top ? (int)gpu->draw_area_top : min_y;
    end_y = max_y > (int)gpu->draw_area_bottom ? (int)gpu->draw_area_bottom : max_y;
    rows = (unsigned)(end_y - start_y + 1);
    {
        const int64_t step_x0 = 4LL * (y1 - y0);
        const int64_t step_x1 = 4LL * (y2 - y1);
        const int64_t step_x2 = 4LL * (y0 - y2);
        const int64_t step_y0 = -4LL * (x1 - x0);
        const int64_t step_y1 = -4LL * (x2 - x1);
        const int64_t step_y2 = -4LL * (x0 - x2);
        const int first_px2 = 2 * start_x + 1;
        const int first_py2 = 2 * start_y + 1;
        int64_t row_e0 = triangle_edge(x0, y0, x1, y1,
                                       first_px2, first_py2);
        int64_t row_e1 = triangle_edge(x1, y1, x2, y2,
                                       first_px2, first_py2);
        int64_t row_e2 = triangle_edge(x2, y2, x0, y0,
                                       first_px2, first_py2);
        for (int y = start_y; y <= end_y; ++y) {
            int64_t e0 = row_e0, e1 = row_e1, e2 = row_e2;
            int kx0, kx1;
            if (!triangle_row_span(e0, e1, e2, step_x0, step_x1, step_x2, area > 0,
                    triangle_edge_is_top_left(x0, y0, x1, y1, area > 0),
                    triangle_edge_is_top_left(x1, y1, x2, y2, area > 0),
                    triangle_edge_is_top_left(x2, y2, x0, y0, area > 0),
                    end_x - start_x, &kx0, &kx1)) { kx0 = 1; kx1 = 0; }
            e0 += step_x0 * kx0; e1 += step_x1 * kx0; e2 += step_x2 * kx0;
            for (int x = start_x + kx0; x <= start_x + kx1; ++x) {
                const bool covered =
                    triangle_edge_inside(e0, x0, y0, x1, y1,
                                         area > 0, area > 0) &&
                    triangle_edge_inside(e1, x1, y1, x2, y2,
                                         area > 0, area > 0) &&
                    triangle_edge_inside(e2, x2, y2, x0, y0,
                                         area > 0, area > 0);
                if (covered) ++pixels;
                e0 += step_x0;
                e1 += step_x1;
                e2 += step_x2;
            }
            row_e0 += step_y0;
            row_e1 += step_y1;
            row_e2 += step_y2;
        }
    }
    if (pixels == 0u) return 0u;
    /* 4/8bpp semi-transparency and Gouraud cold-cache costs are not
     * separately published; those combinations retain the closest measured
     * baseline and remain explicitly provisional. */
    return setup + (uint64_t)rows * per_row + pixels * per_pixel;
}

static void begin_image_transfer(PsxGpu *gpu, PsxGpuTransferMode mode)
{
    const uint32_t xy = gpu->parameters[0];
    const uint32_t wh = gpu->parameters[1];

    gpu->transfer_x = xy & 0x3ffu;
    gpu->transfer_y = (xy >> 16u) & 0x1ffu;
    gpu->transfer_width = transfer_extent(wh, 0x3ffu,
                                          PSX_GPU_VRAM_WIDTH);
    gpu->transfer_height = transfer_extent(wh >> 16u, 0x1ffu,
                                           PSX_GPU_VRAM_HEIGHT);
    gpu->transfer_column = gpu->transfer_row = 0u;
    gpu->transfer_pixel_index = 0u;
    gpu->transfer_pixel_count =
        (size_t)gpu->transfer_width * gpu->transfer_height;
    if (gpu->hw && mode == PSX_GPU_TRANSFER_CPU_TO_VRAM) psx_gpu_hw_covered(gpu, gpu->transfer_x, gpu->transfer_y, gpu->transfer_width, gpu->transfer_height);
    gpu->transfer_changed = false;
    gpu->transfer_mode = mode;
}

/* Signale les textures a refaire : au premier pixel different, puis a la fin de l'image. */
static void transfer_mark(PsxGpu *gpu)
{
    gpu->transfer_changed = true;
    if (gpu->hw) psx_gpu_hw_texture_dirty(gpu, gpu->transfer_x, gpu->transfer_y, gpu->transfer_width, gpu->transfer_height);
}

/* Image recue d'un bloc : copie ligne par ligne. Retourne le nombre de mots utilises. */
static uint32_t write_transfer_words(PsxGpu *gpu, const uint32_t *words, uint32_t count)
{
    const uint8_t *src = (const uint8_t *)words;
    size_t left = gpu->transfer_pixel_count - gpu->transfer_pixel_index;
    uint32_t used;
    if (left > (size_t)count * 2u) left = (size_t)count * 2u;
    used = (uint32_t)((left + 1u) / 2u);
    gpu->transfer_pixel_index += left;
    while (left != 0u) {
        const unsigned x = (gpu->transfer_x + gpu->transfer_column) % PSX_GPU_VRAM_WIDTH;
        const unsigned y = (gpu->transfer_y + gpu->transfer_row) % PSX_GPU_VRAM_HEIGHT;
        uint16_t *const dst = &gpu->vram[y * PSX_GPU_VRAM_WIDTH + x];
        size_t run = gpu->transfer_width - gpu->transfer_column;
        if (run > left) run = left;
        if (run > PSX_GPU_VRAM_WIDTH - x) run = PSX_GPU_VRAM_WIDTH - x;
        if (gpu->transfer_changed) memcpy(dst, src, run * 2u);
        else if (memcmp(dst, src, run * 2u) != 0) { transfer_mark(gpu); memcpy(dst, src, run * 2u); }
        src += run * 2u; left -= run;
        gpu->transfer_column += (unsigned)run;
        if (gpu->transfer_column >= gpu->transfer_width) { gpu->transfer_column = 0u; ++gpu->transfer_row; }
    }
    if (gpu->transfer_pixel_index >= gpu->transfer_pixel_count) {
        gpu->transfer_mode = PSX_GPU_TRANSFER_IDLE;
        if (gpu->transfer_changed) transfer_mark(gpu);
    }
    return used;
}

static void write_transfer_pixel(PsxGpu *gpu, uint16_t pixel)
{
    const unsigned x = (gpu->transfer_x + gpu->transfer_column) % PSX_GPU_VRAM_WIDTH;
    const unsigned y = (gpu->transfer_y + gpu->transfer_row) % PSX_GPU_VRAM_HEIGHT;
    ++gpu->transfer_pixel_index;
    if (++gpu->transfer_column >= gpu->transfer_width) { gpu->transfer_column = 0u; ++gpu->transfer_row; }

    {
        const size_t destination = (size_t)y * PSX_GPU_VRAM_WIDTH + x;
        const uint16_t background = gpu->vram[destination];
        if (!gpu->check_mask_bit || (background & 0x8000u) == 0u) {
            if (gpu->force_mask_bit)
                pixel |= 0x8000u;
            if (gpu->hw && !gpu->transfer_changed && pixel != background) transfer_mark(gpu);
            gpu->vram[destination] = pixel;
        }
    }
    if (gpu->transfer_pixel_index >= gpu->transfer_pixel_count) {
        gpu->transfer_mode = PSX_GPU_TRANSFER_IDLE;
        if (gpu->transfer_changed) transfer_mark(gpu);
    }
}

static void execute_vram_copy(PsxGpu *gpu)
{
    const uint32_t source = gpu->parameters[0];
    const uint32_t destination = gpu->parameters[1];
    const uint32_t size = gpu->parameters[2];
    const unsigned source_x = source & 0x3ffu;
    const unsigned source_y = (source >> 16u) & 0x1ffu;
    const unsigned destination_x = destination & 0x3ffu;
    const unsigned destination_y = (destination >> 16u) & 0x1ffu;
    const unsigned width = transfer_extent(size, 0x3ffu,
                                           PSX_GPU_VRAM_WIDTH);
    const unsigned height = transfer_extent(size >> 16u, 0x1ffu,
                                            PSX_GPU_VRAM_HEIGHT);
    uint16_t row[PSX_GPU_VRAM_WIDTH];
    unsigned row_step = 1u;
    if (gpu->hw) psx_gpu_hw_vram_dirty(gpu, destination_x, destination_y, width, height);
    unsigned row_index = 0u;

    /* Preserve source rows when the destination begins inside the source
     * rectangle below it, including rectangles that wrap at VRAM's edge. */
    {
        const unsigned vertical_offset =
            (destination_y + PSX_GPU_VRAM_HEIGHT - source_y) %
            PSX_GPU_VRAM_HEIGHT;
        if (vertical_offset != 0u && vertical_offset < height) {
            row_step = 0u;
            row_index = height - 1u;
        }
    }

    for (unsigned row_count = 0u; row_count < height; ++row_count) {
        const unsigned source_row =
            (source_y + row_index) % PSX_GPU_VRAM_HEIGHT;
        const unsigned destination_row =
            (destination_y + row_index) % PSX_GPU_VRAM_HEIGHT;

        if (!gpu->check_mask_bit && !gpu->force_mask_bit &&
            source_x + width <= PSX_GPU_VRAM_WIDTH &&
            destination_x + width <= PSX_GPU_VRAM_WIDTH) {
            /* chemin rapide : copie de ligne sans masque ni repli */
            memmove(&gpu->vram[destination_row * PSX_GPU_VRAM_WIDTH + destination_x],
                    &gpu->vram[source_row * PSX_GPU_VRAM_WIDTH + source_x],
                    (size_t)width * sizeof(uint16_t));
            if (row_step != 0u) ++row_index;
            else if (row_count + 1u < height) --row_index;
            continue;
        }
        for (unsigned column = 0u; column < width; ++column) {
            const unsigned source_column =
                (source_x + column) % PSX_GPU_VRAM_WIDTH;
            row[column] = gpu->vram[source_row * PSX_GPU_VRAM_WIDTH +
                                     source_column];
        }

        for (unsigned column = 0u; column < width; ++column) {
            const unsigned destination_column =
                (destination_x + column) % PSX_GPU_VRAM_WIDTH;
            const size_t index =
                (size_t)destination_row * PSX_GPU_VRAM_WIDTH +
                destination_column;
            const uint16_t background = gpu->vram[index];
            uint16_t pixel = row[column];

            if (gpu->check_mask_bit && (background & 0x8000u) != 0u)
                continue;
            if (gpu->force_mask_bit)
                pixel |= 0x8000u;
            gpu->vram[index] = pixel;
        }

        if (row_step != 0u)
            ++row_index;
        else if (row_count + 1u < height)
            --row_index;
    }
}

bool psx_gpu_init(PsxGpu *gpu, uint16_t *vram, size_t vram_pixels)
{
    if (!gpu || !vram ||
        vram_pixels != (size_t)PSX_GPU_VRAM_WIDTH * PSX_GPU_VRAM_HEIGHT)
        return false;
    memset(gpu, 0, sizeof(*gpu));
    gpu->vram = vram;
    gpu->vram_pixels = vram_pixels;
    memset(gpu->vram, 0, vram_pixels * sizeof(*gpu->vram));
    gpu->initialized = true;
    psx_gpu_reset(gpu);
    return true;
}

void psx_gpu_reset(PsxGpu *gpu)
{
    if (!gpu) return;
    gpu->gp0_fifo_read = 0u;
    gpu->gp0_fifo_write = 0u;
    gpu->gp0_fifo_count = 0u;
    invalidate_clut_cache(gpu);
    invalidate_texture_cache(gpu);
    gpu->texture_cache_hits = 0u;
    gpu->texture_cache_misses = 0u;
    gpu->texture_cache_last_draw_hits = 0u;
    gpu->texture_cache_last_draw_misses = 0u;
    gpu->gp0_fill_busy = false;
    gpu->gp0_copy_busy = false;
    gpu->gp0_rectangle_busy = false;
    gpu->gp0_triangle_busy = false;
    gpu->gp0_gouraud_triangle_busy = false;
    gpu->gp0_textured_triangle_busy = false;
    gpu->gp0_busy_cycles_x100 = 0u;
    gpu->gp0_fill_command = 0u;
    gpu->gp0_fill_xy = 0u;
    gpu->gp0_fill_wh = 0u;
    gpu->gp0_copy_source = 0u;
    gpu->gp0_copy_destination = 0u;
    gpu->gp0_copy_size = 0u;
    gpu->gp0_rectangle_command = 0u;
    gpu->gp0_rectangle_xy = 0u;
    gpu->gp0_rectangle_width = 0u;
    gpu->gp0_rectangle_height = 0u;
    gpu->gp0_triangle_command = 0u;
    memset(gpu->gp0_triangle_xy, 0, sizeof(gpu->gp0_triangle_xy));
    gpu->gp0_gouraud_triangle_command = 0u;
    memset(gpu->gp0_gouraud_triangle_parameters, 0,
           sizeof(gpu->gp0_gouraud_triangle_parameters));
    gpu->gp0_textured_triangle_command = 0u;
    memset(gpu->gp0_textured_triangle_parameters, 0,
           sizeof(gpu->gp0_textured_triangle_parameters));
    gpu->status = GPU_STATUS_RESET;
    gpu->dma_direction = 0u;
    gpu->command = 0u;
    gpu->parameters[0] = 0u;
    gpu->parameters[1] = 0u;
    gpu->parameters[2] = 0u;
    gpu->draw_area_left = 0u;
    gpu->draw_area_top = 0u;
    gpu->draw_area_right = PSX_GPU_VRAM_WIDTH - 1u;
    gpu->draw_area_bottom = PSX_GPU_VRAM_HEIGHT - 1u;
    gpu->draw_offset_x = 0;
    gpu->draw_offset_y = 0;
    gpu->draw_mode = 0u;
    gpu->force_mask_bit = false;
    gpu->check_mask_bit = false;
    gpu->texture_window_mask_x = 0u;
    gpu->texture_window_mask_y = 0u;
    gpu->texture_window_offset_x = 0u;
    gpu->texture_window_offset_y = 0u;
    gpu->parameter_count = 0u;
    gpu->parameter_expected = 0u;
    gpu->polyline_active = false;
    gpu->polyline_has_vertex = false;
    gpu->polyline_gouraud = false;
    gpu->polyline_expect_color = false;
    gpu->polyline_last_color = 0u;
    gpu->polyline_pending_color = 0u;
    gpu->polyline_last_xy = 0u;
    gpu->polyline_vertex_count = 0u;
    gpu->transfer_mode = PSX_GPU_TRANSFER_IDLE;
    gpu->transfer_x = 0u;
    gpu->transfer_y = 0u;
    gpu->transfer_width = 0u;
    gpu->transfer_height = 0u;
    gpu->transfer_column = gpu->transfer_row = 0u;
    gpu->transfer_pixel_index = 0u;
    gpu->transfer_pixel_count = 0u;
    gpu->display.start_x = 0u;
    gpu->display.start_y = 0u;
    gpu->display.horizontal_start = 0x200u;
    gpu->display.horizontal_end = 0xc00u;
    gpu->display.vertical_start = 0x10u;
    gpu->display.vertical_end = 0x100u;
    gpu->display.mode = 0u;
    ++gpu->display_mode_generation;
    gpu->display.disabled = true;
    gpu->display.field_odd = false;
    gpu->display.video_scanline = 0u;
    gpu->display.video_frame_counter = 0u;
    gpu->display.video_vblank = false;
}

bool psx_gpu_irq_output(const PsxGpu *gpu)
{
    return gpu && gpu->initialized &&
           (gpu->status & (1u << 24u)) != 0u;
}


/* Polygones a 4 sommets : dessines comme deux triangles (v0,v1,v2) et (v1,v2,v3), execution directe. */
static void execute_quad(PsxGpu *gpu, unsigned opcode)
{
    const uint32_t cmd = gpu->command;
    uint32_t p[12];
    memcpy(p, gpu->parameters, sizeof p > sizeof gpu->parameters ? sizeof gpu->parameters : sizeof p);
    if (opcode >= 0x28u && opcode <= 0x2bu) {                 /* plat */
        gpu->parameters[0] = p[0]; gpu->parameters[1] = p[1]; gpu->parameters[2] = p[2];
        execute_flat_triangle(gpu);
        gpu->parameters[0] = p[1]; gpu->parameters[1] = p[2]; gpu->parameters[2] = p[3];
        execute_flat_triangle(gpu);
    } else if (opcode >= 0x38u && opcode <= 0x3bu) {          /* Gouraud : XY0 C1 XY1 C2 XY2 C3 XY3 */
        gpu->parameters[0] = p[0]; gpu->parameters[1] = p[1]; gpu->parameters[2] = p[2];
        gpu->parameters[3] = p[3]; gpu->parameters[4] = p[4];
        execute_gouraud_triangle(gpu);
        gpu->command = (cmd & 0xff000000u) | (p[1] & 0xffffffu);      /* garder la semi-transparence */
        gpu->parameters[0] = p[2]; gpu->parameters[1] = p[3]; gpu->parameters[2] = p[4];
        gpu->parameters[3] = p[5]; gpu->parameters[4] = p[6];
        execute_gouraud_triangle(gpu);
    } else if (opcode >= 0x2cu && opcode <= 0x2fu) {          /* texture : XY0 UV0(clut) XY1 UV1(page) XY2 UV2 XY3 UV3 */
        const uint32_t clut = p[1] & 0xffff0000u, page = p[3] & 0xffff0000u;
        const bool mod = (opcode & 1u) == 0u, semi = (opcode & 2u) != 0u;
        gpu->parameters[0] = p[0]; gpu->parameters[1] = p[1]; gpu->parameters[2] = p[2];
        gpu->parameters[3] = p[3]; gpu->parameters[4] = p[4]; gpu->parameters[5] = p[5];
        execute_textured_triangle(gpu, mod, semi, false);
        gpu->parameters[0] = p[2]; gpu->parameters[1] = (p[3] & 0xffffu) | clut;
        gpu->parameters[2] = p[4]; gpu->parameters[3] = (p[5] & 0xffffu) | page;
        gpu->parameters[4] = p[6]; gpu->parameters[5] = p[7] & 0xffffu;
        execute_textured_triangle(gpu, mod, semi, false);
    } else {                                                  /* Gouraud + texture : XY0 UV0 C1 XY1 UV1 C2 XY2 UV2 C3 XY3 UV3 */
        const uint32_t clut = p[1] & 0xffff0000u, page = p[4] & 0xffff0000u;
        const bool mod = (opcode & 1u) == 0u, semi = (opcode & 2u) != 0u;
        for (unsigned i = 0u; i < 8u; ++i) gpu->parameters[i] = p[i];
        execute_textured_triangle(gpu, mod, semi, true);
        gpu->command = (cmd & 0xff000000u) | (p[2] & 0xffffffu);
        gpu->parameters[0] = p[3]; gpu->parameters[1] = (p[4] & 0xffffu) | clut; gpu->parameters[2] = p[5];
        gpu->parameters[3] = p[6]; gpu->parameters[4] = (p[7] & 0xffffu) | page; gpu->parameters[5] = p[8];
        gpu->parameters[6] = p[9]; gpu->parameters[7] = p[10] & 0xffffu;
        execute_textured_triangle(gpu, mod, semi, true);
    }
    gpu->command = cmd;
    memcpy(gpu->parameters, p, sizeof p > sizeof gpu->parameters ? sizeof gpu->parameters : sizeof p);
}

/* Le GPU ne decode pas tous les bits de l'octet de commande : 0x23 dessine comme 0x22, 0x62 comme 0x60, 0x9f comme 0x80...
 * On ramene chaque commande a celle de sa famille ; oublier une variante decalerait tout le flux de mots qui suit. */
static unsigned gp0_canonical_opcode(unsigned op)
{
    switch (op >> 5u) {
    case 1u: return (op & 4u) != 0u ? op : (op & ~1u);                  /* polygones : le bit 0 ne concerne que les textures */
    case 2u: return (op & 8u) != 0u ? op : (op & 0x50u);                /* lignes */
    case 3u: return (op & 4u) != 0u ? op : (op & 0x78u);                /* rectangles */
    case 4u: return 0x80u;
    case 5u: return 0xa0u;
    case 6u: return 0xc0u;
    default: return op;
    }
}

static bool gpu_consume_gp0_word(PsxGpu *gpu, uint32_t value)
{
    if (!gpu || !gpu->initialized) return false;

    if (gpu->transfer_mode == PSX_GPU_TRANSFER_CPU_TO_VRAM) {
        write_transfer_pixel(gpu, (uint16_t)value);
        if (gpu->transfer_mode == PSX_GPU_TRANSFER_CPU_TO_VRAM)
            write_transfer_pixel(gpu, (uint16_t)(value >> 16u));
        return true;
    }

    /* Variable-length GP0 polylines are streamed until the PS1 end marker.
     * Flat format: XY0, XY1, XY2...; Gouraud format: XY0, RGB1, XY1...
     */
    if (gpu->polyline_active) {
        if (gpu->polyline_gouraud) {
            if (gpu->polyline_expect_color) {
                if ((value & 0xf000f000u) == 0x50005000u) {
                    gpu->polyline_active = false;
                    gpu->polyline_has_vertex = false;
                    gpu->polyline_expect_color = false;
                    gpu->polyline_vertex_count = 0u;
                    return true;
                }
                gpu->polyline_pending_color = value;
                gpu->polyline_expect_color = false;
                return true;
            }
            if (!gpu->polyline_has_vertex) {
                gpu->polyline_last_xy = value;
                gpu->polyline_last_color = gpu->command;
                gpu->polyline_has_vertex = true;
                gpu->polyline_expect_color = true;
                gpu->polyline_vertex_count = 1u;
                return true;
            }
            if (gpu->polyline_vertex_count < 4096u) {
                const uint32_t saved_command = gpu->command;
                gpu->parameters[0] = gpu->polyline_last_xy;
                gpu->parameters[1] = gpu->polyline_pending_color;
                gpu->parameters[2] = value;
                gpu->command = (saved_command & 0xff000000u) | (gpu->polyline_last_color & 0xffffffu);
                execute_gouraud_line(gpu);
                gpu->command = saved_command;
                ++gpu->polyline_vertex_count;
            }
            gpu->polyline_last_xy = value;
            gpu->polyline_last_color = gpu->polyline_pending_color;
            gpu->polyline_expect_color = true;
            return true;
        }
        if (value == 0x50005000u) {
            gpu->polyline_active = false;
            gpu->polyline_has_vertex = false;
            gpu->polyline_vertex_count = 0u;
            return true;
        }
        if (!gpu->polyline_has_vertex) {
            gpu->polyline_last_xy = value;
            gpu->polyline_has_vertex = true;
            gpu->polyline_vertex_count = 1u;
            return true;
        }
        if (gpu->polyline_vertex_count < 4096u) {
            gpu->parameters[0] = gpu->polyline_last_xy;
            gpu->parameters[1] = value;
            execute_flat_line(gpu);
            ++gpu->polyline_vertex_count;
        }
        gpu->polyline_last_xy = value;
        return true;
    }

    if (gpu->parameter_expected != 0u) {
        gpu->parameters[gpu->parameter_count++] = value;
        if (gpu->parameter_count == gpu->parameter_expected) {
            const unsigned opcode = gp0_canonical_opcode(gpu->command >> 24u);
            if (opcode == 0x02u) {
                const uint32_t xy = gpu->parameters[0];
                const uint32_t wh = gpu->parameters[1];
                const unsigned x = xy & 0x3ffu;
                const unsigned y = (xy >> 16u) & 0x1ffu;
                const unsigned width = ((wh & 0x3ffu) + 15u) & ~15u;
                const unsigned height = (wh >> 16u) & 0x1ffu;
                if (!gpu->gp0_servicing_fifo) {
                    /* Preserve the legacy direct-device API used by isolated
                     * tests and internal callers; only staged FIFO execution
                     * participates in the timed busy pipeline. */
                    execute_fill_rectangle(gpu, gpu->command, xy, wh);
                } else {
                    gpu->gp0_fill_command = gpu->command;
                    gpu->gp0_fill_xy = xy;
                    gpu->gp0_fill_wh = wh;
                    gpu->gp0_busy_cycles_x100 =
                        psx_gpu_estimate_fill_cycles_x100(
                            x, y, wh & 0x3ffu, height);
                    gpu->gp0_fill_busy = gpu->gp0_busy_cycles_x100 != 0u;
                    if (!gpu->gp0_fill_busy)
                        execute_fill_rectangle(gpu, gpu->command, xy, wh);
                }
                (void)width;
            }
            else if (opcode == 0x60u || opcode == 0x68u ||
                     opcode == 0x70u || opcode == 0x78u) {
                unsigned width = 1u;
                unsigned height = 1u;
                const uint32_t xy = gpu->parameters[0];
                if (opcode == 0x60u) {
                    const uint32_t wh = gpu->parameters[1];
                    width = wh & 0x3ffu;
                    height = (wh >> 16u) & 0x1ffu;
                } else if (opcode == 0x70u) {
                    width = 8u; height = 8u;
                } else if (opcode == 0x78u) {
                    width = 16u; height = 16u;
                }
                if (!gpu->gp0_servicing_fifo) {
                    execute_rectangle(gpu, width, height);
                } else {
                    const uint64_t cost =
                        psx_gpu_estimate_flat_rectangle_cycles_x100(
                            gpu, xy, width, height);
                    if (cost != 0u) {
                        gpu->gp0_rectangle_command = gpu->command;
                        gpu->gp0_rectangle_xy = xy;
                        gpu->gp0_rectangle_width = width;
                        gpu->gp0_rectangle_height = height;
                        gpu->gp0_busy_cycles_x100 = cost;
                        gpu->gp0_rectangle_busy = true;
                    } else {
                        execute_rectangle(gpu, width, height);
                    }
                }
            }
            else if (opcode >= 0x64u && opcode <= 0x67u)
                execute_variable_textured_rectangle(
                    gpu, (opcode & 1u) == 0u, (opcode & 2u) != 0u);
            else if (opcode >= 0x6cu && opcode <= 0x6fu)
                execute_textured_rectangle(
                    gpu, 1u, 1u, (opcode & 1u) == 0u,
                    (opcode & 2u) != 0u);
            else if (opcode >= 0x74u && opcode <= 0x77u)
                execute_textured_rectangle(
                    gpu, 8u, 8u, (opcode & 1u) == 0u,
                    (opcode & 2u) != 0u);
            else if (opcode >= 0x7cu && opcode <= 0x7fu)
                execute_textured_rectangle(
                    gpu, 16u, 16u, (opcode & 1u) == 0u,
                    (opcode & 2u) != 0u);
            else if (opcode == 0x80u) {
                if (!gpu->gp0_servicing_fifo) {
                    execute_vram_copy(gpu);
                } else {
                    gpu->gp0_copy_source = gpu->parameters[0];
                    gpu->gp0_copy_destination = gpu->parameters[1];
                    gpu->gp0_copy_size = gpu->parameters[2];
                    gpu->gp0_busy_cycles_x100 =
                        psx_gpu_estimate_vram_copy_cycles_x100(
                            gpu->gp0_copy_size & 0x3ffu,
                            (gpu->gp0_copy_size >> 16u) & 0x1ffu);
                    gpu->gp0_copy_busy =
                        gpu->gp0_busy_cycles_x100 != 0u;
                    if (!gpu->gp0_copy_busy)
                        execute_vram_copy(gpu);
                }
            }
            else if (opcode == 0xa0u)
                begin_image_transfer(gpu, PSX_GPU_TRANSFER_CPU_TO_VRAM);
            else if (opcode == 0xc0u)
                begin_image_transfer(gpu, PSX_GPU_TRANSFER_VRAM_TO_CPU);
            else if ((opcode >= 0x28u && opcode <= 0x2fu) ||
                     (opcode >= 0x38u && opcode <= 0x3fu))
                execute_quad(gpu, opcode);
            else if (opcode == 0x20u || opcode == 0x22u) {
                if (!gpu->gp0_servicing_fifo) {
                    execute_flat_triangle(gpu);
                } else {
                    const uint64_t cost =
                        psx_gpu_estimate_flat_triangle_cycles_x100(gpu);
                    if (cost != 0u) {
                        gpu->gp0_triangle_command = gpu->command;
                        gpu->gp0_triangle_xy[0] = gpu->parameters[0];
                        gpu->gp0_triangle_xy[1] = gpu->parameters[1];
                        gpu->gp0_triangle_xy[2] = gpu->parameters[2];
                        gpu->gp0_busy_cycles_x100 = cost;
                        gpu->gp0_triangle_busy = true;
                    } else {
                        execute_flat_triangle(gpu);
                    }
                }
            }
            else if (opcode == 0x40u)
                execute_flat_line(gpu);
            else if (opcode == 0x50u)
                execute_gouraud_line(gpu);
            else if (opcode == 0x30u || opcode == 0x32u) {
                if (!gpu->gp0_servicing_fifo) {
                    execute_gouraud_triangle(gpu);
                } else {
                    const uint64_t cost =
                        psx_gpu_estimate_gouraud_triangle_cycles_x100(gpu);
                    if (cost != 0u) {
                        gpu->gp0_gouraud_triangle_command = gpu->command;
                        memcpy(gpu->gp0_gouraud_triangle_parameters,
                               gpu->parameters,
                               sizeof(gpu->gp0_gouraud_triangle_parameters));
                        gpu->gp0_busy_cycles_x100 = cost;
                        gpu->gp0_gouraud_triangle_busy = true;
                    } else {
                        execute_gouraud_triangle(gpu);
                    }
                }
            }
            else if ((opcode >= 0x24u && opcode <= 0x27u) ||
                     (opcode >= 0x34u && opcode <= 0x37u)) {
                const bool gouraud = (opcode & 0x10u) != 0u;
                if (!gpu->gp0_servicing_fifo) {
                    execute_textured_triangle(
                        gpu, (opcode & 1u) == 0u,
                        (opcode & 2u) != 0u, gouraud);
                } else {
                    const uint64_t cost =
                        psx_gpu_estimate_textured_triangle_cycles_x100(
                            gpu, gouraud, (opcode & 2u) != 0u);
                    if (cost != 0u) {
                        gpu->gp0_textured_triangle_command = gpu->command;
                        memcpy(gpu->gp0_textured_triangle_parameters,
                               gpu->parameters,
                               sizeof(gpu->gp0_textured_triangle_parameters));
                        gpu->gp0_busy_cycles_x100 = cost;
                        gpu->gp0_textured_triangle_busy = true;
                    } else {
                        execute_textured_triangle(
                            gpu, (opcode & 1u) == 0u,
                            (opcode & 2u) != 0u, gouraud);
                    }
                }
            }
            gpu->parameter_count = 0u;
            gpu->parameter_expected = 0u;
        }
        return true;
    }

    gpu->command = value;
    switch (gp0_canonical_opcode(value >> 24u)) {
    case 0x01u: /* GP0(01h): clear texture and CLUT caches. */
        invalidate_clut_cache(gpu);
        invalidate_texture_cache(gpu);
        break;
    case 0x1fu: /* GP0(1Fh): request GPU interrupt (IRQ1). */
        gpu->status |= 1u << 24u;
        break;
    case 0xe1u: /* Draw mode / texture page state. */
        gpu->draw_mode = value & 0x7ffu;
        break;
    case 0xe2u: /* Texture window mask and offset. */
        gpu->texture_window_mask_x = value & 0x1fu;
        gpu->texture_window_mask_y = (value >> 5u) & 0x1fu;
        gpu->texture_window_offset_x = (value >> 10u) & 0x1fu;
        gpu->texture_window_offset_y = (value >> 15u) & 0x1fu;
        break;
    case 0xe3u: /* Drawing area top-left. */
        gpu->draw_area_left = value & 0x3ffu;
        gpu->draw_area_top = (value >> 10u) & 0x1ffu;
        if (gpu->hw) psx_gpu_hw_area_changed(gpu);
        break;
    case 0xe4u: /* Drawing area bottom-right. */
        gpu->draw_area_right = value & 0x3ffu;
        gpu->draw_area_bottom = (value >> 10u) & 0x1ffu;
        if (gpu->hw) psx_gpu_hw_area_changed(gpu);
        break;
    case 0xe5u: /* Drawing offset, signed 11-bit coordinates. */
        gpu->draw_offset_x = sign_extend_11(value);
        gpu->draw_offset_y = sign_extend_11(value >> 11u);
        if (gpu->hw) psx_gpu_hw_area_changed(gpu);
        break;
    case 0xe6u: /* Set/check destination mask bit. */
        gpu->force_mask_bit = (value & 1u) != 0u;
        gpu->check_mask_bit = (value & 2u) != 0u;
        break;
    case 0x64u: /* Variable-size textured rectangle family */
    case 0x65u:
    case 0x66u:
    case 0x67u:
        gpu->parameter_expected = 3u;
        gpu->parameter_count = 0u;
        break;
    case 0x6cu: /* 1x1 textured rectangle family */
    case 0x6du:
    case 0x6eu:
    case 0x6fu:
    case 0x74u: /* Fixed-size 8x8 textured rectangle family */
    case 0x75u:
    case 0x76u:
    case 0x77u:
    case 0x7cu: /* Fixed-size 16x16 textured rectangle family */
    case 0x7du:
    case 0x7eu:
    case 0x7fu:
        gpu->parameter_expected = 2u;
        gpu->parameter_count = 0u;
        break;
    case 0x60u: /* Variable-size monochrome rectangle */
        gpu->parameter_expected = 2u;
        gpu->parameter_count = 0u;
        break;
    case 0x68u: /* 1x1 monochrome rectangle */
        gpu->parameter_expected = 1u;
        gpu->parameter_count = 0u;
        break;
    case 0x70u: /* 8x8 monochrome rectangle */
    case 0x78u: /* 16x16 monochrome rectangle */
        gpu->parameter_expected = 1u;
        gpu->parameter_count = 0u;
        break;
    case 0x20u: /* Flat-shaded triangle */
    case 0x22u: /* idem, semi-transparent */
        gpu->parameter_expected = 3u;
        gpu->parameter_count = 0u;
        break;
    case 0x48u: case 0x49u: case 0x4au: case 0x4bu:
    case 0x4cu: case 0x4du: case 0x4eu: case 0x4fu:
    case 0x58u: case 0x59u: case 0x5au: case 0x5bu:
    case 0x5cu: case 0x5du: case 0x5eu: case 0x5fu:
        gpu->polyline_active = true;
        gpu->polyline_has_vertex = false;
        gpu->polyline_gouraud = (value & (1u << 28u)) != 0u;
        gpu->polyline_expect_color = false;
        gpu->polyline_last_color = value;
        gpu->polyline_pending_color = 0u;
        gpu->polyline_vertex_count = 0u;
        gpu->parameter_count = 0u;
        gpu->parameter_expected = 0u;
        break;
    case 0x40u: /* Flat-shaded line segment */
        gpu->parameter_expected = 2u;
        gpu->parameter_count = 0u;
        break;
    case 0x50u: /* Gouraud-shaded line segment */
        gpu->parameter_expected = 3u;
        gpu->parameter_count = 0u;
        break;
    case 0x30u: /* Gouraud-shaded triangle */
    case 0x32u:
        gpu->parameter_expected = 5u;
        gpu->parameter_count = 0u;
        break;
    case 0x24u: /* Modulated textured triangle */
    case 0x25u: /* Raw textured triangle */
    case 0x26u: /* Modulated semi-transparent textured triangle */
    case 0x27u: /* Raw semi-transparent textured triangle */
        gpu->parameter_expected = 6u;
        gpu->parameter_count = 0u;
        break;
    case 0x34u: /* Gouraud-shaded modulated textured triangle */
    case 0x35u: /* Gouraud-shaded raw textured triangle */
    case 0x36u: /* Gouraud-shaded modulated semi-transparent textured triangle */
    case 0x37u: /* Gouraud-shaded raw semi-transparent textured triangle */
        gpu->parameter_expected = 8u;
        gpu->parameter_count = 0u;
        break;
    case 0x28u: case 0x29u: case 0x2au: case 0x2bu: /* Flat quad : 4 XY */
        gpu->parameter_expected = 4u;
        gpu->parameter_count = 0u;
        break;
    case 0x2cu: case 0x2du: case 0x2eu: case 0x2fu: /* Textured quad : 4 x (XY, UV) */
        gpu->parameter_expected = 8u;
        gpu->parameter_count = 0u;
        break;
    case 0x38u: case 0x39u: case 0x3au: case 0x3bu: /* Gouraud quad : XY0, (C,XY) x3 */
        gpu->parameter_expected = 7u;
        gpu->parameter_count = 0u;
        break;
    case 0x3cu: case 0x3du: case 0x3eu: case 0x3fu: /* Gouraud textured quad */
        gpu->parameter_expected = 11u;
        gpu->parameter_count = 0u;
        break;
    case 0x02u: /* Fill rectangle */
        gpu->parameter_expected = 2u;
        gpu->parameter_count = 0u;
        break;
    case 0x80u: /* Copy rectangle from VRAM to VRAM */
        gpu->parameter_expected = 3u;
        gpu->parameter_count = 0u;
        break;
    case 0xa0u: /* Copy image from CPU to VRAM */
    case 0xc0u: /* Copy image from VRAM to CPU */
        gpu->parameter_expected = 2u;
        gpu->parameter_count = 0u;
        break;
    default:
        break;
    }
    return true;
}

bool psx_gpu_gp0_write(PsxGpu *gpu, uint32_t value)
{
    /* Keep the public write path behavior unchanged while isolating the
     * parser/consumer for the upcoming bounded GP0 FIFO. */
    return gpu_consume_gp0_word(gpu, value);
}

bool psx_gpu_gp0_enqueue(PsxGpu *gpu, uint32_t value)
{
    if (!gpu || !gpu->initialized ||
        gpu->gp0_fifo_count >=
            sizeof(gpu->gp0_fifo) / sizeof(gpu->gp0_fifo[0]))
        return false;

    gpu->gp0_fifo[gpu->gp0_fifo_write] = value;
    gpu->gp0_fifo_write =
        (gpu->gp0_fifo_write + 1u) %
        (unsigned)(sizeof(gpu->gp0_fifo) / sizeof(gpu->gp0_fifo[0]));
    ++gpu->gp0_fifo_count;
    return true;
}

bool psx_gpu_gp0_service(PsxGpu *gpu, size_t max_words, size_t *serviced)
{
    size_t count = 0u;

    if (!gpu || !gpu->initialized || !serviced) return false;

    while (count < max_words && gpu->gp0_fifo_count != 0u &&
           !gpu->gp0_fill_busy && !gpu->gp0_copy_busy &&
           !gpu->gp0_rectangle_busy && !gpu->gp0_triangle_busy &&
           !gpu->gp0_gouraud_triangle_busy &&
           !gpu->gp0_textured_triangle_busy) {
        const uint32_t value = gpu->gp0_fifo[gpu->gp0_fifo_read];
        gpu->gp0_servicing_fifo = true;
        if (!gpu_consume_gp0_word(gpu, value)) {
            gpu->gp0_servicing_fifo = false;
            *serviced = count;
            return false;
        }
        gpu->gp0_servicing_fifo = false;
        gpu->gp0_fifo_read =
            (gpu->gp0_fifo_read + 1u) %
            (unsigned)(sizeof(gpu->gp0_fifo) / sizeof(gpu->gp0_fifo[0]));
        --gpu->gp0_fifo_count;
        ++count;
    }

    *serviced = count;
    return true;
}

bool psx_gpu_gp0_direct(PsxGpu *gpu, const uint32_t *words, uint32_t count)
{
    static const uint8_t length[8] = { 4u, 7u, 5u, 9u, 6u, 9u, 8u, 12u };          /* selon les bits texture, quad, Gouraud */
    if (!gpu || !gpu->initialized) return false;
    /* Cas de loin le plus frequent : un paquet fait seulement de polygones, alors que rien n'est en cours et que le tampon vise est connu. */
    if (gpu->hw && gpu->hw->cur_valid && gpu->hw->cur >= 0 && gpu->gp0_fifo_count == 0u && gpu->parameter_expected == 0u && !gpu->polyline_active &&
        gpu->transfer_mode != PSX_GPU_TRANSFER_CPU_TO_VRAM && !gpu->gp0_fill_busy && !gpu->gp0_copy_busy && !gpu->gp0_rectangle_busy &&
        !gpu->gp0_triangle_busy && !gpu->gp0_gouraud_triangle_busy && !gpu->gp0_textured_triangle_busy) {
        while (count != 0u && (*words >> 29u) == 1u) {
            const uint32_t size = length[(*words >> 26u) & 7u];
            if (count < size || !psx_gpu_hw_poly(gpu, words)) break;
            words += size; count -= size;
        }
        if (count == 0u) return true;
    }
    for (unsigned guard = 0u; guard < 64u; ++guard) {            /* terminer d'abord ce qui est en cours, dans l'ordre */
        size_t serviced = 0u;
        if (!psx_gpu_advance_cycles_x100(gpu, (uint64_t)1u << 40)) return false;
        if (gpu->gp0_fifo_count == 0u) break;
        if (!psx_gpu_gp0_service(gpu, 4096u, &serviced)) return false;
    }
    while (count != 0u) {
        if (gpu->transfer_mode == PSX_GPU_TRANSFER_CPU_TO_VRAM && !gpu->check_mask_bit && !gpu->force_mask_bit) {
            const uint32_t used = write_transfer_words(gpu, words, count);
            words += used; count -= used;
            continue;
        }
        /* polygone entier : directement vers la liste du PowerVR */
        if (gpu->hw && (*words >> 29u) == 1u && gpu->parameter_expected == 0u && !gpu->polyline_active && gpu->transfer_mode != PSX_GPU_TRANSFER_CPU_TO_VRAM) {
            const uint32_t size = length[(*words >> 26u) & 7u];
            if (count >= size && psx_gpu_hw_capture(gpu) && psx_gpu_hw_poly(gpu, words)) { words += size; count -= size; continue; }
        }
        /* parametres d'une commande : copie groupee, seul le dernier mot declenche l'execution */
        if (gpu->transfer_mode != PSX_GPU_TRANSFER_CPU_TO_VRAM && !gpu->polyline_active &&
            gpu->parameter_expected > gpu->parameter_count + 1u) {
            uint32_t n = gpu->parameter_expected - gpu->parameter_count - 1u;
            if (n > count) n = count;
            for (uint32_t i = 0u; i < n; ++i) gpu->parameters[gpu->parameter_count++] = *words++;
            count -= n;
            continue;
        }
        if (!gpu_consume_gp0_word(gpu, *words++)) return false;
        --count;
    }
    return true;
}

size_t psx_gpu_gp0_pending(const PsxGpu *gpu)
{
    return gpu && gpu->initialized ? gpu->gp0_fifo_count : 0u;
}

bool psx_gpu_advance_cycles_x100(PsxGpu *gpu, uint64_t elapsed_cycles_x100)
{
    if (!gpu || !gpu->initialized) return false;
    if ((!gpu->gp0_fill_busy && !gpu->gp0_copy_busy &&
         !gpu->gp0_rectangle_busy && !gpu->gp0_triangle_busy &&
         !gpu->gp0_gouraud_triangle_busy &&
         !gpu->gp0_textured_triangle_busy) ||
        elapsed_cycles_x100 == 0u)
        return true;
    if (elapsed_cycles_x100 < gpu->gp0_busy_cycles_x100) {
        gpu->gp0_busy_cycles_x100 -= elapsed_cycles_x100;
        return true;
    }

    gpu->gp0_busy_cycles_x100 = 0u;
    if (gpu->gp0_fill_busy) {
        gpu->gp0_fill_busy = false;
        execute_fill_rectangle(gpu, gpu->gp0_fill_command,
                               gpu->gp0_fill_xy, gpu->gp0_fill_wh);
    } else if (gpu->gp0_copy_busy) {
        gpu->gp0_copy_busy = false;
        gpu->parameters[0] = gpu->gp0_copy_source;
        gpu->parameters[1] = gpu->gp0_copy_destination;
        gpu->parameters[2] = gpu->gp0_copy_size;
        execute_vram_copy(gpu);
    } else if (gpu->gp0_rectangle_busy) {
        gpu->gp0_rectangle_busy = false;
        gpu->command = gpu->gp0_rectangle_command;
        gpu->parameters[0] = gpu->gp0_rectangle_xy;
        execute_rectangle(gpu, gpu->gp0_rectangle_width,
                          gpu->gp0_rectangle_height);
    } else if (gpu->gp0_triangle_busy) {
        gpu->gp0_triangle_busy = false;
        gpu->command = gpu->gp0_triangle_command;
        gpu->parameters[0] = gpu->gp0_triangle_xy[0];
        gpu->parameters[1] = gpu->gp0_triangle_xy[1];
        gpu->parameters[2] = gpu->gp0_triangle_xy[2];
        execute_flat_triangle(gpu);
    } else if (gpu->gp0_gouraud_triangle_busy) {
        gpu->gp0_gouraud_triangle_busy = false;
        gpu->command = gpu->gp0_gouraud_triangle_command;
        memcpy(gpu->parameters, gpu->gp0_gouraud_triangle_parameters,
               sizeof(gpu->gp0_gouraud_triangle_parameters));
        execute_gouraud_triangle(gpu);
    } else {
        const unsigned opcode = gpu->gp0_textured_triangle_command >> 24u;
        const bool gouraud = (opcode & 0x10u) != 0u;
        gpu->gp0_textured_triangle_busy = false;
        gpu->command = gpu->gp0_textured_triangle_command;
        memcpy(gpu->parameters, gpu->gp0_textured_triangle_parameters,
               sizeof(gpu->gp0_textured_triangle_parameters));
        {
            const uint64_t hits_before = gpu->texture_cache_hits;
            const uint64_t misses_before = gpu->texture_cache_misses;
            execute_textured_triangle(gpu, (opcode & 1u) == 0u,
                                      (opcode & 2u) != 0u, gouraud);
            gpu->texture_cache_last_draw_hits =
                gpu->texture_cache_hits - hits_before;
            gpu->texture_cache_last_draw_misses =
                gpu->texture_cache_misses - misses_before;
        }
    }
    return true;
}

bool psx_gpu_gp1_write(PsxGpu *gpu, uint32_t value)
{
    if (!gpu || !gpu->initialized) return false;
    switch (value >> 24u) {
    case 0x00u: /* GP1(00h): GPU reset. */
        psx_gpu_reset(gpu);
        break;
    case 0x02u: /* GP1(02h): acknowledge and clear GPU IRQ. */
        gpu->status &= ~(1u << 24u);
        break;
    case 0x04u: /* GP1(04h): DMA direction / data request mode. */
        gpu->dma_direction = value & 3u;
        break;
    case 0x03u: /* GP1(03h): display enable / disable. */
        gpu->display.disabled = (value & 1u) != 0u;
        if (gpu->display.disabled) gpu->status |= 1u << 23u;
        else gpu->status &= ~(1u << 23u);
        break;
    case 0x05u: /* GP1(05h): display VRAM start. */
        {
            gpu->display.start_x = value & 0x3feu;
            gpu->display.start_y = (value >> 10u) & 0x1ffu;
            if (gpu->hw) psx_gpu_hw_display_changed(gpu);
        }
        break;
    case 0x06u: /* GP1(06h): horizontal display range. */
        gpu->display.horizontal_start = value & 0xfffu;
        gpu->display.horizontal_end = (value >> 12u) & 0xfffu;
        break;
    case 0x07u: /* GP1(07h): vertical display range. */
        gpu->display.vertical_start = value & 0x3ffu;
        gpu->display.vertical_end = (value >> 10u) & 0x3ffu;
        if (gpu->hw) psx_gpu_hw_display_changed(gpu);
        break;
    case 0x08u: /* GP1(08h): display mode and GPUSTAT mirrors. */
        gpu->display.mode = value & 0xffu;
        if (gpu->hw) psx_gpu_hw_display_changed(gpu);
        ++gpu->display_mode_generation;
        gpu->status &= ~((0x7fu << 16u) | (1u << 14u));
        gpu->status |= ((gpu->display.mode & 0x40u) << 10u) |
                       ((gpu->display.mode & 0x3fu) << 17u) |
                       ((gpu->display.mode & 0x80u) << 7u);
        /* A mode change starts a deterministic even field. The frontend
         * advances it when its video timing reaches the next field.
         */
        gpu->display.field_odd = false;
        gpu->status &= ~(1u << 31u);
        gpu->display.video_scanline = 0u;
        gpu->display.video_frame_counter = 0u;
        gpu->display.video_vblank = false;
        gpu->status &= ~(1u << 10u);
        break;
    case 0x01u: /* GP1(01h): reset command buffer and pending transfer. */
        invalidate_clut_cache(gpu);
        gpu->command = 0u;
        gpu->parameter_count = 0u;
        gpu->parameter_expected = 0u;
        gpu->polyline_active = false;
        gpu->polyline_has_vertex = false;
        gpu->polyline_gouraud = false;
        gpu->polyline_expect_color = false;
        gpu->polyline_vertex_count = 0u;
        gpu->transfer_mode = PSX_GPU_TRANSFER_IDLE;
        gpu->transfer_column = gpu->transfer_row = 0u;
    gpu->transfer_pixel_index = 0u;
        gpu->transfer_pixel_count = 0u;
        break;
    default:
        /* Unsupported display/DMA control commands are intentionally inert. */
        break;
    }
    return true;
}

bool psx_gpu_read_data(PsxGpu *gpu, uint32_t *value)
{
    uint16_t low = 0u;
    uint16_t high = 0u;

    if (!gpu || !gpu->initialized || !value) return false;
    if (gpu->transfer_mode == PSX_GPU_TRANSFER_VRAM_TO_CPU) {
        const size_t low_index = gpu->transfer_pixel_index++;
        const unsigned low_x = (gpu->transfer_x +
            (unsigned)(low_index % gpu->transfer_width)) %
            PSX_GPU_VRAM_WIDTH;
        const unsigned low_y = (gpu->transfer_y +
            (unsigned)(low_index / gpu->transfer_width)) %
            PSX_GPU_VRAM_HEIGHT;
        low = gpu->vram[low_y * PSX_GPU_VRAM_WIDTH + low_x];

        if (gpu->transfer_pixel_index < gpu->transfer_pixel_count) {
            const size_t high_index = gpu->transfer_pixel_index++;
            const unsigned high_x = (gpu->transfer_x +
                (unsigned)(high_index % gpu->transfer_width)) %
                PSX_GPU_VRAM_WIDTH;
            const unsigned high_y = (gpu->transfer_y +
                (unsigned)(high_index / gpu->transfer_width)) %
                PSX_GPU_VRAM_HEIGHT;
            high = gpu->vram[high_y * PSX_GPU_VRAM_WIDTH + high_x];
        }

        if (gpu->transfer_pixel_index >= gpu->transfer_pixel_count)
            gpu->transfer_mode = PSX_GPU_TRANSFER_IDLE;
    }
    *value = (uint32_t)low | ((uint32_t)high << 16u);
    return true;
}

bool psx_gpu_read_status(const PsxGpu *gpu, uint32_t *value)
{
    uint32_t status;
    bool can_receive_command;
    bool can_receive_dma_block;
    bool can_send_vram;
    bool dma_request;

    if (!gpu || !gpu->initialized || !value) return false;

    status = gpu->status & ~((1u << 25u) | (7u << 26u) |
                             (3u << 29u));
    can_receive_command =
        !gpu->gp0_fill_busy && !gpu->gp0_copy_busy &&
        !gpu->gp0_rectangle_busy && !gpu->gp0_triangle_busy &&
        !gpu->gp0_gouraud_triangle_busy &&
        !gpu->gp0_textured_triangle_busy && psx_gpu_gp0_pending(gpu) < PSX_GPU_GP0_FIFO_CAPACITY &&
        gpu->parameter_expected == 0u &&
        gpu->transfer_mode == PSX_GPU_TRANSFER_IDLE;
    /* During A0h image upload, GP0 is occupied by pixel data rather than
     * commands, but DMA is explicitly allowed to feed the image stream. */
    can_receive_dma_block =
        !gpu->gp0_fill_busy && !gpu->gp0_copy_busy &&
        !gpu->gp0_rectangle_busy && !gpu->gp0_triangle_busy &&
        !gpu->gp0_gouraud_triangle_busy &&
        !gpu->gp0_textured_triangle_busy && psx_gpu_gp0_pending(gpu) < PSX_GPU_GP0_FIFO_CAPACITY &&
        (can_receive_command ||
         gpu->transfer_mode == PSX_GPU_TRANSFER_CPU_TO_VRAM);
    can_send_vram =
        gpu->transfer_mode == PSX_GPU_TRANSFER_VRAM_TO_CPU &&
        gpu->transfer_pixel_index < gpu->transfer_pixel_count;

    if (can_receive_command) status |= 1u << 26u;
    if (can_send_vram) status |= 1u << 27u;
    if (can_receive_dma_block) status |= 1u << 28u;
    status |= (gpu->dma_direction & 3u) << 29u;

    switch (gpu->dma_direction & 3u) {
    case 1u: /* FIFO: request while GP0 has room. */
        dma_request =
            psx_gpu_gp0_pending(gpu) < PSX_GPU_GP0_FIFO_CAPACITY;
        break;
    case 2u: /* CPU to GP0: request while GP0 can accept a DMA block. */
        dma_request = can_receive_dma_block;
        break;
    case 3u: /* GPUREAD to CPU: request while read data is available. */
        dma_request = can_send_vram;
        break;
    default:
        dma_request = false;
        break;
    }
    if (dma_request) status |= 1u << 25u;

    *value = status;
    return true;
}

bool psx_gpu_vram_read(const PsxGpu *gpu, unsigned x, unsigned y,
                       uint16_t *value)
{
    if (!gpu || !gpu->initialized || !value ||
        x >= PSX_GPU_VRAM_WIDTH || y >= PSX_GPU_VRAM_HEIGHT)
        return false;
    *value = gpu->vram[y * PSX_GPU_VRAM_WIDTH + x];
    return true;
}


bool psx_gpu_copy_rgb565(const PsxGpu *gpu, unsigned x, unsigned y,
                         unsigned width, unsigned height,
                         uint16_t *dst, size_t dst_stride)
{
    if (!gpu || !gpu->initialized || !gpu->vram || !dst ||
        width == 0u || height == 0u || dst_stride < width ||
        x >= PSX_GPU_VRAM_WIDTH || y >= PSX_GPU_VRAM_HEIGHT ||
        width > PSX_GPU_VRAM_WIDTH - x ||
        height > PSX_GPU_VRAM_HEIGHT - y)
        return false;

    for (unsigned row = 0u; row < height; ++row) {
        const uint16_t *source = gpu->vram +
            (size_t)(y + row) * PSX_GPU_VRAM_WIDTH + x;
        uint16_t *destination = dst + (size_t)row * dst_stride;
        for (unsigned column = 0u; column < width; ++column) {
            const uint16_t pixel = source[column];
            const unsigned red = pixel & 0x1fu;
            const unsigned green = (pixel >> 5u) & 0x1fu;
            const unsigned blue = (pixel >> 10u) & 0x1fu;
            const unsigned green6 = (green << 1u) | (green >> 4u);
            destination[column] = (uint16_t)((red << 11u) | (green6 << 5u) | blue);
        }
    }
    return true;
}

bool psx_gpu_get_display(const PsxGpu *gpu, PsxGpuDisplay *display)
{
    if (!gpu || !gpu->initialized || !display)
        return false;
    *display = gpu->display;
    return true;
}


static uint8_t read_vram_byte(const PsxGpu *gpu, unsigned y,
                                unsigned byte_x)
{
    const unsigned wrapped_x = byte_x % (PSX_GPU_VRAM_WIDTH * 2u);
    const uint16_t word = gpu->vram[y * PSX_GPU_VRAM_WIDTH +
                                    wrapped_x / 2u];
    return (wrapped_x & 1u) != 0u ? (uint8_t)(word >> 8u) :
                                    (uint8_t)word;
}

bool psx_gpu_scanout_rgb565(const PsxGpu *gpu, unsigned width,
                            unsigned height, uint16_t *dst,
                            size_t dst_stride)
{
    if (!gpu || !gpu->initialized || !gpu->vram || !dst ||
        width == 0u || height == 0u || width > PSX_GPU_VRAM_WIDTH ||
        height > PSX_GPU_VRAM_HEIGHT || dst_stride < width ||
        gpu->display.disabled)
        return false;

    const bool mode_24bit = (gpu->display.mode & (1u << 4u)) != 0u;
    for (unsigned row = 0u; row < height; ++row) {
        const unsigned source_y = (gpu->display.start_y + row) %
                                  PSX_GPU_VRAM_HEIGHT;
        uint16_t *destination = dst + (size_t)row * dst_stride;
        for (unsigned column = 0u; column < width; ++column) {
            if (mode_24bit) {
                /* In 24-bit mode each scanline occupies its own 2048-byte
                 * VRAM row; pixels are packed R, G, B and may cross its end.
                 */
                const unsigned byte_x = gpu->display.start_x * 2u +
                                        column * 3u;
                const unsigned red = read_vram_byte(gpu, source_y, byte_x);
                const unsigned green = read_vram_byte(gpu, source_y,
                                                        byte_x + 1u);
                const unsigned blue = read_vram_byte(gpu, source_y,
                                                       byte_x + 2u);
                destination[column] = (uint16_t)(
                    ((red >> 3u) << 11u) | ((green >> 2u) << 5u) |
                    (blue >> 3u));
            } else {
                const unsigned source_x = (gpu->display.start_x + column) %
                                          PSX_GPU_VRAM_WIDTH;
                const uint16_t pixel =
                    gpu->vram[source_y * PSX_GPU_VRAM_WIDTH + source_x];
                const unsigned red = pixel & 0x1fu;
                const unsigned green = (pixel >> 5u) & 0x1fu;
                const unsigned blue = (pixel >> 10u) & 0x1fu;
                const unsigned green6 = (green << 1u) | (green >> 4u);
                destination[column] = (uint16_t)((red << 11u) | (green6 << 5u) | blue);
            }
        }
    }
    return true;
}

bool psx_gpu_set_display_field(PsxGpu *gpu, bool odd_field)
{
    if (!gpu || !gpu->initialized ||
        (gpu->display.mode & (1u << 5u)) == 0u ||
        (gpu->display.mode & (1u << 2u)) == 0u)
        return false;

    gpu->display.field_odd = odd_field;
    if (odd_field)
        gpu->status |= 1u << 31u;
    else
        gpu->status &= ~(1u << 31u);
    return true;
}

bool psx_gpu_video_advance_scanline(PsxGpu *gpu,
                                    PsxGpuVideoState *state)
{
    if (!gpu || !gpu->initialized || !state)
        return false;

    const unsigned mode = gpu->display.mode;
    const bool pal = (mode & (1u << 3u)) != 0u;
    /* le bit 5 suffit : des jeux (Tekken 3) entrelacent une image de 240 lignes et attendent le changement de trame */
    const bool interlaced = (mode & (1u << 5u)) != 0u;
    const unsigned base_lines = pal ? 312u : 262u;
    const unsigned lines_per_field = interlaced ?
        base_lines + (gpu->display.field_odd ? 1u : 0u) :
        (pal ? 314u : 263u);
    bool field_started = false;
    bool frame_started = false;

    ++gpu->display.video_scanline;
    if (gpu->display.video_scanline >= lines_per_field) {
        gpu->display.video_scanline = 0u;
        field_started = true;
        if (interlaced) {
            const bool was_odd = gpu->display.field_odd;
            gpu->display.field_odd = !gpu->display.field_odd;
            if (was_odd) {
                ++gpu->display.video_frame_counter;
                frame_started = true;
            }
            if (gpu->display.field_odd)
                gpu->status |= 1u << 31u;
            else
                gpu->status &= ~(1u << 31u);
        } else {
            gpu->display.field_odd = false;
            ++gpu->display.video_frame_counter;
            frame_started = true;
            gpu->status &= ~(1u << 31u);
        }
    }

    const unsigned y1 = gpu->display.vertical_start;
    const unsigned y2 = gpu->display.vertical_end;
    const unsigned line = gpu->display.video_scanline;
    const bool visible = y2 > y1 && line >= y1 && line < y2;
    const bool vblank = !visible;
    const bool vblank_started = !gpu->display.video_vblank && vblank;
    const bool vblank_ended = gpu->display.video_vblank && !vblank;
    gpu->display.video_vblank = vblank;
    if (vblank)
        gpu->status |= 1u << 10u;
    else
        gpu->status &= ~(1u << 10u);

    state->scanline = line;
    state->lines_per_field = interlaced ?
        base_lines + (gpu->display.field_odd ? 1u : 0u) :
        (pal ? 314u : 263u);
    state->frame_counter = gpu->display.video_frame_counter;
    state->pal = pal;
    state->interlaced = interlaced;
    state->field_odd = interlaced && gpu->display.field_odd;
    state->vblank = vblank;
    state->hblank_pulse = true;
    state->field_started = field_started;
    state->frame_started = frame_started;
    state->vblank_started = vblank_started;
    state->vblank_ended = vblank_ended;
    return true;
}

bool psx_gpu_get_display_mode_info(const PsxGpu *gpu,
                                  PsxGpuDisplayModeInfo *info)
{
    if (!gpu || !gpu->initialized || !info)
        return false;

    const unsigned mode = gpu->display.mode;
    static const unsigned horizontal_widths[4] = {256u, 320u, 512u, 640u};

    info->width = (mode & (1u << 6u)) != 0u ? 368u :
                  horizontal_widths[mode & 3u];
    info->height = (mode & (1u << 2u)) != 0u ? 480u : 240u;
    info->pal = (mode & (1u << 3u)) != 0u;
    info->color_24bit = (mode & (1u << 4u)) != 0u;
    info->interlaced = (mode & (1u << 5u)) != 0u;
    info->reverse = (mode & (1u << 7u)) != 0u;

    /* GP1(06h) counts video-clock ticks, not pixels. The dot-clock
     * divisors are fixed by HRes and are independent of PAL/NTSC mode.
     */
    static const unsigned cycles_per_pixel[5] = {10u, 8u, 5u, 4u, 7u};
    const unsigned hres_index = (mode & (1u << 6u)) != 0u ?
                                4u : (mode & 3u);
    const unsigned h_start = gpu->display.horizontal_start;
    const unsigned h_end = gpu->display.horizontal_end;
    const unsigned v_start = gpu->display.vertical_start;
    const unsigned v_end = gpu->display.vertical_end;

    info->range_valid = h_end > h_start && v_end > v_start;
    info->range_width = 0u;
    info->range_height = 0u;
    if (info->range_valid) {
        const unsigned clocks = h_end - h_start;
        info->range_width =
            ((clocks / cycles_per_pixel[hres_index] + 2u) & ~3u);
        info->range_height = v_end - v_start;
    }
    info->field_valid = info->interlaced && info->height == 480u;
    info->field_odd = info->field_valid && gpu->display.field_odd;
    return true;
}

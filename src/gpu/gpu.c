#include "dreampsx/gpu.h"

#include <string.h>

#define GPU_STATUS_RESET 0x14802000u

static uint16_t rgb24_to_rgb15(uint32_t color)
{
    return (uint16_t)(((color & 0x000000f8u) >> 3u) |
                      ((color & 0x0000f800u) >> 6u) |
                      ((color & 0x00f80000u) >> 9u));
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

static void write_draw_pixel(PsxGpu *gpu, unsigned x, unsigned y,
                             uint16_t color, bool semi_transparent)
{
    const size_t destination = (size_t)y * PSX_GPU_VRAM_WIDTH + x;
    const uint16_t background = gpu->vram[destination];
    if (gpu->check_mask_bit && (background & 0x8000u) != 0u)
        return;
    if (semi_transparent)
        color = blend_semitransparent(background, color,
                                      (gpu->draw_mode >> 5u) & 3u);
    if (gpu->force_mask_bit)
        color |= 0x8000u;
    gpu->vram[destination] = color;
}

static void execute_fill_rectangle(PsxGpu *gpu)
{
    const uint32_t xy = gpu->parameters[0];
    const uint32_t wh = gpu->parameters[1];
    const unsigned x = (xy & 0x3ffu) & ~15u;
    const unsigned y = (xy >> 16u) & 0x1ffu;
    const unsigned width = ((wh & 0x3ffu) + 15u) & ~15u;
    const unsigned height = (wh >> 16u) & 0x1ffu;
    const uint16_t color = rgb24_to_rgb15(gpu->command);

    for (unsigned row = 0; row < height; ++row) {
        const unsigned py = y + row;
        if (py >= PSX_GPU_VRAM_HEIGHT) break;
        for (unsigned column = 0; column < width; ++column) {
            const unsigned px = x + column;
            if (px >= PSX_GPU_VRAM_WIDTH) break;
            gpu->vram[py * PSX_GPU_VRAM_WIDTH + px] = color;
        }
    }
}


static int sign_extend_11(uint32_t value)
{
    const unsigned bits = value & 0x7ffu;
    return (bits & 0x400u) != 0u ? (int)bits - 0x800 : (int)bits;
}

static void execute_rectangle(PsxGpu *gpu, unsigned width,
                              unsigned height)
{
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

static void write_line_pixel(PsxGpu *gpu, int x, int y, uint16_t color);

static void execute_flat_line(PsxGpu *gpu)
{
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
    const uint16_t color = rgb24_to_rgb15(gpu->command);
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
            write_line_pixel(gpu, x0, y0, rgb24_to_rgb15(color));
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

    for (int y = start_y; y <= end_y; ++y) {
        for (int x = start_x; x <= end_x; ++x) {
            const int px2 = 2 * x + 1;
            const int py2 = 2 * y + 1;
            const int64_t e0 = triangle_edge(x0, y0, x1, y1, px2, py2);
            const int64_t e1 = triangle_edge(x1, y1, x2, y2, px2, py2);
            const int64_t e2 = triangle_edge(x2, y2, x0, y0, px2, py2);
            const bool inside =
                triangle_edge_inside(e0, x0, y0, x1, y1,
                                     reverse, area > 0) &&
                triangle_edge_inside(e1, x1, y1, x2, y2,
                                     reverse, area > 0) &&
                triangle_edge_inside(e2, x2, y2, x0, y0,
                                     reverse, area > 0);
            if (inside) {
                const unsigned red = interpolate_color_channel(
                    color0 & 0xffu, color1 & 0xffu, color2 & 0xffu,
                    e0, e1, e2, area);
                const unsigned green = interpolate_color_channel(
                    (color0 >> 8u) & 0xffu, (color1 >> 8u) & 0xffu,
                    (color2 >> 8u) & 0xffu, e0, e1, e2, area);
                const unsigned blue = interpolate_color_channel(
                    (color0 >> 16u) & 0xffu, (color1 >> 16u) & 0xffu,
                    (color2 >> 16u) & 0xffu, e0, e1, e2, area);
                const uint32_t color = red | (green << 8u) | (blue << 16u);
                gpu->vram[(unsigned)y * PSX_GPU_VRAM_WIDTH +
                          (unsigned)x] = rgb24_to_rgb15(color);
            }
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

static uint16_t sample_texture(PsxGpu *gpu, unsigned page_x,
                                  unsigned page_y, unsigned depth,
                                  unsigned u, unsigned v, unsigned clut)
{
    unsigned packed_x;
    unsigned shift;
    uint16_t packed;
    unsigned index;
    unsigned clut_x;
    unsigned clut_y;

    if (depth == 2u) {
        return gpu->vram[((page_y + v) % PSX_GPU_VRAM_HEIGHT) *
                         PSX_GPU_VRAM_WIDTH +
                         ((page_x + u) % PSX_GPU_VRAM_WIDTH)];
    }

    if (depth == 0u) {
        packed_x = page_x + (u >> 2u);
        shift = (u & 3u) * 4u;
    } else if (depth == 1u) {
        packed_x = page_x + (u >> 1u);
        shift = (u & 1u) * 8u;
    } else {
        return 0u;
    }

    packed = gpu->vram[((page_y + v) % PSX_GPU_VRAM_HEIGHT) *
                       PSX_GPU_VRAM_WIDTH +
                       (packed_x % PSX_GPU_VRAM_WIDTH)];
    index = (packed >> shift) & (depth == 0u ? 0x0fu : 0xffu);
    clut_x = (clut & 0x3fu) * 16u;
    clut_y = (clut >> 6u) & 0x1ffu;
    return gpu->vram[(clut_y * PSX_GPU_VRAM_WIDTH +
                      ((clut_x + index) % PSX_GPU_VRAM_WIDTH))];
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

static void write_line_pixel(PsxGpu *gpu, int x, int y, uint16_t color)
{
    write_draw_pixel(gpu, (unsigned)x, (unsigned)y, color,
                     (gpu->command & (1u << 25u)) != 0u);
}

static void execute_textured_triangle(PsxGpu *gpu, bool modulate,
                                      bool semi_transparent, bool gouraud)
{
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

    for (int y = start_y; y <= end_y; ++y) {
        for (int x = start_x; x <= end_x; ++x) {
            const int px2 = 2 * x + 1;
            const int py2 = 2 * y + 1;
            const int64_t e0 = triangle_edge(x0, y0, x1, y1, px2, py2);
            const int64_t e1 = triangle_edge(x1, y1, x2, y2, px2, py2);
            const int64_t e2 = triangle_edge(x2, y2, x0, y0, px2, py2);
            const bool inside =
                triangle_edge_inside(e0, x0, y0, x1, y1,
                                     reverse, area > 0) &&
                triangle_edge_inside(e1, x1, y1, x2, y2,
                                     reverse, area > 0) &&
                triangle_edge_inside(e2, x2, y2, x0, y0,
                                     reverse, area > 0);
            if (inside) {
                const unsigned u = interpolate_uv(uv0, uv1, uv2,
                                                   e0, e1, e2, area, 0u);
                const unsigned v = interpolate_uv(uv0, uv1, uv2,
                                                   e0, e1, e2, area, 8u);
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
                        const unsigned vertex_red = gouraud ?
                            interpolate_color_channel(
                                gpu->command & 0xffu, color1 & 0xffu,
                                color2 & 0xffu, e0, e1, e2, area) :
                            (gpu->command & 0xffu);
                        const unsigned vertex_green = gouraud ?
                            interpolate_color_channel(
                                (gpu->command >> 8u) & 0xffu,
                                (color1 >> 8u) & 0xffu,
                                (color2 >> 8u) & 0xffu,
                                e0, e1, e2, area) :
                            ((gpu->command >> 8u) & 0xffu);
                        const unsigned vertex_blue = gouraud ?
                            interpolate_color_channel(
                                (gpu->command >> 16u) & 0xffu,
                                (color1 >> 16u) & 0xffu,
                                (color2 >> 16u) & 0xffu,
                                e0, e1, e2, area) :
                            ((gpu->command >> 16u) & 0xffu);
                        const unsigned red = ((texel & 0x1fu) *
                                              vertex_red) >> 7u;
                        const unsigned green = (((texel >> 5u) & 0x1fu) *
                                                vertex_green) >> 7u;
                        const unsigned blue = (((texel >> 10u) & 0x1fu) *
                                               vertex_blue) >> 7u;
                        const unsigned r = red > 31u ? 31u : red;
                        const unsigned g = green > 31u ? 31u : green;
                        const unsigned b = blue > 31u ? 31u : blue;
                        output = (uint16_t)(r | (g << 5u) | (b << 10u) |
                                            (texel & 0x8000u));
                    }
                    if (semi_transparent && (texel & 0x8000u) != 0u) {
                        const size_t destination =
                            (size_t)(unsigned)y * PSX_GPU_VRAM_WIDTH +
                            (unsigned)x;
                        output = blend_semitransparent(
                            gpu->vram[destination], output,
                            (tpage >> 5u) & 3u);
                    }
                    gpu->vram[(unsigned)y * PSX_GPU_VRAM_WIDTH +
                              (unsigned)x] = output;
                }
            }
        }
    }
}

static void execute_textured_rectangle(PsxGpu *gpu, unsigned width,
                                         unsigned height, bool modulate,
                                         bool semi_transparent)
{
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
                if (semi_transparent && (texel & 0x8000u) != 0u) {
                    const size_t destination =
                        (size_t)(unsigned)py * PSX_GPU_VRAM_WIDTH +
                        (unsigned)px;
                    output = blend_semitransparent(
                        gpu->vram[destination], output,
                        (gpu->draw_mode >> 5u) & 3u);
                }
                gpu->vram[(unsigned)py * PSX_GPU_VRAM_WIDTH +
                          (unsigned)px] = output;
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

    for (int y = start_y; y <= end_y; ++y) {
        for (int x = start_x; x <= end_x; ++x) {
            const int px2 = 2 * x + 1;
            const int py2 = 2 * y + 1;
            const int64_t e0 = triangle_edge(x0, y0, x1, y1, px2, py2);
            const int64_t e1 = triangle_edge(x1, y1, x2, y2, px2, py2);
            const int64_t e2 = triangle_edge(x2, y2, x0, y0, px2, py2);
            const bool reverse = area > 0;
            const bool positive_area = area > 0;
            const bool inside =
                triangle_edge_inside(e0, x0, y0, x1, y1,
                                     reverse, positive_area) &&
                triangle_edge_inside(e1, x1, y1, x2, y2,
                                     reverse, positive_area) &&
                triangle_edge_inside(e2, x2, y2, x0, y0,
                                     reverse, positive_area);
            if (inside)
                gpu->vram[(unsigned)y * PSX_GPU_VRAM_WIDTH +
                          (unsigned)x] = color;
        }
    }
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
    gpu->transfer_pixel_index = 0u;
    gpu->transfer_pixel_count =
        (size_t)gpu->transfer_width * gpu->transfer_height;
    gpu->transfer_mode = mode;
}

static void write_transfer_pixel(PsxGpu *gpu, uint16_t pixel)
{
    const size_t index = gpu->transfer_pixel_index++;
    const unsigned x = (gpu->transfer_x +
                        (unsigned)(index % gpu->transfer_width)) %
                       PSX_GPU_VRAM_WIDTH;
    const unsigned y = (gpu->transfer_y +
                        (unsigned)(index / gpu->transfer_width)) %
                       PSX_GPU_VRAM_HEIGHT;

    gpu->vram[y * PSX_GPU_VRAM_WIDTH + x] = pixel;
    if (gpu->transfer_pixel_index >= gpu->transfer_pixel_count)
        gpu->transfer_mode = PSX_GPU_TRANSFER_IDLE;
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

bool psx_gpu_gp0_write(PsxGpu *gpu, uint32_t value)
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
                gpu->command = gpu->polyline_last_color;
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
            const unsigned opcode = gpu->command >> 24u;
            if (opcode == 0x02u)
                execute_fill_rectangle(gpu);
            else if (opcode == 0x60u)
                execute_variable_rectangle(gpu);
            else if (opcode == 0x68u)
                execute_rectangle(gpu, 1u, 1u);
            else if (opcode == 0x70u)
                execute_rectangle(gpu, 8u, 8u);
            else if (opcode == 0x78u)
                execute_rectangle(gpu, 16u, 16u);
            else if (opcode >= 0x64u && opcode <= 0x67u)
                execute_variable_textured_rectangle(
                    gpu, (opcode & 1u) == 0u, (opcode & 2u) != 0u);
            else if (opcode >= 0x74u && opcode <= 0x77u)
                execute_textured_rectangle(
                    gpu, 8u, 8u, (opcode & 1u) == 0u,
                    (opcode & 2u) != 0u);
            else if (opcode >= 0x7cu && opcode <= 0x7fu)
                execute_textured_rectangle(
                    gpu, 16u, 16u, (opcode & 1u) == 0u,
                    (opcode & 2u) != 0u);
            else if (opcode == 0xa0u)
                begin_image_transfer(gpu, PSX_GPU_TRANSFER_CPU_TO_VRAM);
            else if (opcode == 0xc0u)
                begin_image_transfer(gpu, PSX_GPU_TRANSFER_VRAM_TO_CPU);
            else if (opcode == 0x20u)
                execute_flat_triangle(gpu);
            else if (opcode == 0x40u)
                execute_flat_line(gpu);
            else if (opcode == 0x50u)
                execute_gouraud_line(gpu);
            else if (opcode == 0x30u)
                execute_gouraud_triangle(gpu);
            else if (opcode == 0x24u)
                execute_textured_triangle(gpu, true, false, false);
            else if (opcode == 0x25u)
                execute_textured_triangle(gpu, false, false, false);
            else if (opcode == 0x26u)
                execute_textured_triangle(gpu, true, true, false);
            else if (opcode == 0x27u)
                execute_textured_triangle(gpu, false, true, false);
            else if (opcode == 0x34u)
                execute_textured_triangle(gpu, true, false, true);
            else if (opcode == 0x35u)
                execute_textured_triangle(gpu, false, false, true);
            else if (opcode == 0x36u)
                execute_textured_triangle(gpu, true, true, true);
            else if (opcode == 0x37u)
                execute_textured_triangle(gpu, false, true, true);
            gpu->parameter_count = 0u;
            gpu->parameter_expected = 0u;
        }
        return true;
    }

    gpu->command = value;
    switch (value >> 24u) {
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
        break;
    case 0xe4u: /* Drawing area bottom-right. */
        gpu->draw_area_right = value & 0x3ffu;
        gpu->draw_area_bottom = (value >> 10u) & 0x1ffu;
        break;
    case 0xe5u: /* Drawing offset, signed 11-bit coordinates. */
        gpu->draw_offset_x = sign_extend_11(value);
        gpu->draw_offset_y = sign_extend_11(value >> 11u);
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
    case 0x02u: /* Fill rectangle */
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
        gpu->display.start_x = value & 0x3feu;
        gpu->display.start_y = (value >> 10u) & 0x1ffu;
        break;
    case 0x06u: /* GP1(06h): horizontal display range. */
        gpu->display.horizontal_start = value & 0xfffu;
        gpu->display.horizontal_end = (value >> 12u) & 0xfffu;
        break;
    case 0x07u: /* GP1(07h): vertical display range. */
        gpu->display.vertical_start = value & 0x3ffu;
        gpu->display.vertical_end = (value >> 10u) & 0x3ffu;
        break;
    case 0x08u: /* GP1(08h): display mode and GPUSTAT mirrors. */
        gpu->display.mode = value & 0xffu;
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
        gpu->command = 0u;
        gpu->parameter_count = 0u;
        gpu->parameter_expected = 0u;
        gpu->polyline_active = false;
        gpu->polyline_has_vertex = false;
        gpu->polyline_gouraud = false;
        gpu->polyline_expect_color = false;
        gpu->polyline_vertex_count = 0u;
        gpu->transfer_mode = PSX_GPU_TRANSFER_IDLE;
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
        gpu->parameter_expected == 0u &&
        gpu->transfer_mode == PSX_GPU_TRANSFER_IDLE;
    /* During A0h image upload, GP0 is occupied by pixel data rather than
     * commands, but DMA is explicitly allowed to feed the image stream. */
    can_receive_dma_block =
        can_receive_command ||
        gpu->transfer_mode == PSX_GPU_TRANSFER_CPU_TO_VRAM;
    can_send_vram =
        gpu->transfer_mode == PSX_GPU_TRANSFER_VRAM_TO_CPU &&
        gpu->transfer_pixel_index < gpu->transfer_pixel_count;

    if (can_receive_command) status |= 1u << 26u;
    if (can_send_vram) status |= 1u << 27u;
    if (can_receive_dma_block) status |= 1u << 28u;
    status |= (gpu->dma_direction & 3u) << 29u;

    switch (gpu->dma_direction & 3u) {
    case 1u: /* FIFO: no bounded GP0 FIFO is modeled yet. */
        dma_request = true;
        break;
    case 2u: /* CPU to GP0: request while write FIFO is empty. */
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
            destination[column] = (uint16_t)(red | (green6 << 5u) |
                                              (blue << 11u));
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
                    (red >> 3u) | ((green >> 2u) << 5u) |
                    ((blue >> 3u) << 11u));
            } else {
                const unsigned source_x = (gpu->display.start_x + column) %
                                          PSX_GPU_VRAM_WIDTH;
                const uint16_t pixel =
                    gpu->vram[source_y * PSX_GPU_VRAM_WIDTH + source_x];
                const unsigned red = pixel & 0x1fu;
                const unsigned green = (pixel >> 5u) & 0x1fu;
                const unsigned blue = (pixel >> 10u) & 0x1fu;
                const unsigned green6 = (green << 1u) | (green >> 4u);
                destination[column] = (uint16_t)(red | (green6 << 5u) |
                                                  (blue << 11u));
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
    const bool interlaced = (mode & (1u << 5u)) != 0u &&
                            (mode & (1u << 2u)) != 0u;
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

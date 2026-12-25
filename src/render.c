#include "render.h"
#include <string.h>
#include <stdio.h>
#include <inttypes.h>

// Five columns per glyph, least significant bit at the top.
static const uint8_t font[][5] = {
    {62, 81, 73, 69, 62},   {0, 66, 127, 64, 0},   {66, 97, 81, 73, 70},  {33, 65, 69, 75, 49},
    {24, 20, 18, 127, 16},  {39, 69, 69, 69, 57},  {60, 74, 73, 73, 48},  {1, 113, 9, 5, 3},
    {54, 73, 73, 73, 54},   {6, 73, 73, 41, 30},   {126, 9, 9, 9, 126},   {127, 73, 73, 73, 54},
    {62, 65, 65, 65, 34},   {127, 65, 65, 34, 28}, {127, 73, 73, 73, 65}, {127, 9, 9, 9, 1},
    {62, 65, 73, 73, 122},  {127, 8, 8, 8, 127},   {0, 65, 127, 65, 0},   {32, 64, 65, 63, 1},
    {127, 8, 20, 34, 65},   {127, 64, 64, 64, 64}, {127, 2, 12, 2, 127},  {127, 4, 8, 16, 127},
    {62, 65, 65, 65, 62},   {127, 9, 9, 9, 6},     {62, 65, 81, 33, 94},  {127, 9, 25, 41, 70},
    {70, 73, 73, 73, 49},   {1, 1, 127, 1, 1},     {63, 64, 64, 64, 63},  {31, 32, 64, 32, 31},
    {63, 64, 56, 64, 63},   {99, 20, 8, 20, 99},   {7, 8, 112, 8, 7},     {97, 81, 73, 69, 67},
    {8, 8, 8, 8, 8},        {0, 96, 96, 0, 0},     {0, 54, 54, 0, 0},     {0, 64, 32, 16, 0},
    {20, 127, 20, 127, 20}, {64, 64, 64, 64, 64},  {32, 84, 84, 84, 120}, {127, 72, 68, 68, 56},
    {56, 68, 68, 68, 32},   {56, 68, 68, 72, 127}, {56, 84, 84, 84, 24},  {8, 126, 9, 1, 2},
    {12, 82, 82, 82, 62},   {127, 8, 4, 4, 120},   {0, 68, 125, 64, 0},   {32, 64, 68, 61, 0},
    {127, 16, 40, 68, 0},   {0, 65, 127, 64, 0},   {124, 4, 24, 4, 120},  {124, 8, 4, 4, 120},
    {56, 68, 68, 68, 56},   {124, 20, 20, 20, 8},  {8, 20, 20, 24, 124},  {124, 8, 4, 4, 8},
    {72, 84, 84, 84, 32},   {4, 63, 68, 64, 32},   {60, 64, 64, 32, 124}, {28, 32, 64, 32, 28},
    {60, 64, 48, 64, 60},   {68, 40, 16, 40, 68},  {12, 80, 80, 80, 60},  {68, 100, 84, 76, 68}};
// Fixed 800 x 480 display with a 640 x 480 thermal grid on the left.
typedef struct {
    uint16_t *fb;
    int width, height;
} surface_t;

static surface_t surface(uint16_t *fb) {
    return (surface_t){fb, 800, 480};
}
static inline void dot(const surface_t *s, int x, int y, uint16_t color) {
    s->fb[y * 800 + x] = color;
}
static void fill(const surface_t *s, int x, int y, int w, int h, uint16_t color) {
    for (int row = 0; row < h; row++) {
        uint16_t *line = &s->fb[(y + row) * 800 + x];
        for (int col = 0; col < w; col++) {
            line[col] = color;
        }
    }
}
static void label(const surface_t *fb, int x, int y, const char *s, int scale, uint16_t color) {
    const char *chars = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-.:,#_abcdefghijklmnopqrstuvwxyz";
    while (*s && x + 5 * scale <= fb->width) {
        const char *p = strchr(chars, *s++);
        if (p) {
            for (int i = 0; i < 5 * scale; i++) {
                for (int j = 0; j < 7 * scale; j++) {
                    if (font[p - chars][i / scale] & (1 << (j / scale))) {
                        dot(fb, x + i, y + j, color);
                    }
                }
            }
        }
        x += 6 * scale;
    }
}
static uint16_t palette[256];
static void make_palette(void) {
    static const int stops[][3] = {{6, 12, 74},    {16, 83, 212},  {0, 214, 238},
                                   {255, 228, 60}, {255, 119, 18}, {217, 8, 21}};
    for (int i = 0; i < 256; i++) {
        int k = i == 255 ? 4 : i / 51, t = i - 51 * k, c[3];
        for (int j = 0; j < 3; j++) {
            c[j] = (stops[k][j] * (51 - t) + stops[k + 1][j] * t) / 51;
        }
        palette[i] = ((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3);
    }
}
static void test_pattern(const surface_t *fb) {
    uint16_t bars[] = {0xf800, 0x07e0, 31, 65535, 0};
    int w = fb->width, h = fb->height;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint16_t color = y < h / 3 ? bars[x / (w / 5)]
                           : y < 2 * h / 3 ? 1u << (x / (w / 16))
                           : y < 5 * h / 6 ? ((x * 31 / w) << 11 | (x * 63 / w) << 5 | x * 31 / w)
                                           : (x % 2 ? 65535 : 0);
            dot(fb, x, y, color);
        }
    }
    label(fb, 4, 4, "TL", 3, 65535);
    label(fb, w - 44, 4, "TR", 3, 65535);
    label(fb, 4, h - 28, "BL", 3, 0xf800);
    label(fb, w - 44, h - 28, "BR", 3, 0xf800);
}
static void indicator(const surface_t *fb, int x, int y, const char *s, bool on) {
    label(fb, x, y, s, 2, 0xc69a);
    label(fb, x + 91, y, on ? "ON" : "OFF", 2, on ? 0x572f : 0xfa89);
}

// Draw the outline of one region (mask or rectangle) and a red cross on its max pixel.
static void draw_region(const surface_t *fb, int cell, const result_t *e, int index) {
    if (e->has_mask) {
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++) {
                int i = y * WIDTH + x;
                if (!(e->mask[i / 8] & (1u << (i % 8)))) {
                    continue;
                }
                int x0 = x * cell, y0 = y * cell;
                if (y == 0 || !(e->mask[(i - WIDTH) / 8] & (1u << ((i - WIDTH) % 8)))) {
                    fill(fb, x0, y0, cell, 2, 65535);
                }
                if (y == HEIGHT - 1 || !(e->mask[(i + WIDTH) / 8] & (1u << ((i + WIDTH) % 8)))) {
                    fill(fb, x0, y0 + cell - 2, cell, 2, 65535);
                }
                if (x == 0 || !(e->mask[(i - 1) / 8] & (1u << ((i - 1) % 8)))) {
                    fill(fb, x0, y0, 2, cell, 65535);
                }
                if (x == WIDTH - 1 || !(e->mask[(i + 1) / 8] & (1u << ((i + 1) % 8)))) {
                    fill(fb, x0 + cell - 2, y0, 2, cell, 65535);
                }
            }
        }
    } else {
        int x0 = cell * (e->x < e->x2 ? e->x : e->x2), x1 = cell * (e->x > e->x2 ? e->x : e->x2) + cell - 1;
        int y0 = cell * (e->y < e->y2 ? e->y : e->y2), y1 = cell * (e->y > e->y2 ? e->y : e->y2) + cell - 1;
        for (int d = 0; d < 4; d++) {
            uint16_t color = d == 0 || d == 3 ? 0 : 65535;
            for (int x = x0 + d; x <= x1 - d; x++) {
                dot(fb, x, y0 + d, color);
                dot(fb, x, y1 - d, color);
            }
            for (int y = y0 + d; y <= y1 - d; y++) {
                dot(fb, x0 + d, y, color);
                dot(fb, x1 - d, y, color);
            }
        }
    }
    if (!e->max_valid) {
        return;
    }
    int cx = cell * (e->max_index % WIDTH) + cell / 2;
    int cy = cell * (e->max_index / WIDTH) + cell / 2;
    for (int d = -8; d <= 8; d++) {
        for (int w = -1; w <= 1; w++) {
            uint16_t color = (w == -1 || w == 1) ? 0 : 0xf800;
            if (cx + d >= 0 && cx + d < WIDTH * cell) {
                dot(fb, cx + d, cy + w, color);
            }
            if (cy + d >= 0 && cy + d < HEIGHT * cell) {
                dot(fb, cx + w, cy + d, color);
            }
        }
    }
    char tag[2] = {'0' + index, 0};
    // Keep the entire 5 x 7 glyph inside the thermal grid at all four corners.
    int x = cx + 12 <= WIDTH * cell ? cx + 7 : cx - 12;
    label(fb, x, cy >= 12 ? cy - 12 : cy + 5, tag, 1, 65535);
}

void render(uint16_t *pixels, const frame_t *f, const view_t *v) {
    surface_t screen = surface(pixels);
    const surface_t *fb = &screen;
    // True 4:3 landscape: 32x24 camera-aligned grid fills 640x480 with 20px cells,
    // and a 160px always-landscape sidebar on the right.
    int cell = 20;
    if (v->pattern) {
        test_pattern(fb);
        return;
    }
    if (!palette[0]) {
        make_palette();
    }
    for (int y = 0; y < HEIGHT; y++) {
        for (int x = 0; x < WIDTH; x++) {
            int i = y * WIDTH + x;
            int n = (f->q50[i] - v->low * 50) * 255 / ((v->high - v->low) * 50);
            uint16_t color = (f->valid[i / 8] & (1 << (i % 8))) ? palette[n < 0     ? 0
                                                                          : n > 255 ? 255
                                                                                    : n]
                                                                : 0x4208;
            fill(fb, x * cell, y * cell, cell, cell, color);
        }
    }
    fill(fb, WIDTH * cell, 0, 800 - WIDTH * cell, 480, 0x10e4);
    const result_t *r = &v->result;
    int64_t age = v->now - r->measured;
    const result_t *visible[MAX_REGIONS];
    int shown = 0;
    for (int i = 0; i < v->regions.count; i++) {
        const result_t *e = &v->regions.items[i];
        if (region_visible(e, v->now)) {
            visible[shown++] = e;
            draw_region(fb, cell, e, shown);
        }
    }
    if (!shown && r->seq && age < 3000) {
        if (r->mode == MEASURE_POINT) {
            int cx = cell * r->x + cell / 2, cy = cell * r->y + cell / 2;
            for (int d = -14; d <= 14; d++) {
                for (int w = -2; w <= 2; w++) {
                    uint16_t color = (w == -2 || w == 2) ? 0 : 65535;
                    if (cx + d >= 0 && cx + d < WIDTH * cell) {
                        dot(fb, cx + d, cy + w, color);
                    }
                    if (cy + d >= 0 && cy + d < HEIGHT * cell) {
                        dot(fb, cx + w, cy + d, color);
                    }
                }
            }
        } else {
            draw_region(fb, cell, r, 1);
        }
    }
    char buf[48];
    int left = WIDTH * cell + 8;
    for (int i = 0, len = (int)strlen(v->device); i < len; i += 22) {
        snprintf(buf, sizeof buf, "%.22s", v->device + i);
        label(fb, left, 8 + i / 22 * 14, buf, 1, 65535);
    }
    label(fb, left, 44,
          v->sensor == READY   ? "LIVE"
          : v->sensor == PAUSED ? "OTA PAUSED"
          : v->sensor == FAULT ? "FROZEN"
                               : "STARTING",
          1, v->sensor == READY ? 0x572f : 0xfa89);
    snprintf(buf, sizeof buf, "#%" PRIu32, f->seq);
    label(fb, left, 60, buf, 1, 65535);
    int bar = 136;
    for (int x = 0; x < bar; x++) {
        fill(fb, left + x, 80, 1, 10, palette[x * 255 / (bar - 1)]);
    }
    snprintf(buf, sizeof buf, "%d TO %d C", v->low, v->high);
    label(fb, left, 96, buf, 1, 65535);
    label(fb, left, 120, "SHOE AREAS", 1, 0xc69a);
    for (int i = 0; i < shown; i++) {
        const result_t *e = visible[i];
        int y = 138 + 30 * i;
        char hi[16] = "--", av[16] = "--";
        if (e->max_valid) {
            format_centi(hi, e->max_centi);
        }
        if (e->avg_valid) {
            format_centi(av, e->avg_centi);
        }
        snprintf(buf, sizeof buf, "%d H%s A%s", i + 1, hi, av);
        label(fb, left, y, buf, 1, 0x57d6);
        if (e->max_valid) {
            snprintf(buf, sizeof buf, "  %d,%d  %dPX", e->max_index % WIDTH, e->max_index / WIDTH, e->total_pixels);
        } else {
            snprintf(buf, sizeof buf, "  --  %dPX", e->total_pixels);
        }
        label(fb, left, y + 12, buf, 1, 65535);
    }
    if (!shown) {
        const char *caption = r->mode == MEASURE_POINT ? "LAST POINT" : r->mode == MEASURE_MIN ? "AREA MIN"
                              : r->mode == MEASURE_MAX ? "AREA MAX" : "AREA AVG";
        label(fb, left, 138, caption, 1, 0xc69a);
        if (r->seq) {
            format_centi(buf, r->centi);
            strcat(buf, " C");
            label(fb, left, 154, buf, 2, 0x57d6);
        } else {
            label(fb, left, 154, "--", 2, 65535);
        }
    }
    int iy = 344, step = 28;
    indicator(fb, left, iy, "SENSOR", v->sensor == READY);
    indicator(fb, left, iy + step, "WI-FI", v->wifi);
    indicator(fb, left, iy + 2 * step, "MQTT", v->mqtt);
    indicator(fb, left, iy + 3 * step, "CLOCK", v->synced);
}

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
// Logical coordinates map directly into the physical 800 x 480 RGB buffer.
// This keeps the two DMA buffers and avoids a third, rotated copy in PSRAM.
typedef struct {
    uint16_t *fb;
    int width, height, origin, dx, dy;
} surface_t;

static surface_t surface(uint16_t *fb, int rotation) {
    switch (rotation) {
    case 90:
        return (surface_t){fb, 480, 800, 799, 800, -1};
    case 180:
        return (surface_t){fb, 800, 480, 800 * 480 - 1, -1, -800};
    case 270:
        return (surface_t){fb, 480, 800, 479 * 800, -800, 1};
    default:
        return (surface_t){fb, 800, 480, 0, 1, 800};
    }
}
static inline void dot(const surface_t *s, int x, int y, uint16_t color) {
    s->fb[s->origin + x * s->dx + y * s->dy] = color;
}
// Fill in physical scan order even for portrait layouts.
static void fill(const surface_t *s, int x, int y, int w, int h, uint16_t color) {
    int first = s->origin + (s->dx < 0 ? x + w - 1 : x) * s->dx + (s->dy < 0 ? y + h - 1 : y) * s->dy;
    int cols = s->width == 800 ? w : h;
    int rows = s->width == 800 ? h : w;
    for (int row = 0; row < rows; row++) {
        uint16_t *line = &s->fb[first + row * 800];
        for (int col = 0; col < cols; col++) {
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

void render(uint16_t *pixels, const frame_t *f, const view_t *v) {
    surface_t screen = surface(pixels, v->rotation);
    const surface_t *fb = &screen;
    bool portrait = fb->width == 480;
    int cell = portrait ? 15 : 20;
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
    if (portrait) {
        fill(fb, 0, 360, 480, 440, 0x10e4);
    } else {
        fill(fb, 640, 0, 160, 480, 0x10e4);
    }
    const result_t *r = &v->result;
    int64_t age = v->now - r->measured;
    if (r->seq && age < 3000 && r->mode != MEASURE_POINT) {
        int x0 = cell * (r->x < r->x2 ? r->x : r->x2), x1 = cell * (r->x > r->x2 ? r->x : r->x2) + cell - 1;
        int y0 = cell * (r->y < r->y2 ? r->y : r->y2), y1 = cell * (r->y > r->y2 ? r->y : r->y2) + cell - 1;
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
    } else if (r->seq && age < 3000) {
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
    }
    char buf[48];
    int left = portrait ? 24 : 655;
    if (portrait) {
        label(fb, left, 388, v->device, 2, 65535);
    } else {
        for (int i = 0; v->device[i]; i += 11) {
            snprintf(buf, sizeof buf, "%.11s", v->device + i);
            label(fb, left, 12 + i / 11 * 18, buf, 2, 65535);
            if (strlen(v->device + i) <= 11) {
                break;
            }
        }
    }
    label(fb, left, portrait ? 430 : 78,
          v->sensor == READY   ? "LIVE"
          : v->sensor == PAUSED ? "OTA PAUSED"
          : v->sensor == FAULT ? "FROZEN"
                               : "STARTING",
          2, v->sensor == READY ? 0x572f : 0xfa89);
    snprintf(buf, sizeof buf, "#%" PRIu32, f->seq);
    label(fb, portrait ? 167 : left, portrait ? 430 : 101, buf, 2, 65535);
    if (f->seq) {
        snprintf(buf, sizeof buf, "%" PRId64 " MS", v->now - f->mono);
    } else {
        strcpy(buf, "NO FRAME");
    }
    label(fb, portrait ? 320 : left, portrait ? 430 : 124, buf, portrait && strlen(buf) > 12 ? 1 : 2, 0xc69a);
    int bar = portrait ? 432 : 132;
    for (int x = 0; x < bar; x++) {
        fill(fb, left + x, portrait ? 476 : 156, 1, 12, palette[x * 255 / (bar - 1)]);
    }
    snprintf(buf, sizeof buf, "%d TO %d C", v->low, v->high);
    label(fb, left, portrait ? 504 : 180, buf, !portrait && strlen(buf) > 12 ? 1 : 2, 65535);
    const char *caption = r->mode == MEASURE_POINT ? "LAST POINT" : r->mode == MEASURE_MIN ? "AREA MIN"
                          : r->mode == MEASURE_MAX ? "AREA MAX" : "AREA AVG";
    label(fb, left, portrait ? 566 : 222, caption, 2, 0xc69a);
    if (r->seq) {
        format_centi(buf, r->centi);
        strcat(buf, " C");
        label(fb, left, portrait ? 607 : 247, buf, !portrait && strlen(buf) > 8 ? 2 : 3, 0x57d6);
        if (r->mode == MEASURE_POINT) {
            snprintf(buf, sizeof buf, "X%d Y%d", r->x, r->y);
        } else {
            snprintf(buf, sizeof buf, "%d,%d-%d,%d", r->x, r->y, r->x2, r->y2);
        }
        label(fb, left, portrait ? 657 : 276, buf, 2, 65535);
        if (r->mode == MEASURE_ALL) {
            char low[16], high[16];
            format_centi(low, r->min_centi);
            format_centi(high, r->max_centi);
            snprintf(buf, sizeof buf, "L %s H %s", low, high);
            label(fb, left, portrait ? 695 : 297, buf, portrait ? 2 : 1, 65535);
        }
        snprintf(buf, sizeof buf, "%" PRId64 " S AGO", age / 1000);
        label(fb, left, portrait ? 737 : 315, buf, 2, 0xc69a);
    } else {
        label(fb, left, portrait ? 607 : 252, "--", 3, 65535);
    }
    int ix = portrait ? 305 : left, iy = portrait ? 566 : 350, step = portrait ? 53 : 31;
    indicator(fb, ix, iy, "SENSOR", v->sensor == READY);
    indicator(fb, ix, iy + step, "WI-FI", v->wifi);
    indicator(fb, ix, iy + 2 * step, "MQTT", v->mqtt);
    indicator(fb, ix, iy + 3 * step, "CLOCK", v->synced);
}

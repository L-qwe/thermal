#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

// Each DMA block starts from PSRAM. Within a block, repeated heatmap and
// sidebar rows can be copied from the preceding row in internal RAM.
enum { LCD_W = 800, LCD_H = 480, MAP_W = 640, LCD_BLOCK_LINES = 10 };
enum { REPEAT_MAP = 1, REPEAT_SIDEBAR = 2 };
_Static_assert(LCD_H % LCD_BLOCK_LINES == 0, "DMA blocks must cover whole frames");

typedef struct {
    uint16_t *pixels;
    uint8_t repeat[LCD_H];
} lcd_frame_t;

typedef struct {
    lcd_frame_t frames[2];
    atomic_int published, completed;
    int active; // Only the scanout callback accesses this field.
} scanout_t;

// Run comparisons once per rendered frame, never in the DMA callback.
static inline void prepare_scanout(lcd_frame_t *frame) {
    for (int y = 0; y < LCD_H; y++) {
        const uint16_t *row = frame->pixels + y * LCD_W;
        uint8_t flags = 0;
        if (y % LCD_BLOCK_LINES) {
            const uint16_t *prev = row - LCD_W;
            if (!memcmp(row, prev, MAP_W * sizeof(*row))) {
                flags |= REPEAT_MAP;
            }
            if (!memcmp(row + MAP_W, prev + MAP_W, (LCD_W - MAP_W) * sizeof(*row))) {
                flags |= REPEAT_SIDEBAR;
            }
        }
        frame->repeat[y] = flags;
    }
}

// The renderer publishes only one frame at a time, then waits for completed.
// pos_px is supplied by the driver and returns to zero on a frame restart.
static inline __attribute__((always_inline)) void fill_scanout(scanout_t *s, uint16_t *dst, int pos_px) {
    if (pos_px == 0) {
        s->active = atomic_load_explicit(&s->published, memory_order_acquire);
    }
    const lcd_frame_t *frame = &s->frames[s->active];
    int first = pos_px / LCD_W;
    for (int y = first; y < first + LCD_BLOCK_LINES; y++, dst += LCD_W) {
        const uint16_t *src = frame->pixels + y * LCD_W;
        uint8_t flags = frame->repeat[y];
        const uint16_t *map = (flags & REPEAT_MAP) ? dst - LCD_W : src;
        const uint16_t *side = (flags & REPEAT_SIDEBAR) ? dst - LCD_W : src;
        memcpy(dst, map, MAP_W * sizeof(*dst));
        memcpy(dst + MAP_W, side + MAP_W, (LCD_W - MAP_W) * sizeof(*dst));
    }
    if (first + LCD_BLOCK_LINES == LCD_H) {
        atomic_store_explicit(&s->completed, s->active, memory_order_release);
    }
}

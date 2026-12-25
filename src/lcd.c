#include "app.h"
#include "board.h"
#include "render.h"
#include "scanout.h"
#include "esp_heap_caps.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"

static scanout_t scan;

static bool IRAM_ATTR fill_block(esp_lcd_panel_handle_t panel, void *buffer, int pos_px, int len, void *ctx) {
    fill_scanout(ctx, buffer, pos_px);
    return false;
}

static esp_err_t display(void) {
    gpio_set_direction(PIN_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_BL, 0);
    esp_lcd_panel_handle_t panel;
    esp_lcd_rgb_panel_config_t params = LCD_CONFIG;
    gpio_set_direction(params.disp_gpio_num, GPIO_MODE_OUTPUT);
    gpio_set_level(params.disp_gpio_num, params.flags.disp_active_low);
    esp_lcd_rgb_panel_event_callbacks_t cb = {.on_bounce_empty = fill_block};
#define CHECK(op)                                                                                            \
    do {                                                                                                     \
        esp_err_t rc = (op);                                                                                 \
        if (rc != ESP_OK)                                                                                    \
            return rc;                                                                                       \
    } while (0)
    for (int i = 0; i < 2; i++) {
        scan.frames[i].pixels = heap_caps_aligned_calloc(64, LCD_W * LCD_H, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!scan.frames[i].pixels) {
            heap_caps_free(scan.frames[0].pixels);
            return ESP_ERR_NO_MEM;
        }
    }
    prepare_scanout(&scan.frames[0]);
    CHECK(esp_lcd_new_rgb_panel(&params, &panel));
    CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel, &cb, &scan));
    CHECK(esp_lcd_panel_reset(panel));
    CHECK(esp_lcd_panel_init(panel));
    CHECK(esp_lcd_panel_disp_on_off(panel, true));
    ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE,
                                 .timer_num = LEDC_TIMER_0,
                                 .duty_resolution = LEDC_TIMER_10_BIT,
                                 .freq_hz = 20000,
                                 .clk_cfg = LEDC_AUTO_CLK};
    ledc_channel_config_t bl = {.speed_mode = LEDC_LOW_SPEED_MODE,
                                .gpio_num = PIN_BL,
                                .channel = LEDC_CHANNEL_0,
                                .timer_sel = LEDC_TIMER_0,
                                .duty = cfg.brightness * 1023 / 100};
    CHECK(ledc_timer_config(&timer));
    static frame_t snapshot;
    bool lit = false;
    int back = 1;
    int64_t drawn = -1000;
    uint32_t previous = 0;
    for (;;) {
        lock();
        int64_t now = ms();
        const frame_t *latest = history->count ? &history->frames[history->head] : &snapshot;
        if (latest->seq == previous && now - drawn < 250) {
            unlock();
            delay_ms(12);
            continue;
        }
        view_t view = {.device = cfg.device,
                       .wifi = status.wifi,
                       .mqtt = status.mqtt,
                       .synced = clock_valid(history, now),
                       .sensor = history->state,
                       .result = status.result,
                       .now = now,
                       .regions = regions,
                       .low = cfg.low,
                       .high = cfg.high,
                       .rotation = cfg.lcd_rotation,
                       .pattern = cfg.pattern};
        if (history->count) {
            snapshot = *latest;
        }
        unlock();
        lcd_frame_t *frame = &scan.frames[back];
        render(frame->pixels, &snapshot, &view);
        prepare_scanout(frame);
        atomic_store_explicit(&scan.published, back, memory_order_release);
        // Never write the other buffer until the new one has been scanned.
        int64_t deadline = ms() + 150;
        while (atomic_load_explicit(&scan.completed, memory_order_acquire) != back) {
            if (ms() >= deadline) {
                ESP_LOGW("lcd", "scan timeout, requesting restart at VSYNC");
                CHECK(esp_lcd_rgb_panel_restart(panel));
                deadline = ms() + 1000;
            }
            delay_ms(2);
        }
        if (!lit) {
            CHECK(ledc_channel_config(&bl));
            lit = true;
            ESP_LOGI("lcd", "RGB ready, core=%d, target PCLK=%u Hz, block=%d lines",
                     xPortGetCoreID(), (unsigned)params.timings.pclk_hz, LCD_BLOCK_LINES);
        }
        back ^= 1;
        previous = snapshot.seq;
        drawn = view.now;
        // A static test pattern needs continuous scanout but no further rendering.
        if (view.pattern) {
            vTaskSuspend(NULL);
        }
        delay_ms(8);
    }
}
void lcd_task(void *arg) {
    esp_err_t rc = display();
    ESP_LOGE("lcd", "display stopped: %s", esp_err_to_name(rc));
    vTaskDelete(NULL);
}

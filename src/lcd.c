#include "app.h"
#include "board.h"
#include "render.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"

static bool IRAM_ATTR finished(esp_lcd_panel_handle_t panel, const esp_lcd_rgb_panel_event_data_t *ev,
                               void *ctx) {
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR((TaskHandle_t)ctx, &wake);
    return wake == pdTRUE;
}

static esp_err_t display(void) {
    gpio_set_direction(PIN_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_BL, 0);
    esp_lcd_panel_handle_t panel;
    esp_lcd_rgb_panel_config_t params = LCD_CONFIG;
    gpio_set_direction(params.disp_gpio_num, GPIO_MODE_OUTPUT);
    gpio_set_level(params.disp_gpio_num, params.flags.disp_active_low);
    esp_lcd_rgb_panel_event_callbacks_t cb = {.on_frame_buf_complete = finished};
    uint16_t *fb[2];
#define CHECK(op)                                                                                            \
    do {                                                                                                     \
        esp_err_t rc = (op);                                                                                 \
        if (rc != ESP_OK)                                                                                    \
            return rc;                                                                                       \
    } while (0)
    CHECK(esp_lcd_new_rgb_panel(&params, &panel));
    CHECK(esp_lcd_rgb_panel_register_event_callbacks(panel, &cb, xTaskGetCurrentTaskHandle()));
    CHECK(esp_lcd_rgb_panel_get_frame_buffer(panel, 2, (void **)&fb[0], (void **)&fb[1]));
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
        render(fb[back], &snapshot, &view);
        CHECK(esp_lcd_panel_draw_bitmap(panel, 0, 0, 800, 480, fb[back]));
        // Flush stale notifications after submission. Allow two complete bounce cycles.
        ulTaskNotifyTake(pdTRUE, 0);
        for (int n = 0; n < 2; n++) {
            if (!ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(150))) {
                return ESP_ERR_TIMEOUT;
            }
        }
        if (!lit) {
            CHECK(ledc_channel_config(&bl));
            lit = true;
        }
        back ^= 1;
        previous = snapshot.seq;
        drawn = view.now;
        delay_ms(8);
    }
}
void lcd_task(void *arg) {
    esp_err_t rc = display();
    ESP_LOGE("lcd", "display stopped: %s", esp_err_to_name(rc));
    vTaskDelete(NULL);
}

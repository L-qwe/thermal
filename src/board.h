#pragma once
#define PIN_SDA 8
#define PIN_SCL 9
#define PIN_BL 21
#define PIN_BOOT 0
// YX-043001GC40, timing table 6.1.1, 816 x 496 total.
// Pulse widths inferred from totals. Confirm edge and DISP on the board.
#define LCD_CONFIG                                                                                           \
    {.clk_src = LCD_CLK_SRC_DEFAULT,                                                                         \
     .data_width = 16,                                                                                       \
     .bits_per_pixel = 16,                                                                                   \
     .num_fbs = 2,                                                                                           \
     .bounce_buffer_size_px = 800 * 10,                                                                      \
     .flags.fb_in_psram = 1,                                                                                 \
     .flags.disp_active_low = 0,                                                                             \
     .pclk_gpio_num = 15,                                                                                    \
     .de_gpio_num = 4,                                                                                       \
     .hsync_gpio_num = 6,                                                                                    \
     .vsync_gpio_num = 5,                                                                                    \
     .disp_gpio_num = 7,                                                                                     \
     .data_gpio_nums = {12, 11, 10, 19, 16, 2, 1, 48, 47, 14, 13, 38, 39, 40, 41, 42},                       \
     .timings = {.h_res = 800,                                                                               \
                 .v_res = 480,                                                                               \
                 .pclk_hz = 25000000,                                                                        \
                 .hsync_pulse_width = 4,                                                                     \
                 .hsync_back_porch = 8,                                                                      \
                 .hsync_front_porch = 4,                                                                     \
                 .vsync_pulse_width = 4,                                                                     \
                 .vsync_back_porch = 8,                                                                      \
                 .vsync_front_porch = 4,                                                                     \
                 .flags.pclk_active_neg = 1}}

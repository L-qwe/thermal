#pragma once
#define PIN_SDA 8
#define PIN_SCL 9
#define PIN_BL 21
#define PIN_BOOT 0
// YX-043001GC40, table 6.1.1. Use the specified minimum HFP of 8 clocks.
// 24 MHz / (820 x 496) gives about 59 Hz.
#define LCD_CONFIG                                                                                           \
    {.clk_src = LCD_CLK_SRC_DEFAULT,                                                                         \
     .data_width = 16,                                                                                       \
     .bits_per_pixel = 16,                                                                                   \
     .bounce_buffer_size_px = LCD_W * LCD_BLOCK_LINES,                                                       \
     .flags.no_fb = 1,                                                                                       \
     .flags.disp_active_low = 0,                                                                             \
     .pclk_gpio_num = 15,                                                                                    \
     .de_gpio_num = 4,                                                                                       \
     .hsync_gpio_num = 6,                                                                                    \
     .vsync_gpio_num = 5,                                                                                    \
     .disp_gpio_num = 7,                                                                                     \
     .data_gpio_nums = {12, 11, 10, 19, 16, 2, 1, 48, 47, 14, 13, 38, 39, 40, 41, 42},                       \
     .timings = {.h_res = LCD_W,                                                                             \
                 .v_res = LCD_H,                                                                             \
                 .pclk_hz = 24000000,                                                                        \
                 .hsync_pulse_width = 4,                                                                     \
                 .hsync_back_porch = 8,                                                                      \
                 .hsync_front_porch = 8,                                                                     \
                 .vsync_pulse_width = 4,                                                                     \
                 .vsync_back_porch = 8,                                                                      \
                 .vsync_front_porch = 4,                                                                     \
                 .flags.pclk_active_neg = 1}}

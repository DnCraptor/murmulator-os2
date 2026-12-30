// ST7789 and ILI9341 displays, 320x240
/**
 * Copyright (c) 2020 Raspberry Pi (Trading) Ltd.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include <hardware/clocks.h>
#include <hardware/gpio.h>
#include <pico/stdlib.h>
#include "FreeRTOS.h"
#include "task.h"
#include "video.h"
#include "sys_table.h"
#include "st7789.pio.h"

#define SCREEN_WIDTH 320
#define SCREEN_HEIGHT 240

// 126MHz SPI
#define SERIAL_CLK_DIV 3
#define MADCTL_BGR_PIXEL_ORDER (1<<3)
#define MADCTL_ROW_COLUMN_EXCHANGE (1<<5)
#define MADCTL_COLUMN_ADDRESS_ORDER_SWAP (1<<6)

#ifndef TFT_RST_PIN
#define TFT_RST_PIN 8
#endif

#ifndef TFT_CS_PIN
#define TFT_CS_PIN 6
#endif

#ifndef TFT_LED_PIN
#define TFT_LED_PIN 9
#endif

#ifndef TFT_CLK_PIN
#define TFT_CLK_PIN 13
#endif

#ifndef TFT_DATA_PIN
#define TFT_DATA_PIN 12
#endif

#ifndef TFT_DC_PIN
#define TFT_DC_PIN 10
#endif

static int sm = -1;
static uint offset;
static uint16_t* palette = 0; // R5G6B5
static TaskHandle_t volatile refresh_task = 0;
static volatile bool flash_allowed = true;
static volatile bool stop_request = false;

static const uint8_t init_seq[] = {
    1, 20, 0x01, // Software reset
    1, 10, 0x11, // Exit sleep mode
    2, 2, 0x3a, 0x55, // Set colour mode to 16 bit
#ifdef ILI9341
    // ILI9341
    2, 0, 0x36, MADCTL_ROW_COLUMN_EXCHANGE | MADCTL_BGR_PIXEL_ORDER, // Set MADCTL
#else
    // ST7789
    2, 0, 0x36, MADCTL_COLUMN_ADDRESS_ORDER_SWAP | MADCTL_ROW_COLUMN_EXCHANGE, // Set MADCTL
#endif
    5, 0, 0x2a, 0x00, 0x00, (SCREEN_WIDTH - 1) >> 8, (SCREEN_WIDTH - 1) & 0xff, // CASET: column addresses
    5, 0, 0x2b, 0x00, 0x00, (SCREEN_HEIGHT - 1) >> 8, (SCREEN_HEIGHT - 1) & 0xff, // RASET: row addresses
    1, 2, 0x20, // Inversion OFF
    1, 2, 0x13, // Normal display on, then 10 ms delay
    1, 2, 0x29, // Main screen turn on, then wait 500 ms
    0 // Terminate list
};
// Format: cmd length (including cmd byte), post delay in units of 5 ms, then cmd payload
// Note the delays have been shortened a little

static void __not_in_flash_func(lcd_set_dc_cs)(const bool dc, const bool cs) {
    busy_wait_us(5);
    gpio_put_masked((1u << TFT_DC_PIN) | (1u << TFT_CS_PIN), !!dc << TFT_DC_PIN | !!cs << TFT_CS_PIN);
    busy_wait_us(5);
}

static void __not_in_flash_func(lcd_write_cmd)(const uint8_t* cmd, size_t count) {
    st7789_lcd_wait_idle(PIO_VIDEO, sm);
    lcd_set_dc_cs(0, 0);
    st7789_lcd_put(PIO_VIDEO, sm, *cmd++);
    if (count >= 2) {
        st7789_lcd_wait_idle(PIO_VIDEO, sm);
        lcd_set_dc_cs(1, 0);
        for (size_t i = 0; i < count - 1; ++i)
            st7789_lcd_put(PIO_VIDEO, sm, *cmd++);
    }
    st7789_lcd_wait_idle(PIO_VIDEO, sm);
    lcd_set_dc_cs(1, 1);
}

void __in_hfa() tft_set_palette(uint8_t i, uint32_t color888) {
    if (palette) palette[i] = (color888 >> 8 & 0xF800) | (color888 >> 5 & 0x07E0) | (color888 >> 3 & 0x001F);
}

static void __not_in_flash_func(refresh_lcd)(void) {
    uint8_t line[SCREEN_WIDTH] __attribute__((aligned(4)));
    const uint8_t cmd = 0x2c; // RAMWR, it is started from the begin of the window: all of the screen
    lcd_write_cmd(&cmd, 1);
    st7789_set_pixel_mode(PIO_VIDEO, sm, true);
    lcd_set_dc_cs(1, 0);
    for (uint32_t y = 0; y < SCREEN_HEIGHT; ++y) {
        vTaskSuspendAll(); // the renderer and its data may be removed by other task
        const video_renderer_fn renderer = video_renderer;
        const bool visible = renderer && renderer(line, y);
        xTaskResumeAll();
        if (!visible) video_fill(line, video_bgcolor, SCREEN_WIDTH);
        for (uint32_t x = 0; x < SCREEN_WIDTH; ++x) {
            st7789_lcd_put_pixel(PIO_VIDEO, sm, palette[line[x]]);
        }
    }
    st7789_lcd_wait_idle(PIO_VIDEO, sm);
    lcd_set_dc_cs(1, 1);
    st7789_set_pixel_mode(PIO_VIDEO, sm, false);
}

static void __not_in_flash_func(tft_refresh)(void* pv) {
    while (!stop_request) {
        refresh_lcd();
        flash_allowed = true;
        vTaskDelay(20);
        flash_allowed = false;
    }
    flash_allowed = true;
    refresh_task = 0;
    vTaskDelete(NULL);
}

void suspend_tft_refresh(void) {
    if (refresh_task) {
        while (!flash_allowed) {
            taskYIELD();
        }
        vTaskSuspend(refresh_task);
    }
}

bool __in_hfa() tft_start(void) {
    palette = (uint16_t*)video_malloc(256 * sizeof(uint16_t));
    if (!palette) return false;
    for (int i = 0; i < 200; ++i) { // --RRGGBB, as for VGA
        tft_set_palette(i, (i >> 4 & 3) * 0x550000 | (i >> 2 & 3) * 0x5500 | (i & 3) * 0x55);
    }
    for (int i = 0; i < 16; ++i) tft_set_palette(200 + i, video_text_colors[i]);
    for (int i = 216; i < 256; ++i) tft_set_palette(i, 0);
    video_bgcolor = 255;

    offset = pio_add_program(PIO_VIDEO, &st7789_lcd_program);
    sm = pio_claim_unused_sm(PIO_VIDEO, true);
    st7789_lcd_program_init(PIO_VIDEO, sm, offset, TFT_DATA_PIN, TFT_CLK_PIN, 1.0f);
    tft_reclock();

    gpio_init(TFT_CS_PIN);
    gpio_init(TFT_DC_PIN);
    gpio_init(TFT_RST_PIN);
    gpio_init(TFT_LED_PIN);
    gpio_set_dir(TFT_CS_PIN, GPIO_OUT);
    gpio_set_dir(TFT_DC_PIN, GPIO_OUT);
    gpio_set_dir(TFT_RST_PIN, GPIO_OUT);
    gpio_set_dir(TFT_LED_PIN, GPIO_OUT);

    gpio_put(TFT_CS_PIN, 1);
    gpio_put(TFT_RST_PIN, 1);
    for (const uint8_t* cmd = init_seq; *cmd; cmd += *cmd + 2) {
        lcd_write_cmd(cmd + 2, *cmd);
        sleep_ms(cmd[1] * 5);
    }
    gpio_put(TFT_LED_PIN, 1);

    stop_request = false;
    flash_allowed = false;
    TaskHandle_t task;
    if (xTaskCreate(tft_refresh, "tft", 1024/*x4=4096*/, NULL, configMAX_PRIORITIES - 1, &task) != pdPASS) return false;
    refresh_task = task;
    return true;
}

void __in_hfa() tft_stop(void) {
    if (!palette) return; // it was not started
    stop_request = true;
    while (refresh_task) vTaskDelay(1);
    pio_sm_set_enabled(PIO_VIDEO, sm, false);
    pio_remove_program(PIO_VIDEO, &st7789_lcd_program, offset);
    pio_sm_unclaim(PIO_VIDEO, sm);
    sm = -1;
    gpio_deinit(TFT_CS_PIN);
    gpio_deinit(TFT_DC_PIN);
    gpio_deinit(TFT_RST_PIN);
    gpio_deinit(TFT_LED_PIN);
    gpio_deinit(TFT_DATA_PIN);
    gpio_deinit(TFT_CLK_PIN);
    vPortFree(palette);
    palette = 0;
}

// SERIAL_CLK_DIV is for 252 MHz: keep the same SPI clock for the new clk_sys
void tft_reclock(void) {
    if (sm < 0) return;
    uint32_t div = clock_get_hz(clk_sys) / (252000000 / 256) * SERIAL_CLK_DIV; // 8 bits of the fraction
    if (div < 256) div = 256;
    pio_sm_set_clkdiv_int_frac(PIO_VIDEO, sm, div >> 8, div & 0xFF);
}

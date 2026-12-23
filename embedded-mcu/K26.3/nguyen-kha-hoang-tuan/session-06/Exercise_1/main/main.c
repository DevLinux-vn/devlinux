/**
 * Exercise_1 — Driving the ST7796U Display Over SPI (480x320 Landscape, RGB565)
 * Target: ESP32-S3
 * Module: LCD Wiki 3.5" IPS SPI Module (MSP3525 / MSP3526)
 *
 * Initialisation sequence and register values adapted from:
 *   1. Sitronix ST7796S/ST7796U Datasheet (v1.0) — Section 9 (Command Description)
 *      & Section 10 (Reset Timing / Sleep Out Timing).
 *   2. LCD Wiki MSP3525/MSP3526 Official Demo Code:
 *      https://www.lcdwiki.com/3.5inch_IPS_SPI_Module_ST7796
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "ST7796";

/* ==========================================================================
 * Hardware Pinout & SPI Configuration Constants
 * ========================================================================== */
#define LCD_SPI_HOST            SPI2_HOST
#define LCD_SPI_CLOCK_HZ        (20 * 1000 * 1000)  /* 20 MHz, SPI Mode 0 */
#define LCD_SPI_MODE            0

#define PIN_NUM_MOSI            GPIO_NUM_11         /* SDI (MOSI) */
#define PIN_NUM_MISO            GPIO_NUM_13         /* SDO (MISO) */
#define PIN_NUM_SCLK            GPIO_NUM_12         /* SCK        */
#define PIN_NUM_CS              GPIO_NUM_10         /* LCD_CS     */
#define PIN_NUM_RS              GPIO_NUM_9          /* LCD_RS (D/CX) */
#define PIN_NUM_RST             GPIO_NUM_14         /* LCD_RST    */
#define PIN_NUM_LED             GPIO_NUM_2          /* Backlight (HIGH = ON) */

#define LCD_RS_CMD_LEVEL        0                   /* LOW  = Command byte */
#define LCD_RS_DATA_LEVEL       1                   /* HIGH = Parameter / Pixel data */
#define LCD_LED_ON_LEVEL        1

/* ==========================================================================
 * Display Geometry & Buffering Constants
 * ========================================================================== */
#define LCD_WIDTH               480
#define LCD_HEIGHT              320
#define LCD_BYTES_PER_PIXEL     2                   /* RGB565 = 16 bits/pixel */

/*
 * Chunk size choice: 16 scanlines (480 * 16 = 7,680 pixels = 15,360 bytes).
 * - Fits comfortably in internal DMA-capable SRAM (~15 KB).
 * - Under the 32 KB (262,144-bit) single-descriptor DMA transfer limit on
 *   ESP32-S3 GDMA, minimizing descriptor chaining overhead while reducing
 *   a full 480x320 frame (307,200 bytes) to exactly 20 polling transactions.
 */
#define LCD_CHUNK_LINES         16
#define LCD_CHUNK_PIXELS        (LCD_WIDTH * LCD_CHUNK_LINES)
#define LCD_CHUNK_BYTES         (LCD_CHUNK_PIXELS * LCD_BYTES_PER_PIXEL)
#define LCD_MAX_TRANSFER_SZ     LCD_CHUNK_BYTES

/* ==========================================================================
 * ST7796U Command & Register Constants
 * ========================================================================== */
#define ST7796_CMD_SWRESET      0x01    /* Software Reset */
#define ST7796_CMD_SLPOUT       0x11    /* Sleep Out */
#define ST7796_CMD_INVOFF       0x20    /* Display Inversion Off */
#define ST7796_CMD_INVON        0x21    /* Display Inversion On (required for IPS) */
#define ST7796_CMD_DISPON       0x29    /* Display On */
#define ST7796_CMD_CASET        0x2A    /* Column Address Set */
#define ST7796_CMD_RASET        0x2B    /* Row Address Set */
#define ST7796_CMD_RAMWR        0x2C    /* Memory Write */
#define ST7796_CMD_MADCTL       0x36    /* Memory Data Access Control */
#define ST7796_CMD_COLMOD       0x3A    /* Interface Pixel Format */

/* Vendor Extended Command Registers (LCD Wiki MSP3525/MSP3526 reference) */
#define ST7796_CMD_CSCON        0xF0    /* Command Set Control */
#define ST7796_CMD_DIC          0xB4    /* Display Inversion Control */
#define ST7796_CMD_EM           0xB7    /* Entry Mode Set */
#define ST7796_CMD_DOCA         0xE8    /* Display Output Ctrl Adjust */
#define ST7796_CMD_PWR1         0xC0    /* Power Control 1 */
#define ST7796_CMD_PWR2         0xC1    /* Power Control 2 */
#define ST7796_CMD_PWR3         0xC2    /* Power Control 3 */
#define ST7796_CMD_VCMPCTL      0xC5    /* VCOM Control */
#define ST7796_CMD_PGC          0xE0    /* Positive Gamma Control */
#define ST7796_CMD_NGC          0xE1    /* Negative Gamma Control */

/*
 * MADCTL (0x36) Bit Definitions:
 *   Bit 7 (MY)  : Row Address Order
 *   Bit 6 (MX)  : Column Address Order
 *   Bit 5 (MV)  : Row / Column Exchange (1 = Landscape 480x320)
 *   Bit 4 (ML)  : Vertical Refresh Order
 *   Bit 3 (BGR) : RGB-BGR Order (0 = RGB, 1 = BGR)
 *   Bit 2 (MH)  : Horizontal Refresh Order
 *
 * Colour-order note:
 * The ST7796U internal subpixel wiring on the MSP3525/MSP3526 IPS glass is BGR.
 * When sending standard RGB565 words (R in bits [15:11], G in [10:5], B in [4:0]),
 * setting the BGR bit (0x08) instructs the controller to swap R and B channels
 * in hardware so that 0xF800 renders as Red and 0x001F renders as Blue.
 * Combined with MV=1 (0x20) for 480x320 landscape: MADCTL = 0x28.
 * (Use 0xE8 for 180-degree rotated landscape if MY|MX|MV|BGR is desired).
 */
#define ST7796_MADCTL_MY        0x80
#define ST7796_MADCTL_MX        0x40
#define ST7796_MADCTL_MV        0x20
#define ST7796_MADCTL_BGR       0x08
#define ST7796_MADCTL_LANDSCAPE (ST7796_MADCTL_MV | ST7796_MADCTL_BGR) /* 0x28 */

#define ST7796_COLMOD_16BIT     0x55    /* 16-bit/pixel (RGB565) for SPI & RGB */

/* ==========================================================================
 * RGB565 Colour Constants (Standard 16-bit values before big-endian byte swap)
 * ========================================================================== */
#define COLOUR_RED              0xF800
#define COLOUR_GREEN            0x07E0
#define COLOUR_BLUE             0x001F
#define COLOUR_WHITE            0xFFFF
#define COLOUR_BLACK            0x0000

/* Timing Constants */
#define BAR_DISPLAY_TIME_MS     3000
#define CYCLE_COLOUR_TIME_MS    1000

/* Static DMA-capable pixel chunk buffer */
static DMA_ATTR uint16_t s_pixel_buf[LCD_CHUNK_PIXELS];

/* ==========================================================================
 * Low-Level SPI Command & Data Helpers (Sole controllers of LCD_RS)
 * ========================================================================== */

/**
 * @brief Send a single 8-bit command byte to the ST7796U.
 *        Drives LCD_RS LOW before transmitting.
 */
static void lcd_write_cmd(spi_device_handle_t spi, uint8_t cmd)
{
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_RS, LCD_RS_CMD_LEVEL));

    spi_transaction_t t = {
        .length    = 8,             /* 8 bits */
        .tx_buffer = &cmd,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(spi, &t));
}

/**
 * @brief Send an arbitrary buffer of parameter or pixel data bytes to the ST7796U.
 *        Drives LCD_RS HIGH before transmitting.
 */
static void lcd_write_data(spi_device_handle_t spi, const void *data, size_t len_bytes)
{
    if (len_bytes == 0 || data == NULL) {
        return;
    }

    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_RS, LCD_RS_DATA_LEVEL));

    spi_transaction_t t = {
        .length    = len_bytes * 8, /* length is specified in bits */
        .tx_buffer = data,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(spi, &t));
}

/**
 * @brief Convenience wrapper to send a command followed by a small parameter array.
 */
static void lcd_send_cmd_params(spi_device_handle_t spi, uint8_t cmd, const uint8_t *params, size_t param_len)
{
    lcd_write_cmd(spi, cmd);
    if (param_len > 0 && params != NULL) {
        lcd_write_data(spi, params, param_len);
    }
}

/* ==========================================================================
 * Hardware Reset & Controller Initialisation
 * ========================================================================== */

static void lcd_hw_reset(void)
{
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_RST, 1));
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_RST, 0));
    vTaskDelay(pdMS_TO_TICKS(20));  /* Datasheet min pulse width is 10 us; 20 ms is standard */
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_RST, 1));
    vTaskDelay(pdMS_TO_TICKS(120)); /* Wait >= 120 ms for internal blocks to stabilize */
}

/**
 * @brief Initialise the ST7796U controller for 480x320 landscape RGB565 operation.
 *        Register sequence cited from LCD Wiki MSP3525/MSP3526 ST7796 reference code
 *        and Sitronix ST7796U datasheet.
 */
static void lcd_init(spi_device_handle_t spi)
{
    /* 1. Hardware reset */
    lcd_hw_reset();

    /* 2. Software reset & mandatory recovery delay (>= 120 ms before SLPOUT) */
    lcd_write_cmd(spi, ST7796_CMD_SWRESET);
    vTaskDelay(pdMS_TO_TICKS(120));

    /* 3. Exit Sleep Mode & wait >= 120 ms for DC-DC converters and oscillator */
    lcd_write_cmd(spi, ST7796_CMD_SLPOUT);
    vTaskDelay(pdMS_TO_TICKS(120));

    /* 4. Unlock Command Set 2 (Vendor extended register access) */
    lcd_send_cmd_params(spi, ST7796_CMD_CSCON, (const uint8_t[]){0xC3}, 1);
    lcd_send_cmd_params(spi, ST7796_CMD_CSCON, (const uint8_t[]){0x96}, 1);

    /* 5. Memory Data Access Control: Landscape (MV=1) + BGR colour order (BGR=1) */
    lcd_send_cmd_params(spi, ST7796_CMD_MADCTL, (const uint8_t[]){ST7796_MADCTL_LANDSCAPE}, 1);

    /* 6. Interface Pixel Format: 16-bit RGB565 (0x55) */
    lcd_send_cmd_params(spi, ST7796_CMD_COLMOD, (const uint8_t[]){ST7796_COLMOD_16BIT}, 1);

    /* 7. Vendor panel timing, power, VCOM, and gamma calibration (MSP3525/MSP3526) */
    lcd_send_cmd_params(spi, ST7796_CMD_DIC,     (const uint8_t[]){0x01}, 1); /* 1-dot inversion */
    lcd_send_cmd_params(spi, ST7796_CMD_EM,      (const uint8_t[]){0xC6}, 1);
    lcd_send_cmd_params(spi, ST7796_CMD_DOCA,    (const uint8_t[]){0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33}, 8);
    lcd_send_cmd_params(spi, ST7796_CMD_PWR1,    (const uint8_t[]){0x80, 0x45}, 2);
    lcd_send_cmd_params(spi, ST7796_CMD_PWR2,    (const uint8_t[]){0x13}, 1);
    lcd_send_cmd_params(spi, ST7796_CMD_PWR3,    (const uint8_t[]){0xA7}, 1);
    lcd_send_cmd_params(spi, ST7796_CMD_VCMPCTL, (const uint8_t[]){0x1C}, 1);

    lcd_send_cmd_params(spi, ST7796_CMD_PGC,
        (const uint8_t[]){0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F, 0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B}, 14);
    lcd_send_cmd_params(spi, ST7796_CMD_NGC,
        (const uint8_t[]){0xE0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2B, 0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B}, 14);

    /* 8. Lock Command Set 2 */
    lcd_send_cmd_params(spi, ST7796_CMD_CSCON, (const uint8_t[]){0x3C}, 1);
    lcd_send_cmd_params(spi, ST7796_CMD_CSCON, (const uint8_t[]){0x69}, 1);

    /*
     * 9. Display Inversion ON (0x21).
     * Note: IPS panels on MSP3525/MSP3526 are normally-black and require INVON
     * for accurate colour reproduction (otherwise white and black are inverted).
     */
    lcd_write_cmd(spi, ST7796_CMD_INVON);
    vTaskDelay(pdMS_TO_TICKS(10));

    /* 10. Turn Display ON */
    lcd_write_cmd(spi, ST7796_CMD_DISPON);
    vTaskDelay(pdMS_TO_TICKS(50));

    /* 11. Enable Backlight */
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_LED, LCD_LED_ON_LEVEL));
}

/* ==========================================================================
 * Window Addressing & Rectangle Fill Helpers
 * ========================================================================== */

/**
 * @brief Define the active GRAM drawing window [x0..x1, y0..y1] (inclusive)
 *        and issue RAMWR so subsequent data writes stream pixels into the window.
 *        Coordinates are sent high byte first (big-endian).
 */
static void lcd_set_window(spi_device_handle_t spi, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    const uint8_t caset_data[4] = {
        (uint8_t)(x0 >> 8), (uint8_t)(x0 & 0xFF),
        (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF),
    };
    const uint8_t raset_data[4] = {
        (uint8_t)(y0 >> 8), (uint8_t)(y0 & 0xFF),
        (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF),
    };

    lcd_write_cmd(spi, ST7796_CMD_CASET);
    lcd_write_data(spi, caset_data, sizeof(caset_data));

    lcd_write_cmd(spi, ST7796_CMD_RASET);
    lcd_write_data(spi, raset_data, sizeof(raset_data));

    lcd_write_cmd(spi, ST7796_CMD_RAMWR);
}

/**
 * @brief Fill a rectangle [x, y, w, h] with a solid RGB565 colour.
 *        Used for both partial rectangles and full-screen fills.
 */
static void lcd_fill_rect(spi_device_handle_t spi, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t colour)
{
    if (w == 0 || h == 0 || x >= LCD_WIDTH || y >= LCD_HEIGHT) {
        return;
    }

    /* Clamp rectangle to display bounds */
    if ((uint32_t)x + w > LCD_WIDTH) {
        w = LCD_WIDTH - x;
    }
    if ((uint32_t)y + h > LCD_HEIGHT) {
        h = LCD_HEIGHT - y;
    }

    uint16_t x1 = x + w - 1;
    uint16_t y1 = y + h - 1;

    lcd_set_window(spi, x, y, x1, y1);

    /*
     * ESP32-S3 is little-endian, whereas ST7796U expects RGB565 pixels high byte
     * first (big-endian) over the SPI wire. Byte-swap the 16-bit colour once
     * before populating the DMA chunk buffer.
     */
    uint16_t colour_be = __builtin_bswap16(colour);

    uint32_t total_pixels = (uint32_t)w * (uint32_t)h;
    uint32_t buf_fill_count = (total_pixels < LCD_CHUNK_PIXELS) ? total_pixels : LCD_CHUNK_PIXELS;

    for (uint32_t i = 0; i < buf_fill_count; i++) {
        s_pixel_buf[i] = colour_be;
    }

    uint32_t remaining = total_pixels;
    while (remaining > 0) {
        uint32_t batch_pixels = (remaining > LCD_CHUNK_PIXELS) ? LCD_CHUNK_PIXELS : remaining;
        lcd_write_data(spi, s_pixel_buf, batch_pixels * LCD_BYTES_PER_PIXEL);
        remaining -= batch_pixels;
    }
}

/* ==========================================================================
 * Application Entry Point
 * ========================================================================== */

void app_main(void)
{
    ESP_LOGI(TAG, "Configuring control GPIOs (RS, RST, LED)");

    const gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << PIN_NUM_RS) | (1ULL << PIN_NUM_RST) | (1ULL << PIN_NUM_LED),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    /* Start with backlight off until controller GRAM is initialised */
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_LED, 0));
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_RS, LCD_RS_CMD_LEVEL));
    ESP_ERROR_CHECK(gpio_set_level(PIN_NUM_RST, 1));

    ESP_LOGI(TAG, "Initialising SPI2_HOST bus");

    const spi_bus_config_t buscfg = {
        .mosi_io_num     = PIN_NUM_MOSI,
        .miso_io_num     = PIN_NUM_MISO,
        .sclk_io_num     = PIN_NUM_SCLK,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = LCD_MAX_TRANSFER_SZ,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));

    const spi_device_interface_config_t devcfg = {
        .clock_speed_hz = LCD_SPI_CLOCK_HZ,
        .mode           = LCD_SPI_MODE,
        .spics_io_num   = PIN_NUM_CS,
        .queue_size     = 1,
    };

    spi_device_handle_t spi = NULL;
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_SPI_HOST, &devcfg, &spi));

    ESP_LOGI(TAG, "Initialising ST7796U display controller (480x320 landscape)");
    lcd_init(spi);

    /*
     * Step 2: Three horizontal bars (Red, Green, Blue from top to bottom)
     * covering the 480x320 screen in roughly equal thirds (106, 107, 107 px) for 3 s.
     */
    ESP_LOGI(TAG, "Drawing RGB horizontal bars for %d ms", BAR_DISPLAY_TIME_MS);
    const uint16_t bar1_h = LCD_HEIGHT / 3;                 /* 106 px (y: 0..105)   */
    const uint16_t bar2_h = (LCD_HEIGHT - bar1_h) / 2;      /* 107 px (y: 106..212) */
    const uint16_t bar3_h = LCD_HEIGHT - bar1_h - bar2_h;   /* 107 px (y: 213..319) */

    lcd_fill_rect(spi, 0, 0,              LCD_WIDTH, bar1_h, COLOUR_RED);
    lcd_fill_rect(spi, 0, bar1_h,         LCD_WIDTH, bar2_h, COLOUR_GREEN);
    lcd_fill_rect(spi, 0, bar1_h + bar2_h, LCD_WIDTH, bar3_h, COLOUR_BLUE);

    vTaskDelay(pdMS_TO_TICKS(BAR_DISPLAY_TIME_MS));

    /*
     * Step 3: Cycle full-screen Red -> Green -> Blue -> White -> Black,
     * 1 s per colour, continuously using the same lcd_fill_rect() helper.
     */
    static const struct {
        const char *name;
        uint16_t    colour;
    } cycle_colours[] = {
        { "RED",   COLOUR_RED   },
        { "GREEN", COLOUR_GREEN },
        { "BLUE",  COLOUR_BLUE  },
        { "WHITE", COLOUR_WHITE },
        { "BLACK", COLOUR_BLACK },
    };
    const size_t num_colours = sizeof(cycle_colours) / sizeof(cycle_colours[0]);

    ESP_LOGI(TAG, "Starting continuous full-screen colour cycle");
    while (true) {
        for (size_t i = 0; i < num_colours; i++) {
            ESP_LOGI(TAG, "Full-screen fill: %s (0x%04X)", cycle_colours[i].name, cycle_colours[i].colour);
            lcd_fill_rect(spi, 0, 0, LCD_WIDTH, LCD_HEIGHT, cycle_colours[i].colour);
            vTaskDelay(pdMS_TO_TICKS(CYCLE_COLOUR_TIME_MS));
        }
    }
}
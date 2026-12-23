/*
 * Session 06 - Exercise_1: Driving the ST7796U display over SPI
 *
 * Board   : ESP32-S3-DevKitC-1
 * Module  : LCD Wiki 3.5" IPS SPI (MSP3525/MSP3526), ST7796U, 480x320, RGB565
 * Bus     : SPI2_HOST, mode 0, 20 MHz, polling transfers (no esp_lcd API)
 * Pins    : SCK=12 MOSI=11 MISO=13 CS=10 RS(DC)=9 RST=14 LED(BL)=2
 *
 * Init sequence source: ST7796U datasheet + LCD Wiki vendor demo (minimal
 * bring-up: HW reset, SWRESET, SLPOUT, MADCTL, COLMOD, INVON, DISPON).
 *
 * Colour-order note: MADCTL = 0x28 (MV | BGR). The BGR bit (0x08) is set so
 * that RGB565 0xF800 appears red on this panel. If red and blue appear
 * swapped on another module, toggle MADCTL_BGR.
 */

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "ST7796";

/* ---------- Pins ---------- */
#define LCD_HOST        SPI2_HOST
#define PIN_MOSI        11
#define PIN_MISO        13
#define PIN_SCLK        12
#define PIN_CS          10
#define PIN_DC          9           /* LCD_RS */
#define PIN_RST         14
#define PIN_BL          2           /* HIGH = backlight on */

/* ---------- SPI ---------- */
#define LCD_SPI_CLOCK_HZ    (20 * 1000 * 1000)
#define LCD_SPI_MODE        0
#define LCD_QUEUE_SIZE      1

/* ---------- Panel size (landscape) ---------- */
#define LCD_WIDTH           480
#define LCD_HEIGHT          320

/* ---------- Pixel buffer ---------- */
/* 2048 pixels x 2 bytes = 4096 bytes per SPI transfer (see notes) */
#define LCD_CHUNK_PIXELS    2048
#define LCD_CHUNK_BYTES     (LCD_CHUNK_PIXELS * 2)

/* ---------- ST7796 commands ---------- */
#define CMD_SWRESET     0x01
#define CMD_SLPOUT      0x11
#define CMD_INVON       0x21
#define CMD_DISPON      0x29
#define CMD_CASET       0x2A
#define CMD_RASET       0x2B
#define CMD_RAMWR       0x2C
#define CMD_MADCTL      0x36
#define CMD_COLMOD      0x3A

/* MADCTL bits */
#define MADCTL_MY       0x80
#define MADCTL_MX       0x40
#define MADCTL_MV       0x20        /* row/column exchange -> landscape */
#define MADCTL_BGR      0x08        /* colour order */
#define MADCTL_LANDSCAPE (MADCTL_MV | MADCTL_BGR)   /* 0x28 */

#define COLMOD_RGB565   0x55

/* Set to 1 if colours look inverted (typical for IPS panels) */
#define LCD_USE_INVON   1

/* ---------- RGB565 colours ---------- */
#define COLOR_RED       0xF800
#define COLOR_GREEN     0x07E0
#define COLOR_BLUE      0x001F
#define COLOR_WHITE     0xFFFF
#define COLOR_BLACK     0x0000

#define BAR_HEIGHT      (LCD_HEIGHT / 3)

static spi_device_handle_t s_spi = NULL;
static uint8_t *s_chunk = NULL;     /* DMA-capable pixel buffer */

/* ---------- Low-level helpers (only these touch LCD_RS) ---------- */
static void lcd_write_cmd(uint8_t cmd)
{
    gpio_set_level(PIN_DC, 0);                  /* LOW = command */
    spi_transaction_t t = {
        .length = 8,
        .tx_buffer = &cmd,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, &t));
}

static void lcd_write_data(const void *data, size_t len)
{
    if (len == 0) {
        return;
    }
    gpio_set_level(PIN_DC, 1);                  /* HIGH = data */
    spi_transaction_t t = {
        .length = len * 8,                      /* length is in BITS */
        .tx_buffer = data,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, &t));
}

static void lcd_write_cmd_data(uint8_t cmd, const uint8_t *data, size_t len)
{
    lcd_write_cmd(cmd);
    lcd_write_data(data, len);
}

/* ---------- Window + fill ---------- */
static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    uint8_t col[4] = { x0 >> 8, x0 & 0xFF, x1 >> 8, x1 & 0xFF };   /* high byte first */
    uint8_t row[4] = { y0 >> 8, y0 & 0xFF, y1 >> 8, y1 & 0xFF };

    lcd_write_cmd_data(CMD_CASET, col, sizeof(col));
    lcd_write_cmd_data(CMD_RASET, row, sizeof(row));
    lcd_write_cmd(CMD_RAMWR);                   /* following data = pixels */
}

static void lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t colour)
{
    if (w == 0 || h == 0 || x >= LCD_WIDTH || y >= LCD_HEIGHT) {
        return;
    }
    if (x + w > LCD_WIDTH)  { w = LCD_WIDTH - x; }      /* clip */
    if (y + h > LCD_HEIGHT) { h = LCD_HEIGHT - y; }

    uint32_t total = (uint32_t)w * h;
    uint32_t fill_px = total < LCD_CHUNK_PIXELS ? total : LCD_CHUNK_PIXELS;

    /* Fill the chunk once, RGB565 high byte first */
    for (uint32_t i = 0; i < fill_px; i++) {
        s_chunk[2 * i]     = colour >> 8;
        s_chunk[2 * i + 1] = colour & 0xFF;
    }

    lcd_set_window(x, y, x + w - 1, y + h - 1);

    while (total > 0) {
        uint32_t n = total < LCD_CHUNK_PIXELS ? total : LCD_CHUNK_PIXELS;
        lcd_write_data(s_chunk, n * 2);
        total -= n;
    }
}

static void lcd_fill_screen(uint16_t colour)
{
    lcd_fill_rect(0, 0, LCD_WIDTH, LCD_HEIGHT, colour);
}

/* ---------- Init ---------- */
static void lcd_gpio_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_DC) | (1ULL << PIN_RST) | (1ULL << PIN_BL),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    ESP_ERROR_CHECK(gpio_set_level(PIN_BL, 0));     /* backlight off until ready */
}

static void lcd_spi_init(void)
{
    spi_bus_config_t buscfg = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = PIN_MISO,
        .sclk_io_num = PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_CHUNK_BYTES,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = LCD_SPI_CLOCK_HZ,
        .mode = LCD_SPI_MODE,
        .spics_io_num = PIN_CS,
        .queue_size = LCD_QUEUE_SIZE,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &devcfg, &s_spi));

    s_chunk = heap_caps_malloc(LCD_CHUNK_BYTES, MALLOC_CAP_DMA);
    assert(s_chunk != NULL);
}

static void lcd_hw_reset(void)
{
    ESP_ERROR_CHECK(gpio_set_level(PIN_RST, 1));
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_ERROR_CHECK(gpio_set_level(PIN_RST, 0));
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_ERROR_CHECK(gpio_set_level(PIN_RST, 1));
    vTaskDelay(pdMS_TO_TICKS(120));             /* wait for controller to wake */
}

static void lcd_init(void)
{
    lcd_hw_reset();

    lcd_write_cmd(CMD_SWRESET);
    vTaskDelay(pdMS_TO_TICKS(120));

    lcd_write_cmd(CMD_SLPOUT);
    vTaskDelay(pdMS_TO_TICKS(120));             /* mandatory after sleep out */

    uint8_t madctl = MADCTL_LANDSCAPE;
    lcd_write_cmd_data(CMD_MADCTL, &madctl, 1);

    uint8_t colmod = COLMOD_RGB565;
    lcd_write_cmd_data(CMD_COLMOD, &colmod, 1);

#if LCD_USE_INVON
    lcd_write_cmd(CMD_INVON);
#endif

    lcd_fill_screen(COLOR_BLACK);               /* clear RAM before showing */
    lcd_write_cmd(CMD_DISPON);
    vTaskDelay(pdMS_TO_TICKS(20));

    ESP_ERROR_CHECK(gpio_set_level(PIN_BL, 1));
}

/* ---------- Demo ---------- */
static void show_bars(void)
{
    lcd_fill_rect(0, 0,              LCD_WIDTH, BAR_HEIGHT,                      COLOR_RED);
    lcd_fill_rect(0, BAR_HEIGHT,     LCD_WIDTH, BAR_HEIGHT,                      COLOR_GREEN);
    lcd_fill_rect(0, 2 * BAR_HEIGHT, LCD_WIDTH, LCD_HEIGHT - 2 * BAR_HEIGHT,     COLOR_BLUE);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Init ST7796 (MOSI=%d SCLK=%d CS=%d DC=%d RST=%d BL=%d)",
             PIN_MOSI, PIN_SCLK, PIN_CS, PIN_DC, PIN_RST, PIN_BL);

    lcd_gpio_init();
    lcd_spi_init();
    lcd_init();
    ESP_LOGI(TAG, "ST7796 ready (%dx%d)", LCD_WIDTH, LCD_HEIGHT);

    show_bars();
    vTaskDelay(pdMS_TO_TICKS(3000));

    static const uint16_t colours[] = { COLOR_RED, COLOR_GREEN, COLOR_BLUE, COLOR_WHITE, COLOR_BLACK };
    static const char *names[] = { "RED", "GREEN", "BLUE", "WHITE", "BLACK" };

    while (1) {
        for (int i = 0; i < 5; i++) {
            ESP_LOGI(TAG, "Fill %s", names[i]);
            lcd_fill_screen(colours[i]);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
}
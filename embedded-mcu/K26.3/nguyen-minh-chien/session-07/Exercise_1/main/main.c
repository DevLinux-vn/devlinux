/*
 * Exercise_1 - Reading the FT6336U capacitive touch panel over I2C
 *              and drawing a touch trail on the 480x320 ST7796 display.
 *
 * Everything is in this single file (ST7796 display driver + FT6336U touch).
 * Wiring (display = Session 06):
 *   LCD: MOSI=11 SCLK=12 CS=10 DC=9 RST=14 BLK=2 (backlight driven HIGH = always on)
 *   Touch: CTP_SDA=GPIO4, CTP_SCL=GPIO5, CTP_RST=GPIO6 (active LOW),
 *          CTP_INT=GPIO7 (wired, unused)
 *
 * TOUCH -> DISPLAY MAPPING (landscape 480x320)
 * --------------------------------------------
 * FT6336U native orientation is portrait: raw X = 0..319, raw Y = 0..479.
 * Display is landscape:                   screen X = 0..479, screen Y = 0..319.
 * Calibrated mapping (measured on my board, display held in landscape):
 *   observed raw X range: 0 .. 319   (increases top -> bottom)
 *   observed raw Y range: 0 .. 479   (decreases left -> right)
 *   axis swap: YES (TOUCH_SWAP_XY=1): screen_x = raw_y, screen_y = raw_x
 *   invert X:  YES (TOUCH_INVERT_X=1): screen_x = 479 - raw_y
 *   invert Y:  NO  (TOUCH_INVERT_Y=0)
 *   Final: screen_x = 479 - raw_y, screen_y = raw_x
 *   Edge log samples: raw(36,473) = left edge, raw(0,12) = right edge,
 *                     raw(319,478) = bottom-left corner.
 */
#include <stdint.h>
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_err.h"
#include <string.h>
#include "driver/spi_master.h"

static const char *TAG = "TOUCH_TRAIL";

/* ======================= TOUCH (I2C) CONSTANTS ======================= */
#define I2C_PORT_NUM            I2C_NUM_0
#define TOUCH_PIN_SDA           4
#define TOUCH_PIN_SCL           5
#define TOUCH_PIN_RST           6   /* active LOW */
#define I2C_FREQ_HZ             100000   /* raise to 400000 once reads are stable */
#define I2C_TIMEOUT_MS          100

#define FT6336_I2C_ADDR         0x38
#define FT6336_REG_TD_STATUS    0x02   /* touch count; 0x03..0x06 = first point XH,XL,YH,YL */
#define FT6336_REG_CHIP_ID      0xA3
#define FT6336_REG_VENDOR_ID    0xA8

#define FT6336_TOUCH_COUNT_MASK 0x0F
#define FT6336_COORD_HI_MASK    0x0F
#define FT6336_MAX_POINTS       2
#define FT6336_EXPECTED_VENDOR  0x11
#define FT6336_EXPECTED_CHIP    0x64

#define TOUCH_POLL_MS           50
#define ID_READ_RETRIES         5

/* Mapping configuration (see header comment) */
#define TOUCH_SWAP_XY           1
#define TOUCH_INVERT_X          1
#define TOUCH_INVERT_Y          0
#define TOUCH_RAW_MAX_X         319   /* native portrait width  - 1 */
#define TOUCH_RAW_MAX_Y         479   /* native portrait height - 1 */

/* ======================= DISPLAY (ST7796, SPI) ======================= */
#define LCD_HOST        SPI2_HOST
#define LCD_PIN_MOSI    11
#define LCD_PIN_SCLK    12
#define LCD_PIN_CS      10
#define LCD_PIN_DC      9
#define LCD_PIN_RST     14
#define LCD_PIN_BLK     2     /* backlight: set to 1 = always on */
#define LCD_SPI_CLOCK_HZ (40 * 1000 * 1000)

#define LCD_WIDTH       480
#define LCD_HEIGHT      320

#define LCD_MADCTL_LANDSCAPE (0x20 | 0x80 | 0x40 | 0x08)  /* MV|MY|MX|BGR = 0xE8 */

#define COLOR_BLACK     0x0000
#define COLOR_WHITE     0xFFFF
#define SQUARE_SIZE     20
#define COLOR_TRAIL     COLOR_WHITE
#define COLOR_BACKGROUND COLOR_BLACK

static spi_device_handle_t s_spi = NULL;

static void lcd_send_cmd(uint8_t cmd)
{
    gpio_set_level(LCD_PIN_DC, 0);   /* D/C = 0: command */
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = 8;
    t.tx_buffer = &cmd;
    spi_device_polling_transmit(s_spi, &t);
}

static void lcd_send_data(const uint8_t *data, size_t len)
{
    if (len == 0) {
        return;
    }
    gpio_set_level(LCD_PIN_DC, 1);   /* D/C = 1: data */
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = len * 8;
    t.tx_buffer = data;
    spi_device_polling_transmit(s_spi, &t);
}

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{
    lcd_send_cmd(0x2A); /* CASET */
    uint8_t cx[4] = {(uint8_t)(x0 >> 8), (uint8_t)(x0 & 0xFF), (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF)};
    lcd_send_data(cx, sizeof(cx));

    lcd_send_cmd(0x2B); /* RASET */
    uint8_t cy[4] = {(uint8_t)(y0 >> 8), (uint8_t)(y0 & 0xFF), (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF)};
    lcd_send_data(cy, sizeof(cy));

    lcd_send_cmd(0x2C); /* RAMWR */
}

/* Filled rectangle; parts outside the screen are cut off. */
static void lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    if (x >= LCD_WIDTH || y >= LCD_HEIGHT || w == 0 || h == 0) {
        return;
    }
    if ((x + w - 1) >= LCD_WIDTH) {
        w = LCD_WIDTH - x;
    }
    if ((y + h - 1) >= LCD_HEIGHT) {
        h = LCD_HEIGHT - y;
    }

    lcd_set_window(x, y, x + w - 1, y + h - 1);

    uint16_t color_be = (color >> 8) | (color << 8);   /* SPI sends high byte first */
    static uint16_t line_buffer[LCD_WIDTH];
    for (int i = 0; i < w; i++) {
        line_buffer[i] = color_be;
    }
    for (int row = 0; row < h; row++) {
        lcd_send_data((uint8_t *)line_buffer, w * sizeof(uint16_t));
    }
}

static void lcd_fill_screen(uint16_t color)
{
    lcd_fill_rect(0, 0, LCD_WIDTH, LCD_HEIGHT, color);
}

static esp_err_t lcd_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LCD_PIN_DC) | (1ULL << LCD_PIN_RST) | (1ULL << LCD_PIN_BLK),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    gpio_set_level(LCD_PIN_BLK, 1);   /* backlight always ON */

    spi_bus_config_t buscfg = {
        .mosi_io_num = LCD_PIN_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = LCD_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_WIDTH * 2 * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = LCD_SPI_CLOCK_HZ,
        .mode = 0,
        .spics_io_num = LCD_PIN_CS,
        .queue_size = 7,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(LCD_HOST, &devcfg, &s_spi));

    /* Hardware reset */
    gpio_set_level(LCD_PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(LCD_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    lcd_send_cmd(0x01);                 /* software reset */
    vTaskDelay(pdMS_TO_TICKS(150));

    lcd_send_cmd(0x11);                 /* sleep out */
    vTaskDelay(pdMS_TO_TICKS(120));

    lcd_send_cmd(0x3A);                 /* color mode: RGB565 */
    uint8_t colmod = 0x55;
    lcd_send_data(&colmod, 1);

    lcd_send_cmd(0x36);                 /* MADCTL: landscape + BGR */
    uint8_t madctl = LCD_MADCTL_LANDSCAPE;
    lcd_send_data(&madctl, 1);

    lcd_send_cmd(0x21);                 /* inversion ON */
    vTaskDelay(pdMS_TO_TICKS(10));

    lcd_send_cmd(0x13);                 /* normal display mode */
    vTaskDelay(pdMS_TO_TICKS(10));

    lcd_send_cmd(0x29);                 /* display ON */
    vTaskDelay(pdMS_TO_TICKS(50));

    ESP_LOGI(TAG, "ST7796 initialized (%dx%d @ %d MHz)", LCD_WIDTH, LCD_HEIGHT,
             LCD_SPI_CLOCK_HZ / (1000 * 1000));
    return ESP_OK;
}

/* ======================= TOUCH (FT6336U) ======================= */
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;

/* One combined write-then-read transaction (finite timeout) */
static esp_err_t ft6336_read(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, I2C_TIMEOUT_MS);
}

static void ft6336_reset(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << TOUCH_PIN_RST),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(TOUCH_PIN_RST, 0);   /* reset asserted (active LOW) */
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(TOUCH_PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(300));     /* wait for controller firmware to boot */
}

/* Resets, sets up I2C, reads and checks IDs. ESP_OK only if vendor ID matches. */
static esp_err_t ft6336_init(void)
{
    ft6336_reset();

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_PORT_NUM,
        .sda_io_num = TOUCH_PIN_SDA,
        .scl_io_num = TOUCH_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &s_bus));

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = FT6336_I2C_ADDR,
        .scl_speed_hz = I2C_FREQ_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev));

    uint8_t chip_id = 0, vendor_id = 0;
    esp_err_t err = ESP_FAIL;
    for (int attempt = 1; attempt <= ID_READ_RETRIES; attempt++) {
        err = ft6336_read(FT6336_REG_CHIP_ID, &chip_id, 1);
        if (err == ESP_OK) {
            err = ft6336_read(FT6336_REG_VENDOR_ID, &vendor_id, 1);
        }
        if (err == ESP_OK && vendor_id != 0x00) {
            break;
        }
        ESP_LOGW(TAG, "ID read attempt %d/%d: err=%s chip=0x%02X vendor=0x%02X",
                 attempt, ID_READ_RETRIES, esp_err_to_name(err), chip_id, vendor_id);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Read ID failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "Chip ID: 0x%02X (expected 0x%02X), Vendor ID: 0x%02X (expected 0x%02X)",
             chip_id, FT6336_EXPECTED_CHIP, vendor_id, FT6336_EXPECTED_VENDOR);

    if (vendor_id != FT6336_EXPECTED_VENDOR) {
        ESP_LOGE(TAG, "Vendor ID mismatch - not a FocalTech controller, check wiring/module");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (chip_id != FT6336_EXPECTED_CHIP) {
        ESP_LOGW(TAG, "Chip ID differs from documented value; continuing (vendor ID OK)");
    }
    return ESP_OK;
}

/* Reads registers 0x02..0x06 in ONE transaction; returns touch count and raw X/Y of point 1. */
static esp_err_t ft6336_read_touch(uint8_t *count, uint16_t *raw_x, uint16_t *raw_y)
{
    uint8_t d[5] = {0}; /* [0]=TD_STATUS [1]=XH [2]=XL [3]=YH [4]=YL */
    esp_err_t err = ft6336_read(FT6336_REG_TD_STATUS, d, sizeof(d));
    if (err != ESP_OK) {
        return err;
    }

    uint8_t n = d[0] & FT6336_TOUCH_COUNT_MASK;
    if (n > FT6336_MAX_POINTS) {
        n = 0; /* invalid/garbage value */
    }
    *count = n;
    if (n > 0) {
        *raw_x = ((uint16_t)(d[1] & FT6336_COORD_HI_MASK) << 8) | d[2];
        *raw_y = ((uint16_t)(d[3] & FT6336_COORD_HI_MASK) << 8) | d[4];
    }
    return ESP_OK;
}

/* Raw touch coordinates -> landscape screen coordinates */
static void map_touch(uint16_t rx, uint16_t ry, int *sx, int *sy)
{
    int x, y, max_x, max_y;
#if TOUCH_SWAP_XY
    x = ry;
    y = rx;
    max_x = TOUCH_RAW_MAX_Y;
    max_y = TOUCH_RAW_MAX_X;
#else
    x = rx;
    y = ry;
    max_x = TOUCH_RAW_MAX_X;
    max_y = TOUCH_RAW_MAX_Y;
#endif
#if TOUCH_INVERT_X
    x = max_x - x;
#endif
#if TOUCH_INVERT_Y
    y = max_y - y;
#endif
    *sx = x;
    *sy = y;
}

/* Filled square centred on (cx, cy), clamped so it stays fully on screen */
static void draw_square_at(int cx, int cy)
{
    int x0 = cx - SQUARE_SIZE / 2;
    int y0 = cy - SQUARE_SIZE / 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 > LCD_WIDTH - SQUARE_SIZE) x0 = LCD_WIDTH - SQUARE_SIZE;
    if (y0 > LCD_HEIGHT - SQUARE_SIZE) y0 = LCD_HEIGHT - SQUARE_SIZE;
    lcd_fill_rect((uint16_t)x0, (uint16_t)y0, SQUARE_SIZE, SQUARE_SIZE, COLOR_TRAIL);
}

void app_main(void)
{
    /* Setup: ESP_ERROR_CHECK is allowed here */
    ESP_ERROR_CHECK(lcd_init());
    lcd_fill_screen(COLOR_BACKGROUND);
    ESP_ERROR_CHECK(ft6336_init());

    /* Polling loop: no ESP_ERROR_CHECK, errors only warn */
    while (1) {
        uint8_t count = 0;
        uint16_t rx = 0, ry = 0;
        esp_err_t err = ft6336_read_touch(&count, &rx, &ry);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Touch read failed: %s", esp_err_to_name(err));
        } else if (count > 0) {
            int sx, sy;
            map_touch(rx, ry, &sx, &sy);
            ESP_LOGI(TAG, "raw(%u,%u) -> screen(%d,%d)", rx, ry, sx, sy);
            draw_square_at(sx, sy);
        }
        /* no finger: nothing drawn, nothing logged; trail stays on screen */
        vTaskDelay(pdMS_TO_TICKS(TOUCH_POLL_MS));
    }
}
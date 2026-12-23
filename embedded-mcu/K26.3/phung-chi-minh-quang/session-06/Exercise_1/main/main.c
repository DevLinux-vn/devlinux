#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_check.h"

static const char *TAG = "Display_LCD_SPI";

// LCD wiki 3.5 IPS SPI module pinout
#define SPI_SCK_PIN GPIO_NUM_12          // SPI-SCK pin
#define SPI_SDI_MOSI_PIN GPIO_NUM_11     // SPI-MOSI pin
#define SPI_SDO_MISO_PIN GPIO_NUM_13     // SPI-MISO pin
#define LCD_CS_PIN GPIO_NUM_10           // SPI-CS pin
#define LCD_RS_PIN GPIO_NUM_9            // LCD-DC (Data/Command) pin, aka RS-PIN.
#define LCD_RST_PIN GPIO_NUM_14          // LCD-RST (Reset) pin.
#define LCD_BACKLIGHT_LED_PIN GPIO_NUM_2 // HIGH = backlight on, LOW = backlight off
// SPI configuration
#define LCD_SPI_HOST SPI2_HOST
#define LCD_SPI_CLOCK_HZ (20 * 1000 * 1000)
#define LCD_SPI_MODE 0 // SPI mode 0

// One transfer = one chunk of pixels (RGB565, 2 bytes per pixel)
#define LCD_WIDTH 480  // In landscape mode
#define LCD_HEIGHT 320 // In lanscape mode
// #define LCD_CHUNK_ROWS 4
#define LCD_CHUNK_PIXELS (LCD_WIDTH)            //
#define LCD_CHUNK_BYTES (LCD_CHUNK_PIXELS * 2)  // RGB565: 2 byte/pixel
#define LCD_SPI_MAX_TRANSFER_SZ LCD_CHUNK_BYTES // Max transfer luôn >= chunk

// Define Useful command for ST7796
#define SWRESET 0x01
#define SLPOUT 0x11
#define INVON 0x21
#define DISPON 0x29
#define CASET 0x2A
#define RASET 0x2B
#define RAMWR 0x2C
#define MADCTL 0x36
#define COLMOD 0x3A
#define NORON 0x13

#define MADCTL_MY 0x80     // row order
#define MADCTL_MX 0x40     // column order
#define MADCTL_MV 0x20     // row/column exchange (landscape)
#define MADCTL_BGR 0x08    // colour order
#define COLMOD_RGB565 0x55 // 16-bit colour depth

// Colors
#define COLOR_RED 0xF800
#define COLOR_GREEN 0x07E0
#define COLOR_BLUE 0x001F
#define COLOR_WHITE 0xFFFF
#define COLOR_BLACK 0x0000

// Split the screen into 3 horizontal bars (stacked top to bottom)
#define LCD_BAR_H (LCD_HEIGHT / 3)

#define LCD_BAR_1_H LCD_BAR_H
#define LCD_BAR_2_H LCD_BAR_H
#define LCD_BAR_3_H (LCD_HEIGHT - LCD_BAR_1_H - LCD_BAR_2_H)
#define LCD_BAR_1_Y 0
#define LCD_BAR_2_Y (LCD_BAR_1_Y + LCD_BAR_1_H)
#define LCD_BAR_3_Y (LCD_BAR_2_Y + LCD_BAR_2_H)

#define LCD_USE_INVON 1 // unverified on hardware. Display inversion: depends on panel, to be verified on hardware

// Delays (ms). Values to be checked against the ST7796U datasheet / vendor demo.
#define LCD_RESET_PULSE_MS 50     // RST held LOW
#define LCD_RESET_RECOVERY_MS 120 // wait after RST released, before first command
#define LCD_SWRESET_DELAY_MS 10   // datasheet min 5 ms, 10 ms for margin
#define LCD_SLPOUT_DELAY_MS 120   // datasheet min 120 ms
#define LCD_INVON_DELAY_MS 10
#define LCD_NORON_DELAY_MS 10
#define LCD_DISPON_DELAY_MS 10

#define BARS_HOLD_MS 3000
#define COLOR_CYCLE_MS 1000

static spi_device_handle_t s_spi_handle = NULL;

static esp_err_t gpio_control_pins_init(void)
{
    // Configure control GPIO pins (LCD_RS_PIN, LCD_RST_PIN, LCD_BACKLIGHT_LED_PIN)
    gpio_config_t io_conf = {
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    uint64_t pin_mask = 0;
    if (LCD_RS_PIN >= 0)
        pin_mask |= (1ULL << LCD_RS_PIN);
    if (LCD_RST_PIN >= 0)
        pin_mask |= (1ULL << LCD_RST_PIN);
    if (LCD_BACKLIGHT_LED_PIN >= 0)
        pin_mask |= (1ULL << LCD_BACKLIGHT_LED_PIN);

    if (pin_mask > 0)
    {
        io_conf.pin_bit_mask = pin_mask;
        ESP_RETURN_ON_ERROR(gpio_config(&io_conf), TAG, "Failed to configure control gpio pins");
    }

    gpio_set_level(LCD_BACKLIGHT_LED_PIN, 0);

    return ESP_OK;
}
static esp_err_t spi_init(void)
{
    // Print out the configuration for the SPI
    ESP_LOGI(TAG, "Configuring SPI Master (MOSI=%d, MISO=%d, SCLK=%d, CS=%d, %d MHz, Mode %d)",
             SPI_SDI_MOSI_PIN,
             SPI_SDO_MISO_PIN,
             SPI_SCK_PIN,
             LCD_CS_PIN,
             LCD_SPI_CLOCK_HZ / (1000 * 1000),
             LCD_SPI_MODE);

    // Bus configuration
    spi_bus_config_t buscfg = {
        .sclk_io_num = SPI_SCK_PIN,
        .mosi_io_num = SPI_SDI_MOSI_PIN,
        .miso_io_num = SPI_SDO_MISO_PIN,
        .quadhd_io_num = -1,
        .quadwp_io_num = -1,
        .max_transfer_sz = LCD_SPI_MAX_TRANSFER_SZ,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO), TAG, "Failed to initialize SPI bus:");

    // Device interface configuration
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = LCD_SPI_CLOCK_HZ,
        .mode = LCD_SPI_MODE,
        .spics_io_num = LCD_CS_PIN,
        .queue_size = 1,
    };

    ESP_RETURN_ON_ERROR(spi_bus_add_device(LCD_SPI_HOST, &devcfg, &s_spi_handle), TAG, "Failed to add SPI device");

    ESP_LOGI(TAG, "SPI initialized successfully");
    return ESP_OK;
}

static esp_err_t lcd_send_cmd(uint8_t cmd)
{
    ESP_RETURN_ON_ERROR(gpio_set_level(LCD_RS_PIN, 0), TAG, "Failed to set RS low");
    spi_transaction_t t = {.length = 8, .tx_buffer = &cmd};
    ESP_RETURN_ON_ERROR(spi_device_polling_transmit(s_spi_handle, &t), TAG, "Failed to send command");
    return ESP_OK;
}

static esp_err_t lcd_send_data(const uint8_t *data, size_t len) // Send multiple bytes of data to LCD
{
    if (len == 0)
        return ESP_ERR_INVALID_SIZE;

    if (LCD_RS_PIN >= 0)
    {
        gpio_set_level(LCD_RS_PIN, 1); // D/C = 1: Data
    }
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = len * 8;
    t.tx_buffer = data;
    ESP_RETURN_ON_ERROR(spi_device_polling_transmit(s_spi_handle, &t), TAG, "Failed to send data to LCD");
    return ESP_OK;
}

static esp_err_t lcd_init(void)
{
    ESP_ERROR_CHECK(gpio_control_pins_init()); // Initialize control gpio pin for LCD(LCD_RS_PIN, LCD_RST_PIN, LCD_BACKLIGHT_LED_PIN)
    ESP_ERROR_CHECK(spi_init());               // Initialize SPI pin for LCD

    // Hardware reset sequence
    if (LCD_RST_PIN >= 0)
    {
        gpio_set_level(LCD_RST_PIN, 0); // Hold reset
        vTaskDelay(pdMS_TO_TICKS(LCD_RESET_PULSE_MS));
        gpio_set_level(LCD_RST_PIN, 1); // Release reset
        vTaskDelay(pdMS_TO_TICKS(LCD_RESET_RECOVERY_MS));
    }

    // ST7796 initialization sequence
    // Software reset
    lcd_send_cmd(SWRESET);
    vTaskDelay(pdMS_TO_TICKS(LCD_SWRESET_DELAY_MS)); // datasheet min 5 ms, 10 ms for margin

    // Sleep out
    lcd_send_cmd(SLPOUT);
    vTaskDelay(pdMS_TO_TICKS(LCD_SLPOUT_DELAY_MS)); // Min value = 120ms (ST7796U datasheet)

    // Color mode
    lcd_send_cmd(COLMOD); // Color mode: 16-bit RGB565
    uint8_t colmod = COLMOD_RGB565;
    lcd_send_data(&colmod, 1);

    // Landscape + BGR mode
    lcd_send_cmd(MADCTL);
    uint8_t madctl = MADCTL_MY | MADCTL_MX | MADCTL_MV | MADCTL_BGR;
    lcd_send_data(&madctl, 1);

// Display inversion: panel dependent, to be verified on hardware
#if LCD_USE_INVON
    lcd_send_cmd(INVON);
    vTaskDelay(pdMS_TO_TICKS(LCD_INVON_DELAY_MS));
#endif

    // Normal display ON
    lcd_send_cmd(NORON);
    vTaskDelay(pdMS_TO_TICKS(LCD_NORON_DELAY_MS));

    // Display ON
    lcd_send_cmd(DISPON);
    vTaskDelay(pdMS_TO_TICKS(LCD_DISPON_DELAY_MS));

    // Turn on backlight only after the panel is initialised
    if (LCD_BACKLIGHT_LED_PIN >= 0)
    {
        ESP_ERROR_CHECK(gpio_set_level(LCD_BACKLIGHT_LED_PIN, 1));
    }

    ESP_LOGI(TAG,
             "ST7796 initialized successfully (%dx%d @ %d MHz).",
             LCD_WIDTH,
             LCD_HEIGHT,
             LCD_SPI_CLOCK_HZ / (1000 * 1000));

    return ESP_OK;
}

static esp_err_t lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
{

    // Column Address Set
    ESP_RETURN_ON_ERROR(lcd_send_cmd(CASET), TAG, "Failed to send command CASET");

    uint16_t x0_be = (uint16_t)((x0 >> 8) | (x0 << 8)); // 2-byte Address. Send higher byte first
    uint16_t x1_be = (uint16_t)((x1 >> 8) | (x1 << 8));
    uint16_t data_x[2] = {x0_be, x1_be};
    ESP_RETURN_ON_ERROR(lcd_send_data((uint8_t *)data_x, sizeof(data_x)), TAG, "Failed to send data CASET");

    // Row Address Set
    ESP_RETURN_ON_ERROR(lcd_send_cmd(RASET), TAG, "Failed to send command RASET");
    uint16_t y0_be = (uint16_t)((y0 >> 8) | (y0 << 8)); // 2-byte Address. Send higher byte first
    uint16_t y1_be = (uint16_t)((y1 >> 8) | (y1 << 8));
    uint16_t data_y[2] = {y0_be, y1_be};
    ESP_RETURN_ON_ERROR(lcd_send_data((uint8_t *)data_y, sizeof(data_y)), TAG, "Failed to send data RASET");

    // Memmory write
    ESP_RETURN_ON_ERROR(lcd_send_cmd(RAMWR), TAG, "Failed to send RAMWR");

    return ESP_OK;
}

static esp_err_t lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    // x,y: the start position of the rectangle.
    // x: related to width/column value of screen.
    // y: related to height/row value of screen.

    if (x >= LCD_WIDTH || y >= LCD_HEIGHT || w == 0 || h == 0)
        return ESP_ERR_INVALID_ARG;

    if ((uint32_t)x + w - 1 >= LCD_WIDTH)
    {
        w = LCD_WIDTH - x; // Strink the w to fit in screen
    }

    if ((uint32_t)y + h - 1 >= LCD_HEIGHT)
    {
        h = LCD_HEIGHT - y; // Strink the h to fit in screen
    }

    ESP_RETURN_ON_ERROR(lcd_set_window(x, y, x + w - 1, y + h - 1), TAG, "Fail to set window");

    uint16_t color_be = (color >> 8) | (color << 8); // 2-bytes of color. Send higher byte first (Big-endian sending)

    static uint16_t line_buffer[LCD_WIDTH]; // put this array into static memory (.bss, .data) not in stack memory
    uint16_t line_len = (w > LCD_WIDTH) ? LCD_WIDTH : w;

    for (int i = 0; i < line_len; i++)
    {
        line_buffer[i] = color_be;
    }

    for (int row = 0; row < h; row++)
    {
        ESP_RETURN_ON_ERROR(lcd_send_data((uint8_t *)line_buffer, line_len * sizeof(uint16_t)), TAG, "Fail to send line data");
    }
    return ESP_OK;
}

// Fill whole screen with one color, usefull for testing
static esp_err_t lcd_fill_screen(uint16_t color)
{
    ESP_RETURN_ON_ERROR(lcd_fill_rect(0, 0, LCD_WIDTH, LCD_HEIGHT, color), TAG, "Fail to fill screen");
    return ESP_OK;
}

// Send single pixel, usefull for draw complex shapes
static esp_err_t lcd_set_pixel(uint16_t x, uint16_t y, uint16_t color)
{
    if (x >= LCD_WIDTH || y >= LCD_HEIGHT)
    {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(lcd_set_window(x, y, x, y), TAG, "Fail to set window"); // Choose the position of the pixel

    uint16_t color_be = (color >> 8) | (color << 8); // 2-bytes of color. Send higher byte first (Big-endian sending)
    ESP_RETURN_ON_ERROR(lcd_send_data((uint8_t *)&color_be, sizeof(uint16_t)), TAG, "Fail to send data");
    return ESP_OK;
}

void app_main(void)
{
    ESP_ERROR_CHECK(lcd_init());

    // Split the screen into 3 horizontal bars (stacked top to bottom), each part have different color
    ESP_ERROR_CHECK(lcd_fill_rect(0, LCD_BAR_1_Y, LCD_WIDTH, LCD_BAR_1_H, COLOR_RED));
    ESP_ERROR_CHECK(lcd_fill_rect(0, LCD_BAR_2_Y, LCD_WIDTH, LCD_BAR_2_H, COLOR_GREEN));
    ESP_ERROR_CHECK(lcd_fill_rect(0, LCD_BAR_3_Y, LCD_WIDTH, LCD_BAR_3_H, COLOR_BLUE));
    vTaskDelay(pdMS_TO_TICKS(BARS_HOLD_MS));

    while (1)
    {
        ESP_ERROR_CHECK(lcd_fill_screen(COLOR_RED));
        vTaskDelay(pdMS_TO_TICKS(COLOR_CYCLE_MS));

        ESP_ERROR_CHECK(lcd_fill_screen(COLOR_GREEN));
        vTaskDelay(pdMS_TO_TICKS(COLOR_CYCLE_MS));

        ESP_ERROR_CHECK(lcd_fill_screen(COLOR_BLUE));
        vTaskDelay(pdMS_TO_TICKS(COLOR_CYCLE_MS));

        ESP_ERROR_CHECK(lcd_fill_screen(COLOR_WHITE));
        vTaskDelay(pdMS_TO_TICKS(COLOR_CYCLE_MS));

        ESP_ERROR_CHECK(lcd_fill_screen(COLOR_BLACK));
        vTaskDelay(pdMS_TO_TICKS(COLOR_CYCLE_MS));
    }
}

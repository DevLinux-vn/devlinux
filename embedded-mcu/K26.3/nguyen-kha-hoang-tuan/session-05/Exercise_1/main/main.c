/**
 * @file main.c
 * @brief Exercise 1 — Interrupt-Driven UART Command Console
 *
 * Board Revision : ESP32-S3-DevKitC-1 v1.1 (Change LED_STRIP_GPIO to 48 for v1.0)
 * Onboard RGB LED: WS2812 connected to GPIO 38 (v1.1) / GPIO 48 (v1.0)
 * UART Console   : UART0 (TX = GPIO 43, RX = GPIO 44, 115200-8-N-1) via CP2102N bridge
 * Log Console    : Native USB Serial/JTAG (configured via menuconfig)
 */

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_err.h"
#include "led_strip.h"

static const char *TAG = "UART_CONSOLE";

/* ==========================================================================
 * Hardware & Peripheral Configuration Constants
 * ========================================================================== */
#define LED_STRIP_GPIO          38      /* GPIO 38 for DevKitC-1 v1.1 (use 48 for v1.0) */
#define LED_STRIP_NUM_PIXELS    1       /* Single onboard WS2812 LED */
#define LED_STRIP_RMT_RES_HZ    (10 * 1000 * 1000) /* 10 MHz RMT resolution (1 tick = 0.1 us) */
#define LED_BRIGHTNESS          32      /* 0-255: scaled down to avoid blinding glare */

#define CONSOLE_UART_PORT       UART_NUM_0
#define CONSOLE_UART_BAUD       115200
#define CONSOLE_UART_TX_GPIO    GPIO_NUM_43
#define CONSOLE_UART_RX_GPIO    GPIO_NUM_44

/* ==========================================================================
 * Buffer, Queue, and Task Sizing Constants
 * ========================================================================== */
#define UART_RX_RINGBUF_SIZE    1024
#define UART_TX_RINGBUF_SIZE    0       /* 0 = blocking TX until FIFO has space */
#define UART_EVENT_QUEUE_SIZE   20
#define UART_RX_CHUNK_SIZE      128     /* Temp buffer size for reading UART_DATA events */

#define CMD_BUF_SIZE            64      /* Max command buffer size (including '\0') */
#define CMD_MAX_LEN             (CMD_BUF_SIZE - 1)

#define UART_TASK_STACK_SIZE    4096
#define UART_TASK_PRIORITY      12
#define UART_TASK_CORE_ID       1       /* Pin to APP CPU (Core 1) */

/* ==========================================================================
 * Terminal Control & Command String Constants
 * ========================================================================== */
#define CHAR_BS                 0x08    /* Backspace ('\b') */
#define CHAR_DEL                0x7F    /* Delete (DEL) */
#define STR_BACKSPACE_ERASE     "\b \b"
#define STR_CRLF                "\r\n"
#define STR_PROMPT              "> "

#define CMD_LED_ON              "LED_ON"
#define CMD_LED_OFF             "LED_OFF"
#define CMD_RED                 "RED"
#define CMD_GREEN               "GREEN"
#define CMD_BLUE                "BLUE"

/* ==========================================================================
 * Module State
 * ========================================================================== */
static QueueHandle_t s_uart_event_queue = NULL;
static led_strip_handle_t s_led_strip   = NULL;

/**
 * @brief Helper to write a string back to the UART terminal.
 */
static inline void uart_write_str(const char *str)
{
    uart_write_bytes(CONSOLE_UART_PORT, str, strlen(str));
}

/**
 * @brief Set the onboard WS2812 RGB color or turn it off.
 */
static void set_led_color(uint8_t r, uint8_t g, uint8_t b, const char *state_label)
{
    if (r == 0 && g == 0 && b == 0) {
        ESP_ERROR_CHECK(led_strip_clear(s_led_strip));
    } else {
        ESP_ERROR_CHECK(led_strip_set_pixel(s_led_strip, 0, r, g, b));
        ESP_ERROR_CHECK(led_strip_refresh(s_led_strip));
    }
    ESP_LOGI(TAG, "LED state changed -> %s (R:%u, G:%u, B:%u)", state_label, r, g, b);
}

/**
 * @brief Initialize the RMT-based WS2812 LED strip and start with LED off.
 */
static void init_led_strip(void)
{
    led_strip_config_t strip_config = {
        .strip_gpio_num = LED_STRIP_GPIO,
        .max_leds = LED_STRIP_NUM_PIXELS,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .led_model = LED_MODEL_WS2812,
        .flags.invert_out = false,
    };

    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = LED_STRIP_RMT_RES_HZ,
        .flags.with_dma = false,
    };

    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_config, &rmt_config, &s_led_strip));
    ESP_ERROR_CHECK(led_strip_clear(s_led_strip));
    ESP_LOGI(TAG, "Initialized WS2812 LED on GPIO %d (initial state: OFF)", LED_STRIP_GPIO);
}

/**
 * @brief Configure and install UART0 with an event queue.
 */
static void init_uart0(void)
{
    const uart_config_t uart_config = {
        .baud_rate  = CONSOLE_UART_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_param_config(CONSOLE_UART_PORT, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(
        CONSOLE_UART_PORT,
        CONSOLE_UART_TX_GPIO,
        CONSOLE_UART_RX_GPIO,
        UART_PIN_NO_CHANGE,
        UART_PIN_NO_CHANGE
    ));

    ESP_ERROR_CHECK(uart_driver_install(
        CONSOLE_UART_PORT,
        UART_RX_RINGBUF_SIZE,
        UART_TX_RINGBUF_SIZE,
        UART_EVENT_QUEUE_SIZE,
        &s_uart_event_queue,
        0
    ));

    ESP_LOGI(TAG, "Initialized UART%d on TX=GPIO%d, RX=GPIO%d (%d-8-N-1)",
             CONSOLE_UART_PORT, CONSOLE_UART_TX_GPIO, CONSOLE_UART_RX_GPIO, CONSOLE_UART_BAUD);
}

/**
 * @brief Parse and execute a null-terminated command string.
 */
static void process_command(const char *cmd)
{
    if (strcmp(cmd, CMD_LED_ON) == 0) {
        ESP_LOGI(TAG, "Recognised command: \"%s\"", cmd);
        set_led_color(LED_BRIGHTNESS, LED_BRIGHTNESS, LED_BRIGHTNESS, "WHITE (ON)");
    } else if (strcmp(cmd, CMD_LED_OFF) == 0) {
        ESP_LOGI(TAG, "Recognised command: \"%s\"", cmd);
        set_led_color(0, 0, 0, "OFF");
    } else if (strcmp(cmd, CMD_RED) == 0) {
        ESP_LOGI(TAG, "Recognised command: \"%s\"", cmd);
        set_led_color(LED_BRIGHTNESS, 0, 0, "RED");
    } else if (strcmp(cmd, CMD_GREEN) == 0) {
        ESP_LOGI(TAG, "Recognised command: \"%s\"", cmd);
        set_led_color(0, LED_BRIGHTNESS, 0, "GREEN");
    } else if (strcmp(cmd, CMD_BLUE) == 0) {
        ESP_LOGI(TAG, "Recognised command: \"%s\"", cmd);
        set_led_color(0, 0, LED_BRIGHTNESS, "BLUE");
    } else {
        ESP_LOGW(TAG, "Unknown command: \"%s\" — retaining current LED state", cmd);
    }
}

/**
 * @brief Dedicated FreeRTOS task waiting on the UART0 event queue.
 */
static void uart_event_task(void *pvParameters)
{
    uart_event_t event;
    uint8_t rx_chunk[UART_RX_CHUNK_SIZE];

    char cmd_buf[CMD_BUF_SIZE];
    size_t cmd_len = 0;
    bool line_overflowed = false;
    bool prev_was_cr = false;

    uart_write_str(STR_CRLF "ESP32-S3 LED Command Console Ready" STR_CRLF STR_PROMPT);

    for (;;) {
        /* Block indefinitely until the UART ISR posts an event */
        if (xQueueReceive(s_uart_event_queue, (void *)&event, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (event.type) {
            case UART_DATA: {
                size_t remaining = event.size;
                while (remaining > 0) {
                    size_t to_read = (remaining > sizeof(rx_chunk)) ? sizeof(rx_chunk) : remaining;
                    int read_len = uart_read_bytes(CONSOLE_UART_PORT, rx_chunk, to_read, 0);
                    if (read_len <= 0) {
                        break;
                    }
                    remaining -= (size_t)read_len;

                    for (int i = 0; i < read_len; i++) {
                        char c = (char)rx_chunk[i];

                        /* Swallow the '\n' of a "\r\n" sequence so it doesn't fire twice */
                        if (c == '\n' && prev_was_cr) {
                            prev_was_cr = false;
                            continue;
                        }
                        prev_was_cr = (c == '\r');

                        /* 1. Handle Enter ('\r' or '\n') */
                        if (c == '\r' || c == '\n') {
                            uart_write_str(STR_CRLF);
                            cmd_buf[cmd_len] = '\0';

                            if (line_overflowed) {
                                ESP_LOGW(TAG, "Rejected overlong line (> %d chars): \"%s...\"",
                                         CMD_MAX_LEN, cmd_buf);
                            } else if (cmd_len > 0) {
                                process_command(cmd_buf);
                            }

                            /* Reset line state for next command */
                            cmd_len = 0;
                            line_overflowed = false;
                            uart_write_str(STR_PROMPT);
                        }
                        /* 2. Handle Backspace (0x08) and DEL (0x7F) */
                        else if (c == CHAR_BS || c == CHAR_DEL) {
                            if (!line_overflowed && cmd_len > 0) {
                                cmd_len--;
                                uart_write_str(STR_BACKSPACE_ERASE);
                            }
                        }
                        /* 3. Handle printable characters */
                        else if (c >= 0x20 && c < 0x7F) {
                            if (!line_overflowed) {
                                if (cmd_len < CMD_MAX_LEN) {
                                    cmd_buf[cmd_len++] = c;
                                    uart_write_bytes(CONSOLE_UART_PORT, &c, 1);
                                } else {
                                    /* Buffer full: flag overflow and stop echoing/storing */
                                    cmd_buf[CMD_MAX_LEN] = '\0';
                                    line_overflowed = true;
                                    ESP_LOGW(TAG, "Command buffer limit (%d chars) exceeded; "
                                                  "line will be rejected on Enter", CMD_MAX_LEN);
                                }
                            }
                        }
                    }
                }
                break;
            }

            case UART_FIFO_OVF:
            case UART_BUFFER_FULL: {
                ESP_LOGW(TAG, "UART %s detected! Flushing input and resetting state.",
                         (event.type == UART_FIFO_OVF) ? "hardware FIFO overflow" : "ring buffer full");
                uart_flush_input(CONSOLE_UART_PORT);
                xQueueReset(s_uart_event_queue);

                /* Reset line state */
                cmd_len = 0;
                line_overflowed = false;
                prev_was_cr = false;
                uart_write_str(STR_CRLF STR_PROMPT);
                break;
            }

            case UART_BREAK:
                ESP_LOGW(TAG, "UART RX break detected");
                break;

            case UART_PARITY_ERR:
                ESP_LOGW(TAG, "UART parity error");
                break;

            case UART_FRAME_ERR:
                ESP_LOGW(TAG, "UART frame error");
                break;

            default:
                ESP_LOGD(TAG, "Unhandled UART event type: %d", event.type);
                break;
        }
    }
}

void app_main(void)
{
    init_led_strip();
    init_uart0();

    BaseType_t ret = xTaskCreatePinnedToCore(
        uart_event_task,
        "uart_event_task",
        UART_TASK_STACK_SIZE,
        NULL,
        UART_TASK_PRIORITY,
        NULL,
        UART_TASK_CORE_ID
    );
    configASSERT(ret == pdPASS);
}
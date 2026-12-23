/*
 * Exercise_1 - Interrupt-Driven UART Command Console
 *
 * Board    : ESP32-S3-DevKitC-1 v1.1      <-- SỬA theo board của bạn
 * LED GPIO : 38 (WS2812)                  <-- v1.0 dùng GPIO48
 * Console  : log -> USB Serial/JTAG, lệnh -> UART0 (GPIO43 TX / GPIO44 RX)
 */

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "led_strip.h"

static const char *TAG = "UART_CONSOLE";

/* ---------- Hằng số ---------- */
#define LED_GPIO            48          /* v1.0: 48, v1.1: 38 */
#define LED_BRIGHTNESS      32          /* 0..255, để thấp cho đỡ chói */

#define UART_PORT           UART_NUM_0
#define UART_TX_PIN         43
#define UART_RX_PIN         44
#define UART_BAUD           115200
#define UART_RX_BUF_SIZE    1024
#define UART_TX_BUF_SIZE    0
#define UART_QUEUE_LEN      20
#define READ_CHUNK_SIZE     64

#define CMD_BUF_SIZE        32          /* gồm cả ký tự '\0' */
#define CMD_LED_ON          "LED_ON"
#define CMD_LED_OFF         "LED_OFF"
#define CMD_RED             "RED"
#define CMD_GREEN           "GREEN"
#define CMD_BLUE            "BLUE"

#define TASK_STACK_SIZE     4096
#define TASK_PRIORITY       10
#define TASK_CORE           1

/* ---------- Biến toàn cục ---------- */
static led_strip_handle_t s_strip = NULL;
static QueueHandle_t      s_uart_queue = NULL;

static char   s_line[CMD_BUF_SIZE];
static size_t s_line_len = 0;
static bool   s_overflow = false;       /* dòng quá dài, đang bỏ qua ký tự thừa */

/* ---------- LED ---------- */
static void led_init(void)
{
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = LED_GPIO,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .flags.with_dma = false,
    };
    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip));
    ESP_ERROR_CHECK(led_strip_clear(s_strip));          /* bắt đầu ở trạng thái tắt */
}

static void led_set(uint8_t r, uint8_t g, uint8_t b)
{
    led_strip_set_pixel(s_strip, 0, r, g, b);
    led_strip_refresh(s_strip);
}

/* ---------- Bảng lệnh ---------- */
typedef struct {
    const char *name;
    uint8_t r, g, b;
    const char *desc;
} command_t;

static const command_t s_commands[] = {
    { CMD_LED_ON,  LED_BRIGHTNESS, LED_BRIGHTNESS, LED_BRIGHTNESS, "White" },
    { CMD_LED_OFF, 0, 0, 0,                                        "Off"   },
    { CMD_RED,     LED_BRIGHTNESS, 0, 0,                           "Red"   },
    { CMD_GREEN,   0, LED_BRIGHTNESS, 0,                           "Green" },
    { CMD_BLUE,    0, 0, LED_BRIGHTNESS,                           "Blue"  },
};

static void process_command(const char *cmd)
{
    for (size_t i = 0; i < sizeof(s_commands) / sizeof(s_commands[0]); i++) {
        if (strcmp(cmd, s_commands[i].name) == 0) {
            ESP_LOGI(TAG, "Command recognised: %s", cmd);
            led_set(s_commands[i].r, s_commands[i].g, s_commands[i].b);
            ESP_LOGI(TAG, "LED -> %s", s_commands[i].desc);
            return;
        }
    }
    ESP_LOGW(TAG, "Unknown command: \"%s\" (LED state unchanged)", cmd);
}

/* ---------- Xử lý từng ký tự ---------- */
static void echo(const char *s, size_t len)
{
    uart_write_bytes(UART_PORT, s, len);
}

static void line_reset(void)
{
    s_line_len = 0;
    s_overflow = false;
}

static void console_handle_char(char c)
{
    if (c == '\r' || c == '\n') {
        echo("\r\n", 2);
        if (s_overflow) {
            ESP_LOGW(TAG, "Line too long (max %d chars), rejected", CMD_BUF_SIZE - 1);
        } else if (s_line_len > 0) {
            s_line[s_line_len] = '\0';
            process_command(s_line);
        }
        line_reset();                   /* dòng rỗng (vd. \r\n) thì bỏ qua */
    } else if (c == '\b' || c == 0x7F) {
        if (!s_overflow && s_line_len > 0) {
            s_line_len--;
            echo("\b \b", 3);           /* lùi, ghi đè bằng space, lùi lại */
        }
    } else if (c >= 0x20 && c <= 0x7E) {
        if (s_line_len < CMD_BUF_SIZE - 1) {    /* chừa chỗ cho '\0' */
            s_line[s_line_len++] = c;
            echo(&c, 1);
        } else {
            s_overflow = true;          /* bỏ ký tự thừa, không echo */
        }
    }
    /* các ký tự điều khiển khác: bỏ qua */
}

/* ---------- Task xử lý sự kiện UART ---------- */
static void uart_event_task(void *arg)
{
    uart_event_t event;
    uint8_t chunk[READ_CHUNK_SIZE];

    for (;;) {
        if (xQueueReceive(s_uart_queue, &event, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (event.type) {
        case UART_DATA: {
            size_t remaining = event.size;
            while (remaining > 0) {
                size_t to_read = remaining < sizeof(chunk) ? remaining : sizeof(chunk);
                int n = uart_read_bytes(UART_PORT, chunk, to_read, pdMS_TO_TICKS(20));
                if (n <= 0) {
                    break;
                }
                for (int i = 0; i < n; i++) {
                    console_handle_char((char)chunk[i]);
                }
                remaining -= n;
            }
            break;
        }
        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
            ESP_LOGW(TAG, "UART overflow (event %d): flushing input", event.type);
            uart_flush_input(UART_PORT);
            xQueueReset(s_uart_queue);
            line_reset();
            break;
        default:
            ESP_LOGW(TAG, "Unhandled UART event: %d", event.type);
            break;
        }
    }
}

/* ---------- UART init ---------- */
static void uart_console_init(void)
{
    const uart_config_t cfg = {
        .baud_rate = UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(UART_PORT, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(UART_PORT, UART_TX_PIN, UART_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_PORT, UART_RX_BUF_SIZE, UART_TX_BUF_SIZE,
                                        UART_QUEUE_LEN, &s_uart_queue, 0));
}

void app_main(void)
{
    led_init();
    uart_console_init();

    BaseType_t ok = xTaskCreatePinnedToCore(uart_event_task, "uart_evt", TASK_STACK_SIZE,
                                            NULL, TASK_PRIORITY, NULL, TASK_CORE);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create UART task");
        return;
    }
    ESP_LOGI(TAG, "Console ready. Commands: %s %s %s %s %s",
             CMD_LED_ON, CMD_LED_OFF, CMD_RED, CMD_GREEN, CMD_BLUE);
    echo("Ready> ", 7);
}
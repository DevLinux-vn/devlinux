#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <led_strip.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define UART_PORT_NUM UART_NUM_0
#define UART_TX_PIN GPIO_NUM_43
#define UART_RX_PIN GPIO_NUM_44
#define UART_BAUD_RATE 115200

#define UART_RX_BUFFER_SIZE 1024
#define UART_TX_BUFFER_SIZE 0
#define UART_QUEUE_SIZE 20
#define UART_READ_BUF_SIZE 128

#define LED_RGB_GPIO GPIO_NUM_48
#define LED_RGB_NUM 1
#define LED_RMT_RES_HZ (10 * 1000 * 1000) // 10MHz tan so chuan dung cho WS2812
#define LED_BRIGHTNESS 64
#define LED_BRIGHT 255

#define CMD_BUF_SIZE 64
#define CMD_LED_ON "LED_ON"
#define CMD_LED_OFF "LED_OFF"
#define CMD_RED "RED"
#define CMD_GREEN "GREEN"
#define CMD_BLUE "BLUE"

#define UART_TASK_STACK_SIZE 4096
#define UART_TASK_PRIORITY 10
#define UART_TASK_CORE 1

static const char *TAG = "UART_CONSOLE";
static bool is_led_on = false;
static QueueHandle_t uart_queue;
static led_strip_handle_t led_strip;

static void uart_init(void) {
  uart_config_t uart_cfg = {
      .baud_rate = UART_BAUD_RATE,
      .data_bits = UART_DATA_8_BITS,
      .parity = UART_PARITY_DISABLE,
      .stop_bits = UART_STOP_BITS_1,
      .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
      .source_clk = UART_SCLK_DEFAULT,
  };

  ESP_ERROR_CHECK(uart_param_config(UART_PORT_NUM, &uart_cfg));

  ESP_ERROR_CHECK(uart_set_pin(UART_PORT_NUM, UART_TX_PIN, UART_RX_PIN,
                               UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

  ESP_ERROR_CHECK(uart_driver_install(UART_PORT_NUM, UART_RX_BUFFER_SIZE,
                                      UART_TX_BUFFER_SIZE, UART_QUEUE_SIZE,
                                      &uart_queue, 0));
}

static void led_init(void) {
  led_strip_config_t strip_cfg = {.strip_gpio_num = LED_RGB_GPIO,
                                  .max_leds = LED_RGB_NUM,
                                  .led_pixel_format = LED_PIXEL_FORMAT_GRB,
                                  .led_model = LED_MODEL_WS2812,
                                  .flags.invert_out = false};

  led_strip_rmt_config_t rmt_cfg = {
      .clk_src = RMT_CLK_SRC_DEFAULT,
      .resolution_hz = LED_RMT_RES_HZ,
      .flags.with_dma = false,
  };
  ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &led_strip));
  ESP_ERROR_CHECK(led_strip_clear(led_strip));
}
// Set mau cho led
static void led_set_color(uint8_t red, uint8_t green, uint8_t blue) {
  ESP_ERROR_CHECK(led_strip_set_pixel(led_strip, 0, red, green, blue));
  ESP_ERROR_CHECK(led_strip_refresh(led_strip));
}
// Tat led
static void led_off(void) { ESP_ERROR_CHECK(led_strip_clear(led_strip)); }

// Ham xu ly lenh
static void process_command(const char *cmd) {
  if (strcmp(cmd, CMD_LED_ON) == 0) {
    led_set_color(LED_BRIGHTNESS, LED_BRIGHTNESS, LED_BRIGHTNESS);
    ESP_LOGI(TAG, "Command: %s -> LED set to WHITE", cmd);
    is_led_on = true;
  } else if (strcmp(cmd, CMD_LED_OFF) == 0) {
    led_off();
    ESP_LOGI(TAG, "Command: %s -> LED set to BLACK", cmd);
    is_led_on = false;
  } else if (strcmp(cmd, CMD_RED) == 0 || strcmp(cmd, CMD_BLUE) == 0 ||
             strcmp(cmd, CMD_GREEN) == 0) {
    if (!is_led_on) {
      ESP_LOGI(TAG, "Command '%s' ignored: LED is OFF (send LED_ON first)",
               cmd);
      return;
    }
    if (strcmp(cmd, CMD_RED) == 0) {
      led_set_color(LED_BRIGHTNESS, 0, 0);
      ESP_LOGI(TAG, "Command: %s -> LED set to RED", cmd);
    } else if (strcmp(cmd, CMD_GREEN) == 0) {
      led_set_color(0, LED_BRIGHTNESS, 0);
      ESP_LOGI(TAG, "Command: %s -> LED set to GREEN", cmd);
    } else if (strcmp(cmd, CMD_BLUE) == 0) {
      led_set_color(0, 0, LED_BRIGHTNESS);
      ESP_LOGI(TAG, "Command: %s -> LED set to BLUE", cmd);
    }
  } else {
    ESP_LOGW(TAG, "Unknown command: '%s' (LED state unchanged)", cmd);
  }
}

// Task xu ly su kien UART
static void uart_event_task(void *pvParameters) {
  uart_event_t event;
  uint8_t rx_chunk[UART_READ_BUF_SIZE];
  char cmd_buf[CMD_BUF_SIZE];
  size_t cmd_len = 0;
  bool line_overflow = false;

  while (1) {
    if (xQueueReceive(uart_queue, &event, portMAX_DELAY)) {
      switch (event.type) {
      case UART_DATA:
        size_t remaining = event.size;
        while (remaining > 0) {
          size_t read_byte =
              (remaining > sizeof(rx_chunk)) ? sizeof(rx_chunk) : remaining;
          int len = uart_read_bytes(UART_PORT_NUM, rx_chunk, read_byte,
                                    portMAX_DELAY);
          if (len <= 0) {
            break;
          }
          remaining -= len;
          for (int i = 0; i < len; i++) {
            char ch = (char)rx_chunk[i];

            if (ch == '\r' || ch == '\n') {
              uart_write_bytes(UART_PORT_NUM, "\r\n", 2);
              if (line_overflow) {
                ESP_LOGW(TAG, "Command too long (max %d chars), rejected",
                         CMD_BUF_SIZE - 1);
              } else if (cmd_len > 0) {
                cmd_buf[cmd_len] = '\0';
                process_command(cmd_buf);
              }
              cmd_len = 0;
              line_overflow = false;
            } else if (ch == '\b' || ch == 0x7F) {
              if (cmd_len > 0 && !line_overflow) {
                cmd_len--;
                uart_write_bytes(UART_PORT_NUM, "\b \b", 3);
              }
            } else if (ch >= 0x20 && ch <= 0x7E) {
              uart_write_bytes(UART_PORT_NUM, &ch, 1);
              if (cmd_len < CMD_BUF_SIZE - 1) {
                cmd_buf[cmd_len++] = ch;
              } else {
                line_overflow = true;
              }
            }
          }
        }
        break;
      case UART_FIFO_OVF:
      case UART_BUFFER_FULL:
        ESP_LOGW(TAG, "UART overflow/buffer full (event %d), resetting input",
                 event.type);
        uart_flush_input(UART_PORT_NUM);
        xQueueReset(uart_queue);
        cmd_len = 0;
        line_overflow = false;
        break;
      default:
        break;
      }
    }
  }
}

void app_main(void) {
  led_init();
  uart_init();

  ESP_LOGI(TAG, "UART0 Command Console ready (LED GPIO %d)", LED_RGB_GPIO);

  xTaskCreatePinnedToCore(uart_event_task, "uart_event_task",
                          UART_TASK_STACK_SIZE, NULL, UART_TASK_PRIORITY, NULL,
                          UART_TASK_CORE);
}

/*
 * Homework session-05: nhap lenh UART de doi mau LED.
 * Dang gia dinh board ESP32-S3 DevKitC-1 v1.0: LED GPIO48.
 * Neu board la v1.1: sua LED_GPIO thanh 38. Can kiem tra board thuc te.
 * Cong UART: nhap lenh va echo. Cong USB native: nap code va xem log.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "led_strip.h"

#define TEST
#define UART_PORT        UART_NUM_0
#define UART_TX_PIN      43
#define UART_RX_PIN      44
#define UART_BAUD_RATE   115200
#define UART_BUFFER_SIZE 2048
#define UART_QUEUE_SIZE  20
#define COMMAND_SIZE     64
#define LED_GPIO         48
#define LED_BRIGHTNESS   16
#define TASK_STACK_SIZE  4096
#define TASK_PRIORITY    10

#define CMD_LED_ON  "LED_ON"
#define CMD_LED_OFF "LED_OFF"
#define CMD_RED     "RED"
#define CMD_GREEN   "GREEN"
#define CMD_BLUE    "BLUE"

static const char *TAG = "UART_LED";
static QueueHandle_t uart_queue;
static led_strip_handle_t led;

/* Chi task UART su dung cac bien nay de ghi nho dong dang nhap. */
static char command[COMMAND_SIZE];
static int command_length = 0;
static bool line_too_long = false;
static bool previous_was_cr = false;

/* 1. Dieu khien LED: moi mau gom 3 gia tri do, xanh la, xanh duong. */
static void set_led(int red, int green, int blue)
{
    ESP_ERROR_CHECK(led_strip_set_pixel(led, 0, red, green, blue));
    ESP_ERROR_CHECK(led_strip_refresh(led));
}

/* 2. So sanh chuoi lenh. strcmp() bang 0 nghia la hai chuoi giong nhau. */
static void process_command(void)
{
    if (strcmp(command, CMD_LED_ON) == 0) {
        set_led(LED_BRIGHTNESS, LED_BRIGHTNESS, LED_BRIGHTNESS);
        ESP_LOGI(TAG, "LED_ON -> WHITE");
    } else if (strcmp(command, CMD_LED_OFF) == 0) {
        set_led(0, 0, 0);
        ESP_LOGI(TAG, "LED_OFF -> OFF");
    } else if (strcmp(command, CMD_RED) == 0) {
        set_led(LED_BRIGHTNESS, 0, 0);
        ESP_LOGI(TAG, "RED -> RED");
    } else if (strcmp(command, CMD_GREEN) == 0) {
        set_led(0, LED_BRIGHTNESS, 0);
        ESP_LOGI(TAG, "GREEN -> GREEN");
    } else if (strcmp(command, CMD_BLUE) == 0) {
        set_led(0, 0, LED_BRIGHTNESS);
        ESP_LOGI(TAG, "BLUE -> BLUE");
    } else {
        ESP_LOGW(TAG, "Lenh khong hop le: %s. Giu nguyen LED.", command);
    }
}

/* 3. Nhan TUNG ky tu, ghep thanh lenh. Vi du: 'R' -> 'RE' -> 'RED'. */
static void handle_character(char ch)
{
    /* Truong hop 1: LF ngay sau CR -> bo qua vi da xu ly Enter o CR. */
    if (ch == '\n' && previous_was_cr) {
        /* Khong xu ly Enter lan thu hai. */
    }
    /* Truong hop 2: Enter -> xu ly lenh va chuan bi dong moi. */
    else if (ch == '\r' || ch == '\n') {
        uart_write_bytes(UART_PORT, "\r\n", 2);

        if (line_too_long) {
            ESP_LOGW(TAG, "Dong qua dai, bo ca dong. Giu nguyen LED.");
        } else if (command_length > 0) {
            command[command_length] = '\0';
            process_command();
        }

        command_length = 0;
        command[0] = '\0';
        line_too_long = false;
    }
    /* Truong hop 3: dong da qua dai -> bo ky tu cho den Enter. */
    else if (line_too_long) {
        /* Khong luu them ky tu, ke ca Backspace/DEL. */
    }
    /* Truong hop 4: Backspace/DEL -> xoa ky tu cuoi neu co. */
    else if (ch == '\b' || ch == 0x7f) {
        if (command_length > 0) {
            command_length--;
            command[command_length] = '\0';
            uart_write_bytes(UART_PORT, "\b \b", 3);
        }
    }
    /* Truong hop 5: khong phai ASCII in duoc -> bo qua. */
    else if ((unsigned char)ch < 32 || (unsigned char)ch > 126) {
        /* Khong luu phim dieu khien khac vao lenh. */
    }
    /* Truong hop 6: ky tu moi lam tran buffer -> danh dau bo ca dong. */
    else if (command_length >= COMMAND_SIZE - 1) {
        line_too_long = true;
    }
    /* Truong hop 7: ky tu binh thuong -> luu vao buffer va echo. */
    else {
        command[command_length] = ch;
        command_length++;
        uart_write_bytes(UART_PORT, &ch, 1);
    }

    /* Moi lan goi chi chay 1 nhanh tren, sau do ghi nho ky tu vua nhan.
     * Neu vua nhan CR thi true; cac ky tu khac thi false.
     */
    previous_was_cr = (ch == '\r');
}

/* 4. Task cho su kien UART, sau do doc cac byte thuoc su kien do. */
static void uart_task(void *argument)
{
    (void)argument;
    uart_event_t event;
    char ch;

    while (1) {
        /* Dung o day khi chua co su kien; nhuong CPU cho task khac. */
        if (xQueueReceive(uart_queue, &event, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (event.type) {
        case UART_DATA:
            /* Doc tung byte cho de theo doi; khong can buffer doc trung gian.
             * Chi doc so byte duoc bao, sau do quay lai cho queue.
             */
            for (size_t i = 0; i < event.size; i++) {
                int received = uart_read_bytes(UART_PORT, &ch, 1, pdMS_TO_TICKS(20));
                if (received != 1) {
                    ESP_LOGW(TAG, "Khong doc du du lieu UART; bo dong dang nhap.");
                    ESP_ERROR_CHECK(uart_flush_input(UART_PORT));
                    xQueueReset(uart_queue);
                    command_length = 0;
                    command[0] = '\0';
                    line_too_long = false;
                    previous_was_cr = false;
                    break;
                }
                handle_character(ch);
            }
            break;

        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
            /* Du lieu bi tran: xoa du lieu cu, queue va dong dang nhap. */
            ESP_LOGW(TAG, "Tran UART! Xoa du lieu va nhan lai lenh moi.");
            ESP_ERROR_CHECK(uart_flush_input(UART_PORT));
            xQueueReset(uart_queue);
            command_length = 0;
            command[0] = '\0';
            line_too_long = false;
            previous_was_cr = false;
            break;

        default:
            break;
        }
    }
}

/* 5. Khoi tao phan cung LED WS2812 bang ngoai vi RMT. */
static void init_led(void)
{
    led_strip_config_t led_config = {
        .strip_gpio_num = LED_GPIO,
        .max_leds = 1,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
    };
    led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000,
        .flags.with_dma = false,
    };
    ESP_ERROR_CHECK(led_strip_new_rmt_device(&led_config, &rmt_config, &led));
    ESP_ERROR_CHECK(led_strip_clear(led)); /* Bat dau voi LED tat. */
}

/* 6. Khoi tao UART0: 115200 baud, 8 data bits, no parity, 1 stop bit. */
static void init_uart(void)
{
    uart_config_t uart_config = {
        .baud_rate = UART_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_param_config(UART_PORT, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(UART_PORT, UART_TX_PIN, UART_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_PORT, UART_BUFFER_SIZE, 0,
                                        UART_QUEUE_SIZE, &uart_queue, 0));
}

/* BAT DAU DOC CODE TU DAY: khoi tao LED -> UART -> tao task nhan lenh. */
void app_main(void)
{
    init_led();
    init_uart();
    ESP_LOGI(TAG, "San sang. Nhap LED_ON, LED_OFF, RED, GREEN hoac BLUE tren UART.");

    BaseType_t result = xTaskCreatePinnedToCore(
        uart_task, "uart_task", TASK_STACK_SIZE, NULL, TASK_PRIORITY, NULL, 0);
    if (result != pdPASS) {
        ESP_LOGE(TAG, "Khong du bo nho de tao task UART.");
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    }
}

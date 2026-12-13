#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define BOOT_BUTTON_GPIO          GPIO_NUM_0
#define SENSOR_PERIOD_MS          200U
#define REPORT_PERIOD_MS          1000U
#define TASK_WDT_TIMEOUT_MS       3000U
#define SENSOR_TASK_STACK_SIZE    3072U
#define REPORT_TASK_STACK_SIZE    3072U
#define SENSOR_TASK_PRIORITY      5U
#define REPORT_TASK_PRIORITY      5U
#define RESET_COUNT_MAGIC         0x57445443U
#define WATCHDOG_HANG_MARKER      0x57445450U

static const char *TAG = "two_tasks_wdt";

/* Retained across software/watchdog resets, but invalidated on power-on by reset reason. */
RTC_NOINIT_ATTR static uint32_t s_watchdog_reset_count;
RTC_NOINIT_ATTR static uint32_t s_reset_count_magic;
RTC_NOINIT_ATTR static volatile uint32_t s_watchdog_hang_marker;

static volatile bool s_hang_requested;
static SemaphoreHandle_t s_never_given_semaphore;

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason) {
        case ESP_RST_UNKNOWN:
            return "UNKNOWN";
        case ESP_RST_POWERON:
            return "POWER_ON";
        case ESP_RST_EXT:
            return "EXTERNAL_RESET";
        case ESP_RST_SW:
            return "SOFTWARE_RESET";
        case ESP_RST_PANIC:
            return "PANIC";
        case ESP_RST_INT_WDT:
            return "INTERRUPT_WATCHDOG";
        case ESP_RST_TASK_WDT:
            return "TASK_WATCHDOG";
        case ESP_RST_WDT:
            return "OTHER_WATCHDOG";
        case ESP_RST_DEEPSLEEP:
            return "DEEP_SLEEP_WAKEUP";
        case ESP_RST_BROWNOUT:
            return "BROWNOUT";
        case ESP_RST_SDIO:
            return "SDIO_RESET";
        case ESP_RST_USB:
            return "USB_RESET";
        default:
            return "OTHER_RESET";
    }
}

static bool is_watchdog_reset(esp_reset_reason_t reason)
{
    return reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
}

static void restore_reset_count(esp_reset_reason_t reason)
{
    if (reason == ESP_RST_POWERON || s_reset_count_magic != RESET_COUNT_MAGIC) {
        s_watchdog_reset_count = 0U;
        s_reset_count_magic = RESET_COUNT_MAGIC;
        s_watchdog_hang_marker = 0U;
    } else {
        /* TWDT panic mode can reboot with ESP_RST_PANIC instead of a WDT-specific reason. */
        const bool intentional_twdt_panic =
            reason == ESP_RST_PANIC && s_watchdog_hang_marker == WATCHDOG_HANG_MARKER;
        if (is_watchdog_reset(reason) || intentional_twdt_panic) {
            ++s_watchdog_reset_count;
        }
        s_watchdog_hang_marker = 0U;
    }

    ESP_LOGI(TAG, "Reset reason: %s (%d)", reset_reason_name(reason), (int) reason);
    ESP_LOGI(TAG, "Total watchdog reset count: %" PRIu32, s_watchdog_reset_count);
}

static void IRAM_ATTR boot_button_isr(void *argument)
{
    (void) argument;
    s_hang_requested = true;
}

static void boot_button_initialize(void)
{
    const gpio_config_t button_config = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button_config));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(BOOT_BUTTON_GPIO, boot_button_isr, NULL));
    ESP_ERROR_CHECK(gpio_set_intr_type(BOOT_BUTTON_GPIO, GPIO_INTR_NEGEDGE));
}

static bool task_watchdog_initialize(void)
{
#if CONFIG_ESP_TASK_WDT_INIT
    const esp_task_wdt_config_t watchdog_config = {
        .timeout_ms = TASK_WDT_TIMEOUT_MS,
        /* Only sensor/report are monitored; the idle tasks are intentionally excluded. */
        .idle_core_mask = 0U,
        .trigger_panic = true,
    };
    const esp_err_t err = esp_task_wdt_reconfigure(&watchdog_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not reconfigure TWDT: %s", esp_err_to_name(err));
        return false;
    }
    return true;
#else
    ESP_LOGE(TAG, "Enable CONFIG_ESP_TASK_WDT_INIT; TWDT must be initialized before reconfigure");
    return false;
#endif
}

static void sensor_task(void *argument)
{
    (void) argument;
    const esp_err_t add_err = esp_task_wdt_add(NULL);
    if (add_err != ESP_OK) {
        ESP_LOGE(TAG, "sensor could not subscribe to TWDT: %s", esp_err_to_name(add_err));
        vTaskDelete(NULL);
        return;
    }

    TickType_t last_wake = xTaskGetTickCount();
    uint32_t iteration = 0U;
    while (true) {
        const esp_err_t reset_err = esp_task_wdt_reset();
        if (reset_err != ESP_OK) {
            ESP_LOGW(TAG, "sensor TWDT reset failed: %s", esp_err_to_name(reset_err));
        }

        ++iteration;
        ESP_LOGI(TAG, "sensor iteration=%" PRIu32, iteration);
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(SENSOR_PERIOD_MS));
    }
}

static void report_task(void *argument)
{
    (void) argument;
    const esp_err_t add_err = esp_task_wdt_add(NULL);
    if (add_err != ESP_OK) {
        ESP_LOGE(TAG, "report could not subscribe to TWDT: %s", esp_err_to_name(add_err));
        vTaskDelete(NULL);
        return;
    }

    TickType_t last_wake = xTaskGetTickCount();
    uint32_t iteration = 0U;
    while (true) {
        const esp_err_t reset_err = esp_task_wdt_reset();
        if (reset_err != ESP_OK) {
            ESP_LOGW(TAG, "report TWDT reset failed: %s", esp_err_to_name(reset_err));
        }

        if (s_hang_requested) {
            s_hang_requested = false;
            /* Correlate a deliberate TWDT panic with ESP_RST_PANIC on the next boot. */
            s_watchdog_hang_marker = WATCHDOG_HANG_MARKER;
            ESP_LOGW(TAG, "BOOT pressed; report blocks on a semaphore that is never given");
            (void) xSemaphoreTake(s_never_given_semaphore, portMAX_DELAY);
        }

        ++iteration;
        ESP_LOGI(TAG, "report iteration=%" PRIu32, iteration);
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(REPORT_PERIOD_MS));
    }
}

void app_main(void)
{
    const esp_reset_reason_t reset_reason = esp_reset_reason();
    restore_reset_count(reset_reason);

    if (!task_watchdog_initialize()) {
        return;
    }

    boot_button_initialize();
    s_never_given_semaphore = xSemaphoreCreateBinary();
    if (s_never_given_semaphore == NULL) {
        ESP_LOGE(TAG, "Could not create the never-given semaphore");
        return;
    }

    if (xTaskCreate(sensor_task, "sensor", SENSOR_TASK_STACK_SIZE, NULL,
                    SENSOR_TASK_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not create sensor task");
        return;
    }
    if (xTaskCreate(report_task, "report", REPORT_TASK_STACK_SIZE, NULL,
                    REPORT_TASK_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not create report task");
    }
}

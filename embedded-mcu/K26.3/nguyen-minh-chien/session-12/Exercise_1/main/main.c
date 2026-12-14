#include <inttypes.h>
#include <stdbool.h>
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* ---------- Named constants ---------- */
#define BUTTON_GPIO          GPIO_NUM_0 // BOOT button, active-LOW with pull-up
#define BUTTON_POLL_MS       10
#define DEBOUNCE_MS          30

#define SENSOR_PERIOD_MS     200
#define REPORT_PERIOD_MS     1000

#define TWDT_TIMEOUT_MS      3000
#define TWDT_TRIGGER_PANIC   true
// Watch IDLE on every core. IDLE keeps running when 'report' is Blocked,
// so only 'report' is expected in the timeout log.
#define TWDT_IDLE_CORE_MASK  ((1U << portNUM_PROCESSORS) - 1U)

#define TASK_STACK_SIZE      3072
#define TASK_PRIORITY        5
#define BUTTON_STACK_SIZE    2048
#define BUTTON_PRIORITY      3

#define RESET_COUNT_MAGIC    0xA5C3F00DU

static const char *TAG = "twdt_ex1";

/* ---------- Data kept across resets (not cleared at startup) ---------- */
static RTC_NOINIT_ATTR uint32_t s_wdt_reset_count;
static RTC_NOINIT_ATTR uint32_t s_magic;

/* ---------- Shared state ---------- */
static volatile bool s_hang_requested = false;
static SemaphoreHandle_t s_never_given;

static const char *reset_reason_str(esp_reset_reason_t reason)
{
    switch (reason)
    {
        case ESP_RST_POWERON:
            return "POWERON";
        case ESP_RST_EXT:
            return "EXT (external pin)";
        case ESP_RST_SW:
            return "SW (esp_restart)";
        case ESP_RST_PANIC:
            return "PANIC";
        case ESP_RST_INT_WDT:
            return "INT_WDT";
        case ESP_RST_TASK_WDT:
            return "TASK_WDT";
        case ESP_RST_WDT:
            return "WDT (other watchdog)";
        case ESP_RST_DEEPSLEEP:
            return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:
            return "BROWNOUT";
        case ESP_RST_USB:
            return "USB (reset via USB-Serial/JTAG)";
        default:
            return "OTHER";
    }
}

// Verify on your board (trigger one timeout and read the "Reset reason" line).
// With trigger_panic = true, IDF reports the TWDT panic as ESP_RST_TASK_WDT.
static bool is_watchdog_reset(esp_reset_reason_t reason)
{
    return reason == ESP_RST_TASK_WDT;
}

static void update_reset_counter(esp_reset_reason_t reason)
{
    // RTC_NOINIT memory holds garbage after power-on, so validate before use
    if (reason == ESP_RST_POWERON || s_magic != RESET_COUNT_MAGIC)
    {
        s_wdt_reset_count = 0;
        s_magic = RESET_COUNT_MAGIC;
    }
    else if (is_watchdog_reset(reason))
    {
        s_wdt_reset_count++;
    }
}

static void sensor_task(void* arg)
{
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL)); // Subscribe myself

    uint32_t iteration = 0;
    while (1)
    {
        iteration++;
        if (iteration % (1000 / SENSOR_PERIOD_MS) == 0)
        {
            ESP_LOGI(TAG, "sensor: alive (iteration %" PRIu32 ")", iteration);
        }
        esp_task_wdt_reset(); // Feed once per iteration
        vTaskDelay(pdMS_TO_TICKS(SENSOR_PERIOD_MS));
    }
}

static void report_task(void* arg)
{
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL)); // Subscribe myself

    uint32_t iteration = 0;
    while (1)
    {
        iteration++;
        ESP_LOGI(TAG, "report: iteration %" PRIu32 " (wdt resets so far: %" PRIu32 ")", iteration,
                 s_wdt_reset_count);
        esp_task_wdt_reset(); // Feed once per iteration

        if (s_hang_requested)
        {
            ESP_LOGW(TAG, "report: hanging on a semaphore nobody will give...");
            xSemaphoreTake(s_never_given, portMAX_DELAY); // Blocked forever, CPU stays free
        }

        vTaskDelay(pdMS_TO_TICKS(REPORT_PERIOD_MS));
    }
}

static void button_task(void* arg)
{
    while (1)
    {
        while (gpio_get_level(BUTTON_GPIO) == 1)
        {
            vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
        }
        vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
        if (gpio_get_level(BUTTON_GPIO) == 0)
        {
            break;
        }
    }

    ESP_LOGW(TAG, "BOOT pressed -> 'report' will hang on its next iteration");
    s_hang_requested = true;
    vTaskDelete(NULL);
}

void app_main(void)
{
    esp_reset_reason_t reason = esp_reset_reason();
    update_reset_counter(reason);

    ESP_LOGI(TAG, "Reset reason: %s (%d)", reset_reason_str(reason), (int)reason);
    ESP_LOGI(TAG, "Total watchdog resets: %" PRIu32, s_wdt_reset_count);

    // Needs the TWDT already initialised (CONFIG_ESP_TASK_WDT_INIT=y, the default)
    esp_task_wdt_config_t twdt_config = {
        .timeout_ms = TWDT_TIMEOUT_MS,
        .idle_core_mask = TWDT_IDLE_CORE_MASK,
        .trigger_panic = TWDT_TRIGGER_PANIC,
    };
    esp_err_t err = esp_task_wdt_reconfigure(&twdt_config);
    if (err == ESP_ERR_INVALID_STATE)
    {
        ESP_LOGW(TAG, "TWDT was not initialised by IDF, calling esp_task_wdt_init()");
        err = esp_task_wdt_init(&twdt_config);
    }
    ESP_ERROR_CHECK(err);

    gpio_config_t btn_cfg = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));

    s_never_given = xSemaphoreCreateBinary();
    configASSERT(s_never_given != NULL);

    xTaskCreate(sensor_task, "sensor", TASK_STACK_SIZE, NULL, TASK_PRIORITY, NULL);
    xTaskCreate(report_task, "report", TASK_STACK_SIZE, NULL, TASK_PRIORITY, NULL);
    xTaskCreate(button_task, "button", BUTTON_STACK_SIZE, NULL, BUTTON_PRIORITY, NULL);

    ESP_LOGI(TAG, "TWDT %d ms, panic=%s. Press BOOT to hang 'report'.", TWDT_TIMEOUT_MS,
             TWDT_TRIGGER_PANIC ? "true" : "false");
}
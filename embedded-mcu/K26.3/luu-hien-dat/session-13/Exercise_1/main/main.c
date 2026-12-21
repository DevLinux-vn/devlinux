#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WAKEUP_BUTTON_GPIO          GPIO_NUM_0
#define EXTERNAL_LED_GPIO           GPIO_NUM_15
#define SLEEP_INTERVAL_US           (60ULL * 1000000ULL)
#define LED_BLINK_COUNT             3U
#define LED_BLINK_HALF_PERIOD_MS    150U
#define BUTTON_RELEASE_POLL_MS      20U
#define BUTTON_RELEASE_STABLE_MS    50U

static const char *TAG = "deep_sleep_doorbell";
static RTC_DATA_ATTR uint32_t s_button_press_count = 0U;

static const char *wakeup_cause_name(esp_sleep_wakeup_cause_t cause)
{
    switch (cause)
    {
        case ESP_SLEEP_WAKEUP_UNDEFINED:
            return "UNDEFINED: power-on or reset";
        case ESP_SLEEP_WAKEUP_EXT0:
            return "EXT0: BOOT button";
        case ESP_SLEEP_WAKEUP_TIMER:
            return "TIMER: heartbeat";
        default:
            return "OTHER";
    }
}

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason)
    {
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
            return "DEEP_SLEEP_RESET";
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

static void led_initialize(void)
{
    const gpio_config_t led_config = {
        .pin_bit_mask = 1ULL << EXTERNAL_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_config));
    ESP_ERROR_CHECK(gpio_set_level(EXTERNAL_LED_GPIO, 0));
}

static void led_blink_for_button_press(void)
{
    for (uint32_t blink = 0U; blink < LED_BLINK_COUNT; ++blink)
    {
        ESP_ERROR_CHECK(gpio_set_level(EXTERNAL_LED_GPIO, 1));
        vTaskDelay(pdMS_TO_TICKS(LED_BLINK_HALF_PERIOD_MS));
        ESP_ERROR_CHECK(gpio_set_level(EXTERNAL_LED_GPIO, 0));
        vTaskDelay(pdMS_TO_TICKS(LED_BLINK_HALF_PERIOD_MS));
    }
}

static void button_initialize_for_digital_read(void)
{
    const gpio_config_t button_config = {
        .pin_bit_mask = 1ULL << WAKEUP_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button_config));
}

static void wait_for_button_release(void)
{
    /* ext0 la wake theo muc, can nha nut truoc khi arm lai nguon wake. */
    while (gpio_get_level(WAKEUP_BUTTON_GPIO) == 0)
    {
        ESP_LOGI(TAG, "Dang cho nha nut BOOT truoc khi ngu");
        vTaskDelay(pdMS_TO_TICKS(BUTTON_RELEASE_POLL_MS));
    }
    vTaskDelay(pdMS_TO_TICKS(BUTTON_RELEASE_STABLE_MS));
}

static void configure_sleep_wake_sources(void)
{
    ESP_ERROR_CHECK(rtc_gpio_init(WAKEUP_BUTTON_GPIO));
    ESP_ERROR_CHECK(rtc_gpio_set_direction(WAKEUP_BUTTON_GPIO, RTC_GPIO_MODE_INPUT_ONLY));
    ESP_ERROR_CHECK(rtc_gpio_pullup_en(WAKEUP_BUTTON_GPIO));
    ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(WAKEUP_BUTTON_GPIO));

    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(SLEEP_INTERVAL_US));
    ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(WAKEUP_BUTTON_GPIO, 0));
}

void app_main(void)
{
    const esp_sleep_wakeup_cause_t wakeup_cause = esp_sleep_get_wakeup_cause();
    ESP_LOGI(TAG, "Wakeup cause: %s", wakeup_cause_name(wakeup_cause));
    if (wakeup_cause == ESP_SLEEP_WAKEUP_UNDEFINED)
    {
        ESP_LOGI(TAG, "Startup/reset reason: %s", reset_reason_name(esp_reset_reason()));
    }

    if (wakeup_cause == ESP_SLEEP_WAKEUP_EXT0 || wakeup_cause == ESP_SLEEP_WAKEUP_TIMER)
    {
        ESP_ERROR_CHECK(rtc_gpio_deinit(WAKEUP_BUTTON_GPIO));
    }

    led_initialize();
    button_initialize_for_digital_read();

    if (wakeup_cause == ESP_SLEEP_WAKEUP_EXT0)
    {
        ++s_button_press_count;
        ESP_LOGI(TAG, "Nut BOOT lan thuong; tong so lan nhan=%" PRIu32, s_button_press_count);
        led_blink_for_button_press();
    }
    else if (wakeup_cause == ESP_SLEEP_WAKEUP_TIMER)
    {
        ESP_LOGI(TAG, "Heartbeat sau 60 giay; tong so lan nhan BOOT=%" PRIu32,
                 s_button_press_count);
    }
    else
    {
        ESP_LOGI(TAG, "Khoi dong; tong so lan nhan BOOT=%" PRIu32, s_button_press_count);
    }

    wait_for_button_release();
    configure_sleep_wake_sources();

    ESP_LOGI(TAG, "Vao deep sleep; timer=60 giay, BOOT GPIO%d muc LOW",
             (int) WAKEUP_BUTTON_GPIO);
    esp_deep_sleep_start();
}

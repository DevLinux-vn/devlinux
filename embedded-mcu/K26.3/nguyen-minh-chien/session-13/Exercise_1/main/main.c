#include <inttypes.h>
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WAKEUP_BUTTON_GPIO GPIO_NUM_0
#define LED_GPIO           GPIO_NUM_15

#define SLEEP_TIME_S       60
#define BLINK_COUNT        3
#define BLINK_HALF_PERIOD_MS 150
#define BUTTON_POLL_MS     20
#define BUTTON_DEBOUNCE_MS 50

static const char *TAG = "doorbell";

// RTC memory giữ được nội dung qua deep sleep.
// Sau khi mất nguồn, biến được khởi tạo lại về 0.
static RTC_DATA_ATTR uint32_t s_press_count = 0;

static const char *wakeup_cause_str(esp_sleep_wakeup_cause_t cause)
{
    switch (cause)
    {
        case ESP_SLEEP_WAKEUP_UNDEFINED:
            return "POWER-ON or RESET";
        case ESP_SLEEP_WAKEUP_TIMER:
            return "TIMER";
        case ESP_SLEEP_WAKEUP_EXT0:
            return "BOOT BUTTON (EXT0)";
        default:
            return "OTHER";
    }
}

static const char *reset_reason_str(esp_reset_reason_t reason)
{
    switch (reason)
    {
        case ESP_RST_POWERON:
            return "POWERON";
        case ESP_RST_SW:
            return "SOFTWARE RESET";
        case ESP_RST_PANIC:
            return "PANIC";
        case ESP_RST_DEEPSLEEP:
            return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:
            return "BROWNOUT";
        case ESP_RST_USB:
            return "USB RESET";
        default:
            return "OTHER";
    }
}

static void led_init(void)
{
    gpio_config_t led_cfg = {
        .pin_bit_mask = 1ULL << LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };

    ESP_ERROR_CHECK(gpio_config(&led_cfg));
    gpio_set_level(LED_GPIO, 0);
}

static void button_init(void)
{
    gpio_config_t button_cfg = {
        .pin_bit_mask = 1ULL << WAKEUP_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };

    ESP_ERROR_CHECK(gpio_config(&button_cfg));
}

static void led_blink(uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        gpio_set_level(LED_GPIO, 1);
        vTaskDelay(pdMS_TO_TICKS(BLINK_HALF_PERIOD_MS));

        gpio_set_level(LED_GPIO, 0);
        vTaskDelay(pdMS_TO_TICKS(BLINK_HALF_PERIOD_MS));
    }
}

static void wait_for_button_release(void)
{
    while (gpio_get_level(WAKEUP_BUTTON_GPIO) == 0)
    {
        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
    }

    // Chờ dội tiếp điểm ổn định sau khi nhả nút.
    vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
}

void app_main(void)
{
    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    esp_reset_reason_t reset_reason = esp_reset_reason();

    /*
     * Sau EXT0 wake, GPIO0 vừa được dùng như RTC GPIO.
     * Đưa chân về digital GPIO trước khi cấu hình và đọc nó.
     */
    if (cause == ESP_SLEEP_WAKEUP_EXT0)
    {
        ESP_ERROR_CHECK(rtc_gpio_deinit(WAKEUP_BUTTON_GPIO));
    }

    led_init();
    button_init();

    ESP_LOGI(TAG, "Wakeup cause: %s", wakeup_cause_str(cause));

    if (cause == ESP_SLEEP_WAKEUP_EXT0)
    {
        led_blink(BLINK_COUNT);

        s_press_count++;
        ESP_LOGI(TAG, "Doorbell pressed %" PRIu32 " time(s)", s_press_count);
    }
    else if (cause == ESP_SLEEP_WAKEUP_TIMER)
    {
        ESP_LOGI(TAG, "Heartbeat: press count = %" PRIu32, s_press_count);
    }
    else
    {
        if (reset_reason == ESP_RST_POWERON)
        {
            ESP_LOGI(TAG, "Power-on startup. Press count = %" PRIu32, s_press_count);
        }
        else
        {
            ESP_LOGI(TAG, "Reset reason: %s. Press count = %" PRIu32,
                     reset_reason_str(reset_reason),
                     s_press_count);
        }
    }

    // ext0 là kích hoạt theo mức LOW; phải nhả nút trước khi ngủ lại.
    wait_for_button_release();

    gpio_set_level(LED_GPIO, 0);

    // Timer API nhận thời gian theo micro giây.
    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(
        (uint64_t)SLEEP_TIME_S * 1000000ULL));

    // Đánh thức từ GPIO0 khi nút kéo chân xuống LOW.
    ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(WAKEUP_BUTTON_GPIO, 0));

    // Pull-up RTC cần duy trì mức HIGH khi nút đang nhả trong deep sleep.
    ESP_ERROR_CHECK(rtc_gpio_pullup_en(WAKEUP_BUTTON_GPIO));
    ESP_ERROR_CHECK(rtc_gpio_pulldown_dis(WAKEUP_BUTTON_GPIO));

    ESP_LOGI(TAG, "Entering deep sleep for %d seconds", SLEEP_TIME_S);
    esp_deep_sleep_start();
}
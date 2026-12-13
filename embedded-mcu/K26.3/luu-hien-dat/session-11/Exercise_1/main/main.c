#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BOOT_BUTTON_GPIO          GPIO_NUM_0
#define EXTERNAL_LED_GPIO         GPIO_NUM_15
#define GPTIMER_RESOLUTION_HZ     1000000U
#define GPTIMER_ALARM_PERIOD_US   1000U
#define BUTTON_TASK_PERIOD_MS     10U
#define BUTTON_DEBOUNCE_MS        20U
#define BUTTON_LONG_PRESS_MS      1000U
#define STOPWATCH_LOG_PERIOD_MS   100U
#define LED_BLINK_HALF_PERIOD_MS  500U
#define BUTTON_TASK_STACK_SIZE    4096U
#define BUTTON_TASK_PRIORITY      5U

static const char *TAG = "gptimer_stopwatch";
static gptimer_handle_t s_gptimer;
static volatile uint32_t s_elapsed_ms;
static portMUX_TYPE s_elapsed_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_stopwatch_running;

static bool IRAM_ATTR gptimer_alarm_callback(gptimer_handle_t timer,
                                            const gptimer_alarm_event_data_t *event_data,
                                            void *user_context)
{
    (void) timer;
    (void) event_data;
    (void) user_context;

    portENTER_CRITICAL_ISR(&s_elapsed_mux);
    ++s_elapsed_ms;
    portEXIT_CRITICAL_ISR(&s_elapsed_mux);
    return false;
}

static uint32_t stopwatch_elapsed_snapshot(void)
{
    uint32_t snapshot;
    portENTER_CRITICAL(&s_elapsed_mux);
    snapshot = s_elapsed_ms;
    portEXIT_CRITICAL(&s_elapsed_mux);
    return snapshot;
}

static bool stopwatch_start_or_pause(void)
{
    esp_err_t err;
    if (s_stopwatch_running) {
        err = gptimer_stop(s_gptimer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Could not pause GPTimer: %s", esp_err_to_name(err));
            return false;
        }
        s_stopwatch_running = false;
        ESP_LOGI(TAG, "Stopwatch paused");
    } else {
        err = gptimer_start(s_gptimer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Could not start GPTimer: %s", esp_err_to_name(err));
            return false;
        }
        s_stopwatch_running = true;
        ESP_LOGI(TAG, "Stopwatch started");
    }

    return true;
}

static bool stopwatch_reset_and_pause(void)
{
    if (s_stopwatch_running) {
        const esp_err_t err = gptimer_stop(s_gptimer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Could not stop GPTimer for reset: %s", esp_err_to_name(err));
            return false;
        }
        s_stopwatch_running = false;
    }

    portENTER_CRITICAL(&s_elapsed_mux);
    s_elapsed_ms = 0U;
    portEXIT_CRITICAL(&s_elapsed_mux);
    ESP_LOGI(TAG, "Stopwatch reset to 00:00.000 and paused");
    return true;
}

static void stopwatch_log_time(uint32_t elapsed_ms)
{
    const uint32_t minutes = elapsed_ms / 60000U;
    const uint32_t seconds = (elapsed_ms / 1000U) % 60U;
    const uint32_t milliseconds = elapsed_ms % 1000U;
    ESP_LOGI(TAG, "Elapsed: %02" PRIu32 ":%02" PRIu32 ".%03" PRIu32,
             minutes, seconds, milliseconds);
}

static void update_led(uint32_t elapsed_ms, bool *led_is_on)
{
    bool requested_led_state = false;
    if (s_stopwatch_running) {
        requested_led_state = (elapsed_ms % 1000U) < LED_BLINK_HALF_PERIOD_MS;
    }

    if (requested_led_state == *led_is_on) {
        return;
    }

    const esp_err_t err = gpio_set_level(EXTERNAL_LED_GPIO, requested_led_state ? 1 : 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not update LED: %s", esp_err_to_name(err));
        return;
    }
    *led_is_on = requested_led_state;
}

static void button_and_display_task(void *argument)
{
    (void) argument;

    int stable_button_level = 1;
    int candidate_button_level = 1;
    TickType_t candidate_since = xTaskGetTickCount();
    TickType_t press_started_at = 0U;
    TickType_t last_log_at = candidate_since;
    bool long_press_handled = false;
    bool led_is_on = false;

    const TickType_t debounce_ticks = pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS);
    const TickType_t long_press_ticks = pdMS_TO_TICKS(BUTTON_LONG_PRESS_MS);
    const TickType_t log_period_ticks = pdMS_TO_TICKS(STOPWATCH_LOG_PERIOD_MS);

    while (true) {
        const TickType_t now = xTaskGetTickCount();
        const int raw_button_level = gpio_get_level(BOOT_BUTTON_GPIO);

        if (raw_button_level != candidate_button_level) {
            candidate_button_level = raw_button_level;
            candidate_since = now;
        }

        if (candidate_button_level != stable_button_level &&
            (TickType_t)(now - candidate_since) >= debounce_ticks) {
            stable_button_level = candidate_button_level;
            if (stable_button_level == 0) {
                press_started_at = now;
                long_press_handled = false;
            } else if (!long_press_handled) {
                (void) stopwatch_start_or_pause();
            }
        }

        if (stable_button_level == 0 && !long_press_handled &&
            (TickType_t)(now - press_started_at) >= long_press_ticks) {
            long_press_handled = true;
            (void) stopwatch_reset_and_pause();
        }

        /* One protected read supplies both the LED phase and any log line. */
        const uint32_t elapsed_snapshot = stopwatch_elapsed_snapshot();
        update_led(elapsed_snapshot, &led_is_on);

        if ((TickType_t)(now - last_log_at) >= log_period_ticks) {
            last_log_at = now;
            stopwatch_log_time(elapsed_snapshot);
        }

        vTaskDelay(pdMS_TO_TICKS(BUTTON_TASK_PERIOD_MS));
    }
}

static void gpio_initialize(void)
{
    const gpio_config_t button_config = {
        .pin_bit_mask = 1ULL << BOOT_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button_config));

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

static void gptimer_initialize(void)
{
    const gptimer_config_t timer_config = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = GPTIMER_RESOLUTION_HZ,
    };
    ESP_ERROR_CHECK(gptimer_new_timer(&timer_config, &s_gptimer));

    const gptimer_alarm_config_t alarm_config = {
        .alarm_count = GPTIMER_ALARM_PERIOD_US,
        .reload_count = 0U,
        .flags.auto_reload_on_alarm = true,
    };
    ESP_ERROR_CHECK(gptimer_set_alarm_action(s_gptimer, &alarm_config));

    const gptimer_event_callbacks_t callbacks = {
        .on_alarm = gptimer_alarm_callback,
    };
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(s_gptimer, &callbacks, NULL));
    ESP_ERROR_CHECK(gptimer_enable(s_gptimer));
}

void app_main(void)
{
    gpio_initialize();
    gptimer_initialize();

    ESP_LOGI(TAG, "Stopwatch ready and paused at 00:00.000; BOOT short=toggle, long=reset");
    const BaseType_t task_created = xTaskCreate(
        button_and_display_task,
        "stopwatch_ui",
        BUTTON_TASK_STACK_SIZE,
        NULL,
        BUTTON_TASK_PRIORITY,
        NULL);
    if (task_created != pdPASS) {
        ESP_LOGE(TAG, "Could not create stopwatch button task");
    }
}

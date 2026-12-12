#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ---------- Named constants ---------- */
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define LED_GPIO                GPIO_NUM_15

#define TIMER_RESOLUTION_HZ     1000000U    // 1 MHz -> 1 tick = 1 us
#define TIMER_ALARM_COUNT       1000U       // 1000 us = 1 ms

#define BUTTON_POLL_MS          10U         // button task sampling period
#define DEBOUNCE_MS             20U         // stable time required
#define DEBOUNCE_SAMPLES        (DEBOUNCE_MS / BUTTON_POLL_MS)
#define LONG_PRESS_MS           1000U       // hold time for reset
#define LED_HALF_PERIOD_MS      500U        // 1 Hz blink
#define LED_TASK_PERIOD_MS      10U
#define PRINT_PERIOD_MS         100U

#define BUTTON_PRESSED_LEVEL    0           // pull-up, pressed = LOW

static const char *TAG = "STOPWATCH";

/* ---------- Shared state ---------- */
static volatile uint32_t s_elapsed_ms = 0;  // written by ISR (+1) and by reset
static volatile bool     s_running    = false;
static gptimer_handle_t  s_gptimer    = NULL;

/*
 * ISR: only increments the counter and returns.
 * The increment is atomic (see the explanation below).
 */
static bool IRAM_ATTR timer_1ms_cb(gptimer_handle_t timer,
                                   const gptimer_alarm_event_data_t *edata,
                                   void *user_ctx)
{
    __atomic_fetch_add(&s_elapsed_ms, 1U, __ATOMIC_RELAXED);
    return false;
}

/* Read the counter exactly once into a local snapshot */
static inline uint32_t elapsed_snapshot(void)
{
    return __atomic_load_n(&s_elapsed_ms, __ATOMIC_RELAXED);
}

/* ---------- Start / pause / reset ---------- */
static void stopwatch_start(void)
{
    esp_err_t err = gptimer_start(s_gptimer);
    if (err == ESP_OK) {
        s_running = true;
    } else {
        ESP_LOGE(TAG, "gptimer_start failed: %s", esp_err_to_name(err));
    }
}

static void stopwatch_pause(void)
{
    esp_err_t err = gptimer_stop(s_gptimer);   // counter keeps its value
    if (err == ESP_OK) {
        s_running = false;
    } else {
        ESP_LOGE(TAG, "gptimer_stop failed: %s", esp_err_to_name(err));
    }
}

static void stopwatch_reset(void)
{
    // 1. Stop the timer first: no new alarm after this point
    if (s_running) {
        esp_err_t err = gptimer_stop(s_gptimer);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "gptimer_stop failed: %s", esp_err_to_name(err));
            return;
        }
        s_running = false;
    }
    // 2. Clear the hardware counter (sub-millisecond residue) and the ms counter
    esp_err_t err = gptimer_set_raw_count(s_gptimer, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gptimer_set_raw_count failed: %s", esp_err_to_name(err));
    }
    __atomic_store_n(&s_elapsed_ms, 0U, __ATOMIC_SEQ_CST);
}

/* ---------- Button task: debounce + short/long press ---------- */
static void button_task(void *arg)
{
    int      last_raw       = !BUTTON_PRESSED_LEVEL;
    int      debounced      = !BUTTON_PRESSED_LEVEL;
    uint32_t stable_samples = 0;
    uint32_t held_ms        = 0;
    bool     long_handled   = false;

    while (1) {
        int raw = gpio_get_level(BOOT_BUTTON_GPIO);

        // Debounce: raw level must stay the same for DEBOUNCE_SAMPLES polls
        if (raw == last_raw) {
            if (stable_samples < DEBOUNCE_SAMPLES) {
                stable_samples++;
            }
        } else {
            last_raw = raw;
            stable_samples = 0;
        }

        if (stable_samples >= DEBOUNCE_SAMPLES && raw != debounced) {
            debounced = raw;

            if (debounced == BUTTON_PRESSED_LEVEL) {
                // Press began
                held_ms = 0;
                long_handled = false;
            } else {
                // Release: short press only if no long press was handled
                if (!long_handled) {
                    if (s_running) {
                        stopwatch_pause();
                    } else {
                        stopwatch_start();
                    }
                }
            }
        }

        // While held: detect long press once
        if (debounced == BUTTON_PRESSED_LEVEL && !long_handled) {
            held_ms += BUTTON_POLL_MS;
            if (held_ms >= LONG_PRESS_MS) {
                long_handled = true;
                stopwatch_reset();        // reset + paused, no toggle on release
            }
        }

        vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
    }
}

/* ---------- LED task: blink from the elapsed counter ---------- */
static void led_task(void *arg)
{
    while (1) {
        int level = 0;
        if (s_running) {
            uint32_t ms = elapsed_snapshot();
            level = ((ms / LED_HALF_PERIOD_MS) % 2U) == 0U ? 1 : 0;
        }
        gpio_set_level(LED_GPIO, level);
        vTaskDelay(pdMS_TO_TICKS(LED_TASK_PERIOD_MS));
    }
}

void app_main(void)
{
    // ----- GPIO -----
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << BOOT_BUTTON_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));

    gpio_config_t led_cfg = {
        .pin_bit_mask = (1ULL << LED_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_cfg));
    ESP_ERROR_CHECK(gpio_set_level(LED_GPIO, 0));

    // ----- GPTimer: new -> set alarm -> register callback -> enable -----
    gptimer_config_t timer_cfg = {
        .clk_src       = GPTIMER_CLK_SRC_DEFAULT,
        .direction     = GPTIMER_COUNT_UP,
        .resolution_hz = TIMER_RESOLUTION_HZ,
    };
    ESP_ERROR_CHECK(gptimer_new_timer(&timer_cfg, &s_gptimer));

    gptimer_alarm_config_t alarm_cfg = {
        .alarm_count  = TIMER_ALARM_COUNT,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    ESP_ERROR_CHECK(gptimer_set_alarm_action(s_gptimer, &alarm_cfg));

    gptimer_event_callbacks_t cbs = {
        .on_alarm = timer_1ms_cb,
    };
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(s_gptimer, &cbs, NULL));
    ESP_ERROR_CHECK(gptimer_enable(s_gptimer));
    // Timer is NOT started here: the stopwatch starts paused at zero.

    // ----- Tasks -----
    xTaskCreate(button_task, "button", 3072, NULL, 5, NULL);
    xTaskCreate(led_task,    "led",    2048, NULL, 4, NULL);

    ESP_LOGI(TAG, "Stopwatch ready (paused at 00:00.000)");

    // ----- Print elapsed time every 100 ms -----
    while (1) {
        uint32_t ms = elapsed_snapshot();           // single read
        uint32_t minutes = ms / 60000U;
        uint32_t seconds = (ms / 1000U) % 60U;
        uint32_t millis  = ms % 1000U;
        ESP_LOGI(TAG, "%02lu:%02lu.%03lu %s",
                 (unsigned long)minutes, (unsigned long)seconds,
                 (unsigned long)millis, s_running ? "RUN" : "PAUSE");
        vTaskDelay(pdMS_TO_TICKS(PRINT_PERIOD_MS));
    }
}
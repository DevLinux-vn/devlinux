/*
 * Exercise 1 - Mini voltmeter with threshold alarm (hysteresis)
 * Target: ESP32-S3 (curve-fitting calibration is NOT available on plain ESP32)
 *
 * Wiring:
 *   Potentiometer outer pins -> 3V3 and GND
 *   Potentiometer wiper      -> GPIO4 (ADC1_CHANNEL_3)
 *   LED anode (via 220-330R) -> GPIO15
 *   LED cathode              -> GND
 *
 * ADC range note: with ADC_ATTEN_DB_12 the effective calibrated input range
 * is about 0 - 2.9 V (datasheet, ADC characteristics). The potentiometer can
 * reach 3.3 V, but readings above ~2.9 V saturate and are not accurate.
 * The thresholds below (1800 / 2000 mV) are well inside the valid range.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ---- Configuration constants ---- */
#define ADC_UNIT_USED        ADC_UNIT_1
#define ADC_CHANNEL_USED     ADC_CHANNEL_3   /* GPIO4 on ESP32-S3 */
#define ADC_ATTEN_USED       ADC_ATTEN_DB_12 /* valid range ~0 - 2900 mV */
#define LED_GPIO             GPIO_NUM_15
#define SAMPLE_COUNT         16U             /* samples averaged per reading (>= 8) */
#define REPORT_PERIOD_MS     500U

#define THRESHOLD_HIGH_MV    2000            /* above this  -> LED on  */
#define THRESHOLD_LOW_MV     1800            /* below this  -> LED off */

static const char* TAG = "voltmeter";

/* Create the curve-fitting calibration handle once. Returns true on success. */
static bool calibration_init(adc_cali_handle_t* out_handle)
{
    adc_cali_curve_fitting_config_t config = {
        .unit_id = ADC_UNIT_USED,
        .atten = ADC_ATTEN_USED,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };

    esp_err_t err = adc_cali_create_scheme_curve_fitting(&config, out_handle);
    if (err == ESP_OK)
    {
        return true;
    }

    *out_handle = NULL;
    ESP_LOGW(TAG, "Calibration unavailable (%s): logging raw counts only", esp_err_to_name(err));
    return false;
}

/*
 * Average SAMPLE_COUNT raw readings. Failed reads are skipped (no reboot).
 * Returns the number of valid samples; *out_avg is only valid if > 0.
 *
 * Design choice: average RAW counts, then convert ONCE. This is cheaper than
 * 16 conversions, and over the tiny spread of noise the calibration curve is
 * practically linear, so the result is equivalent to averaging millivolts.
 */
static uint32_t read_average_raw(adc_oneshot_unit_handle_t adc, int* out_avg)
{
    uint32_t sum = 0;
    uint32_t valid = 0;

    for (uint32_t i = 0; i < SAMPLE_COUNT; ++i)
    {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(adc, ADC_CHANNEL_USED, &raw);
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "adc_oneshot_read failed: %s (sample skipped)", esp_err_to_name(err));
            continue;
        }
        sum += (uint32_t) raw;
        valid++;
    }

    if (valid > 0)
    {
        *out_avg = (int) (sum / valid);
    }
    return valid;
}

void app_main(void)
{
    /* ---- LED setup: start OFF ---- */
    gpio_config_t led_cfg = {
        .pin_bit_mask = 1ULL << LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_cfg));
    ESP_ERROR_CHECK(gpio_set_level(LED_GPIO, 0));
    bool led_on = false; /* remembered state = the "memory" of hysteresis */

    /* ---- ADC setup ---- */
    adc_oneshot_unit_handle_t adc_handle = NULL;
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_USED,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_USED,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, ADC_CHANNEL_USED, &chan_cfg));

    adc_cali_handle_t cali_handle = NULL;
    bool cali_ok = calibration_init(&cali_handle);

    ESP_LOGI(TAG, "Ready. ON above %d mV, OFF below %d mV", THRESHOLD_HIGH_MV, THRESHOLD_LOW_MV);

    while (1)
    {
        int raw = 0;
        uint32_t valid = read_average_raw(adc_handle, &raw);

        if (valid == 0)
        {
            ESP_LOGW(TAG, "All samples failed this cycle, skipping");
        }
        else if (!cali_ok)
        {
            ESP_LOGW(TAG, "raw=%d (no calibration, alarm disabled)", raw);
        }
        else
        {
            int mv = 0;
            esp_err_t err = adc_cali_raw_to_voltage(cali_handle, raw, &mv);
            if (err != ESP_OK)
            {
                ESP_LOGW(TAG, "raw_to_voltage failed: %s", esp_err_to_name(err));
            }
            else
            {
                ESP_LOGI(TAG, "raw=%d, voltage=%d mV, LED=%s", raw, mv, led_on ? "ON" : "OFF");

                /* Hysteresis: 1800..2000 mV inclusive keeps the previous state */
                bool new_state = led_on;
                if (mv > THRESHOLD_HIGH_MV)
                {
                    new_state = true;
                }
                else if (mv < THRESHOLD_LOW_MV)
                {
                    new_state = false;
                }

                if (new_state != led_on)
                {
                    led_on = new_state;
                    ESP_ERROR_CHECK(gpio_set_level(LED_GPIO, led_on ? 1 : 0));
                    ESP_LOGI(TAG, "ALARM changed: LED %s at %d mV", led_on ? "ON" : "OFF", mv);
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(REPORT_PERIOD_MS));
    }
}
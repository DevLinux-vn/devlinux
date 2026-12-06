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

#define ADC_UNIT_USED              ADC_UNIT_1
#define ADC_CHANNEL_USED           ADC_CHANNEL_3 /* ESP32-S3 GPIO4 */
#define ADC_ATTENUATION_USED       ADC_ATTEN_DB_12
#define ADC_BITWIDTH_USED          ADC_BITWIDTH_DEFAULT
#define ADC_SAMPLE_COUNT           8U
#define ADC_MAX_SAMPLE_ATTEMPTS    (ADC_SAMPLE_COUNT * 2U)
#define MEASUREMENT_PERIOD_MS      500U

#define POTENTIOMETER_PIN          GPIO_NUM_4
#define ALARM_LED_PIN              GPIO_NUM_15

#define ALARM_TURN_ON_THRESHOLD_MV 2000
#define ALARM_TURN_OFF_THRESHOLD_MV 1800

/* ADC1 at 12 dB attenuation has an effective calibrated range of about 0-2.9 V. */

static const char *TAG = "adc_voltmeter_alarm";

static bool calibration_init(adc_unit_t unit, adc_atten_t attenuation,
                             adc_cali_handle_t *calibration_handle)
{
    const adc_cali_curve_fitting_config_t calibration_config = {
        .unit_id = unit,
        .atten = attenuation,
        .bitwidth = ADC_BITWIDTH_USED,
    };

    const esp_err_t err = adc_cali_create_scheme_curve_fitting(
        &calibration_config, calibration_handle);
    if (err == ESP_OK) {
        return true;
    }

    *calibration_handle = NULL;
    ESP_LOGW(TAG, "Curve-fitting calibration unavailable (%s); logging raw ADC only",
             esp_err_to_name(err));
    return false;
}

static bool adc_read_average(adc_oneshot_unit_handle_t adc_handle,
                             uint32_t *raw_average,
                             uint32_t *successful_samples)
{
    uint32_t raw_sum = 0U;
    *successful_samples = 0U;

    for (uint32_t attempt = 0U;
         attempt < ADC_MAX_SAMPLE_ATTEMPTS && *successful_samples < ADC_SAMPLE_COUNT;
         ++attempt) {
        int raw_sample = 0;
        const esp_err_t err = adc_oneshot_read(adc_handle, ADC_CHANNEL_USED, &raw_sample);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "ADC attempt %" PRIu32 "/%u failed: %s",
                     attempt + 1U, ADC_MAX_SAMPLE_ATTEMPTS, esp_err_to_name(err));
            continue;
        }

        raw_sum += (uint32_t) raw_sample;
        ++(*successful_samples);
    }

    if (*successful_samples < ADC_SAMPLE_COUNT) {
        ESP_LOGW(TAG, "Only %" PRIu32 "/%u valid ADC samples; skipping this measurement",
                 *successful_samples, ADC_SAMPLE_COUNT);
        return false;
    }

    *raw_average = raw_sum / *successful_samples;
    return true;
}

static void update_alarm_led(bool *alarm_is_on, int voltage_mv)
{
    bool requested_state = *alarm_is_on;
    if (voltage_mv > ALARM_TURN_ON_THRESHOLD_MV) {
        requested_state = true;
    } else if (voltage_mv < ALARM_TURN_OFF_THRESHOLD_MV) {
        requested_state = false;
    }

    if (requested_state == *alarm_is_on) {
        return;
    }

    const int led_level = requested_state ? 1 : 0;
    const esp_err_t err = gpio_set_level(ALARM_LED_PIN, led_level);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not change alarm LED state: %s", esp_err_to_name(err));
        return;
    }

    *alarm_is_on = requested_state;
    ESP_LOGI(TAG, "Alarm LED %s at %d mV", *alarm_is_on ? "ON" : "OFF", voltage_mv);
}

void app_main(void)
{
    const gpio_config_t led_config = {
        .pin_bit_mask = 1ULL << ALARM_LED_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_config));
    ESP_ERROR_CHECK(gpio_set_level(ALARM_LED_PIN, 0));
    bool alarm_is_on = false;

    adc_oneshot_unit_handle_t adc_handle = NULL;
    const adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id = ADC_UNIT_USED,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_config, &adc_handle));

    const adc_oneshot_chan_cfg_t channel_config = {
        .atten = ADC_ATTENUATION_USED,
        .bitwidth = ADC_BITWIDTH_USED,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, ADC_CHANNEL_USED, &channel_config));

    adc_cali_handle_t calibration_handle = NULL;
    const bool calibration_available = calibration_init(
        ADC_UNIT_USED, ADC_ATTENUATION_USED, &calibration_handle);

    ESP_LOGI(TAG,
             "Voltmeter ready: ADC1 channel 3/GPIO4, 12 dB attenuation, "
             "effective calibrated range about 0-2.9 V; LED GPIO15 starts OFF");

    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        uint32_t raw_average = 0U;
        uint32_t successful_samples = 0U;
        if (!adc_read_average(adc_handle, &raw_average, &successful_samples)) {
            ESP_LOGW(TAG, "No valid ADC samples this period; alarm state unchanged");
            vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(MEASUREMENT_PERIOD_MS));
            continue;
        }

        if (!calibration_available) {
            ESP_LOGI(TAG, "raw_avg=%" PRIu32 " (%" PRIu32 "/%u samples; no calibration)",
                     raw_average, successful_samples, ADC_SAMPLE_COUNT);
        } else {
            int voltage_mv = 0;
            const esp_err_t err = adc_cali_raw_to_voltage(
                calibration_handle, (int) raw_average, &voltage_mv);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Voltage conversion failed: %s; raw_avg=%" PRIu32,
                         esp_err_to_name(err), raw_average);
            } else {
                ESP_LOGI(TAG, "raw_avg=%" PRIu32 " (%" PRIu32 "/%u samples), voltage=%d mV",
                         raw_average, successful_samples, ADC_SAMPLE_COUNT, voltage_mv);
                update_alarm_led(&alarm_is_on, voltage_mv);
            }
        }

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(MEASUREMENT_PERIOD_MS));
    }
}

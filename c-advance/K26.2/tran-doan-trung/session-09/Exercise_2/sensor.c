/**
 * @file sensor.c
 * @brief Implementation of 12-bit ADC Sensor Driver & Moving Average Filter.
 */

#include "sensor.h"
#include <stddef.h>

uint32_t sensor_adc_to_mv(uint32_t raw_adc)
{
    if (raw_adc > SENSOR_ADC_MAX_RAW) {
        return 0U;
    }

    return (raw_adc * SENSOR_VREF_MV) / SENSOR_ADC_MAX_RAW;
}

uint32_t sensor_moving_average(const uint32_t *p_samples, uint32_t count)
{
    if ((NULL == p_samples) || (0U == count)) {
        return 0U;
    }

    uint64_t sum = 0ULL;
    for (uint32_t i = 0U; i < count; ++i) {
        sum += (uint64_t)p_samples[i];
    }

    return (uint32_t)(sum / (uint64_t)count);
}

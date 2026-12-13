/**
 * @file sensor.h
 * @brief 12-bit ADC Sensor Driver & Moving Average Filter Interface.
 */

#ifndef SENSOR_H
#define SENSOR_H

#include <stdint.h>

/** @brief Maximum valid 12-bit raw ADC reading. */
#define SENSOR_ADC_MAX_RAW  4095U

/** @brief Reference voltage in millivolts (3.3V). */
#define SENSOR_VREF_MV      3300U

/**
 * @brief Convert raw ADC (12-bit) to millivolts.
 * @param[in] raw_adc Valid range: 0-4095.
 * @return Millivolts (0-3300), or 0 if out of range (> 4095).
 */
uint32_t sensor_adc_to_mv(uint32_t raw_adc);

/**
 * @brief Calculate the moving average of an array of samples.
 * @param[in] p_samples Array of millivolt readings. Must not be NULL.
 * @param[in] count     Number of samples.
 * @return Average in millivolts, or 0 if count is 0 or p_samples is NULL.
 */
uint32_t sensor_moving_average(const uint32_t *p_samples, uint32_t count);

#endif /* SENSOR_H */

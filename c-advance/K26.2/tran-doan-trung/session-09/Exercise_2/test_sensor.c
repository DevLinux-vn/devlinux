/**
 * @file test_sensor.c
 * @brief Unit tests for Sensor Driver using Unity Test Framework.
 */

#include "unity.h"
#include "sensor.h"
#include <stddef.h>

/**
 * @brief Unity setup hook executed before each test case.
 */
void setUp(void)
{
}

/**
 * @brief Unity teardown hook executed after each test case.
 */
void tearDown(void)
{
}

/**
 * @brief Verify ADC conversion at zero input (0 -> 0 mV).
 */
void test_adc_zero(void)
{
    TEST_ASSERT_EQUAL_INT32(0, (int32_t)sensor_adc_to_mv(0U));
}

/**
 * @brief Verify ADC conversion at max valid 12-bit input (4095 -> 3300 mV).
 */
void test_adc_max(void)
{
    TEST_ASSERT_EQUAL_INT32(3300, (int32_t)sensor_adc_to_mv(4095U));
}

/**
 * @brief Verify ADC conversion at midscale input (2048 -> ~1650 mV).
 */
void test_sensor_adc_midscale(void)
{
    uint32_t raw_adc = 2048U;
    uint32_t result_mv = sensor_adc_to_mv(raw_adc);
    TEST_ASSERT_UINT32_WITHIN(1U, 1650U, result_mv);
}

/**
 * @brief Verify out-of-range ADC input (4096) safely returns 0.
 */
void test_adc_out_of_range(void)
{
    TEST_ASSERT_EQUAL_INT32(0, (int32_t)sensor_adc_to_mv(4096U));
}

/**
 * @brief Verify moving average calculation on a valid 4-sample array.
 */
void test_moving_average_valid(void)
{
    const uint32_t samples[] = { 1000U, 2000U, 3000U, 4000U };
    uint32_t avg = sensor_moving_average(samples, 4U);
    TEST_ASSERT_EQUAL_INT32(2500, (int32_t)avg);
}

/**
 * @brief Verify moving average safely returns 0 when count is 0 (no div-by-zero).
 */
void test_moving_average_zero_count(void)
{
    const uint32_t samples[] = { 1000U, 2000U };
    TEST_ASSERT_EQUAL_INT32(0, (int32_t)sensor_moving_average(samples, 0U));
    TEST_ASSERT_EQUAL_INT32(0, (int32_t)sensor_moving_average(NULL, 2U));
}

/**
 * @brief Test runner entry point executing all Unity test cases.
 * @return 0 if all tests pass, non-zero otherwise.
 */
int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_adc_zero);
    RUN_TEST(test_adc_max);
    RUN_TEST(test_sensor_adc_midscale);
    RUN_TEST(test_adc_out_of_range);
    RUN_TEST(test_moving_average_valid);
    RUN_TEST(test_moving_average_zero_count);

    return UNITY_END();
}

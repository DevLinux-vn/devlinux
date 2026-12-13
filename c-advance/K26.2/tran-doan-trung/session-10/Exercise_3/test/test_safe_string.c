/**
 * @file test_safe_string.c
 * @brief Unity unit tests for safe_string module.
 */

#include "safe_string.h"
#include "unity.h"

/** @brief Setup hook before each test. */
void setUp(void)
{
}

/** @brief Teardown hook after each test. */
void tearDown(void)
{
}

/** @brief Verify safe_concat appends normally when buffer has sufficient space. */
void test_safe_concat_normal(void)
{
    char buf[32] = "[SYS_LOG] ";
    safe_concat(buf, sizeof(buf), "OK");
    TEST_ASSERT_EQUAL_STRING("[SYS_LOG] OK", buf);
}

/** @brief Verify safe_concat truncates cleanly without buffer overflow. */
void test_safe_concat_truncation(void)
{
    char buf[8] = "[SYS_";
    safe_concat(buf, sizeof(buf), "LOG] Voltage low.");
    TEST_ASSERT_EQUAL_STRING("[SYS_LO", buf);
}

/** @brief Verify safe_concat handles NULL pointers without crashing. */
void test_safe_concat_null_input(void)
{
    char buf[16] = "Init";
    safe_concat(NULL, sizeof(buf), "Test");
    safe_concat(buf, sizeof(buf), NULL);
    TEST_ASSERT_EQUAL_STRING("Init", buf);
}

/** @brief Verify format_sensor_report formats normal sensor reading. */
void test_format_sensor_report_normal(void)
{
    char buf[64];
    format_sensor_report(buf, sizeof(buf), "PRESSURE", 1024, "hPa");
    TEST_ASSERT_EQUAL_STRING("[PRESSURE] VAL:1024 hPa", buf);
}

/** @brief Verify format_sensor_report truncates safely on small buffer. */
void test_format_sensor_report_truncation(void)
{
    char buf[8];
    format_sensor_report(buf, sizeof(buf), "PRESSURE", 1024, "hPa");
    TEST_ASSERT_EQUAL_STRING("[PRESSU", buf);
}

/** @brief Verify get_log_prefix_GOOD writes expected prefix into caller buffer. */
void test_get_log_prefix_good(void)
{
    char buf[32];
    get_log_prefix_GOOD(buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("[SYS_LOG] ", buf);
}

/**
 * @brief Unit test runner entry point.
 *
 * @return 0 if all tests pass, non-zero otherwise.
 */
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_safe_concat_normal);
    RUN_TEST(test_safe_concat_truncation);
    RUN_TEST(test_safe_concat_null_input);
    RUN_TEST(test_format_sensor_report_normal);
    RUN_TEST(test_format_sensor_report_truncation);
    RUN_TEST(test_get_log_prefix_good);
    return UNITY_END();
}

/**
 * @file test_command_parser.c
 * @brief Unity unit tests for command_parser module.
 */

#include "command_parser.h"
#include "unity.h"

#define TEST_RESP_SIZE 64U
#define TEST_DEV_SIZE  16U

/** @brief Setup hook before each test. */
void setUp(void)
{
}

/** @brief Teardown hook after each test. */
void tearDown(void)
{
}

/** @brief Verify parsing LED:ON produces expected response. */
void test_parse_led_on(void)
{
    char resp[TEST_RESP_SIZE];
    TEST_ASSERT_EQUAL_INT8(0, parse_command("LED:ON", resp, sizeof(resp)));
    TEST_ASSERT_EQUAL_STRING("[OK] LED set to ON", resp);
}

/** @brief Verify parsing MOTOR:START:500 extracts RPM correctly. */
void test_parse_motor_start_with_rpm(void)
{
    char resp[TEST_RESP_SIZE];
    TEST_ASSERT_EQUAL_INT8(0, parse_command("MOTOR:START:500", resp, sizeof(resp)));
    TEST_ASSERT_EQUAL_STRING("[OK] MOTOR started at 500 RPM", resp);
}

/** @brief Verify parsing TEMP:READ produces expected response. */
void test_parse_temp_read(void)
{
    char resp[TEST_RESP_SIZE];
    TEST_ASSERT_EQUAL_INT8(0, parse_command("TEMP:READ", resp, sizeof(resp)));
    TEST_ASSERT_EQUAL_STRING("[OK] TEMP read requested", resp);
}

/** @brief Verify extracting device name from a valid command string. */
void test_extract_device_name_valid(void)
{
    char dev[TEST_DEV_SIZE];
    TEST_ASSERT_EQUAL_INT8(0, extract_device_name("MOTOR:START:500", dev, sizeof(dev)));
    TEST_ASSERT_EQUAL_STRING("MOTOR", dev);
}

/** @brief Verify extract_device_name fails when no delimiter is present. */
void test_extract_device_name_no_delimiter(void)
{
    char dev[TEST_DEV_SIZE];
    TEST_ASSERT_EQUAL_INT8(-1, extract_device_name("INVALID_CMD", dev, sizeof(dev)));
}

/** @brief Verify parse_command returns -1 on NULL input. */
void test_parse_null_input(void)
{
    char resp[TEST_RESP_SIZE];
    TEST_ASSERT_EQUAL_INT8(-1, parse_command(NULL, resp, sizeof(resp)));
    TEST_ASSERT_EQUAL_INT8(-1, parse_command("LED:ON", NULL, sizeof(resp)));
}

/**
 * @brief Unit test runner entry point.
 *
 * @return 0 if all tests pass, non-zero otherwise.
 */
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_parse_led_on);
    RUN_TEST(test_parse_motor_start_with_rpm);
    RUN_TEST(test_parse_temp_read);
    RUN_TEST(test_extract_device_name_valid);
    RUN_TEST(test_extract_device_name_no_delimiter);
    RUN_TEST(test_parse_null_input);
    return UNITY_END();
}

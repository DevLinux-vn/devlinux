/**
 * @file test_memory_ops.c
 * @brief Unity unit tests for memory_ops module.
 */

#include <string.h>

#include "memory_ops.h"
#include "unity.h"

/** @brief Setup hook before each test. */
void setUp(void)
{
}

/** @brief Teardown hook after each test. */
void tearDown(void)
{
}

/** @brief Verify zero_init_sensor_data clears all struct fields to zero. */
void test_struct_zero_init(void)
{
    sensor_data_t data = {99, 25.5F};
    zero_init_sensor_data(&data);
    TEST_ASSERT_EQUAL_INT32(0, data.id);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, data.temp);
}

/** @brief Verify memcpy preserves embedded 0x00 bytes in binary payloads. */
void test_memcpy_handles_null_bytes(void)
{
    const uint8_t payload[8] = {0x01U, 0x00U, 0xFFU, 0x00U, 0x10U, 0x20U, 0x30U, 0x40U};
    uint8_t dst[8] = {0};
    copy_binary_with_memcpy(dst, payload, sizeof(payload));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload, dst, sizeof(payload));
}

/** @brief Verify strncpy truncates at the first 0x00 byte. */
void test_strncpy_fails_on_null_bytes(void)
{
    const uint8_t payload[8] = {0x01U, 0x00U, 0xFFU, 0x00U, 0x10U, 0x20U, 0x30U, 0x40U};
    uint8_t dst[8];
    copy_binary_with_strncpy(dst, payload, sizeof(payload));
    TEST_ASSERT_EQUAL_UINT8(0x01U, dst[0]);
    TEST_ASSERT_EQUAL_UINT8(0x00U, dst[2]);
}

/** @brief Verify memcmp detects differences after an initial 0x00 byte. */
void test_memcmp_detects_difference(void)
{
    const uint8_t id1[] = {0U, 1U, 0U, 5U};
    const uint8_t id2[] = {0U, 1U, 0U, 9U};
    TEST_ASSERT_NOT_EQUAL(0, compare_binary_with_memcmp(id1, id2, sizeof(id1)));
}

/** @brief Verify strcmp fails to detect differences past an initial 0x00 byte. */
void test_strcmp_fails_to_detect_difference(void)
{
    const uint8_t id1[] = {0U, 1U, 0U, 5U};
    const uint8_t id2[] = {0U, 1U, 0U, 9U};
    TEST_ASSERT_EQUAL_INT32(0, compare_binary_with_strcmp(id1, id2));
}

/** @brief Verify memmove shifts overlapping regions safely. */
void test_memmove_handles_overlap(void)
{
    char buf[16] = "123456789";
    TEST_ASSERT_EQUAL_INT8(0, shift_substring_right(buf, sizeof(buf), 3U, 2U));
    TEST_ASSERT_EQUAL_STRING("12345456789", buf);
}

/**
 * @brief Unit test runner entry point.
 *
 * @return 0 if all tests pass, non-zero otherwise.
 */
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_struct_zero_init);
    RUN_TEST(test_memcpy_handles_null_bytes);
    RUN_TEST(test_strncpy_fails_on_null_bytes);
    RUN_TEST(test_memcmp_detects_difference);
    RUN_TEST(test_strcmp_fails_to_detect_difference);
    RUN_TEST(test_memmove_handles_overlap);
    return UNITY_END();
}

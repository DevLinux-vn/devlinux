/**
 * @file test_string_memory.c
 * @brief Unity unit tests for string_memory module.
 */

#include <stdlib.h>
#include <string.h>

#include "string_memory.h"
#include "unity.h"

/** @brief Setup hook before each test. */
void setUp(void)
{
}

/** @brief Teardown hook after each test. */
void tearDown(void)
{
}

/** @brief Verify heap_string_copy duplicates a valid string into Heap memory. */
void test_heap_string_copy_valid(void)
{
    char *p_copy = heap_string_copy("firmware");
    TEST_ASSERT_NOT_NULL(p_copy);
    TEST_ASSERT_EQUAL_STRING("firmware", p_copy);
    TEST_ASSERT_EQUAL_STRING("Heap", get_memory_region((const void *)p_copy));
    free(p_copy);
}

/** @brief Verify heap_string_copy returns NULL when given NULL input. */
void test_heap_string_copy_null_input(void)
{
    TEST_ASSERT_NULL(heap_string_copy(NULL));
}

/** @brief Verify sizeof includes null terminator whereas strlen excludes it. */
void test_stack_array_sizeof_vs_strlen(void)
{
    char stack_str[] = "firmware";
    TEST_ASSERT_EQUAL_UINT(9U, (unsigned int)sizeof(stack_str));
    TEST_ASSERT_EQUAL_UINT(8U, (unsigned int)strlen(stack_str));
    TEST_ASSERT_EQUAL_STRING("Stack", get_memory_region((const void *)stack_str));
}

/** @brief Verify a string literal resides in Read-Only Data. */
void test_string_literal_is_readonly_region(void)
{
    const char *p_literal = "firmware";
    TEST_ASSERT_EQUAL_STRING("Read-Only Data", get_memory_region((const void *)p_literal));
}

/**
 * @brief Unit test runner entry point.
 *
 * @return 0 if all tests pass, non-zero otherwise.
 */
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_heap_string_copy_valid);
    RUN_TEST(test_heap_string_copy_null_input);
    RUN_TEST(test_stack_array_sizeof_vs_strlen);
    RUN_TEST(test_string_literal_is_readonly_region);
    return UNITY_END();
}

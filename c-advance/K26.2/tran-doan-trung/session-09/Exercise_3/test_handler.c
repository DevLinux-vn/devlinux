/**
 * @file test_handler.c
 * @brief Unit tests for Command Handler using Unity and FFF (Fake Function Framework).
 */

#include "unity.h"
#include "fff.h"
#include "fake_uart.h"

/* Prototype for System Under Test (command_handler.c) */
bool cmd_process_echo(void);

DEFINE_FFF_GLOBALS

DEFINE_FAKE_VALUE_FUNC(uint32_t, uart_hal_receive, uint8_t *, uint32_t)
DEFINE_FAKE_VALUE_FUNC(bool, uart_hal_transmit, const uint8_t *, uint32_t)

/**
 * @brief Unity setup hook resetting all FFF fakes before each test.
 */
void setUp(void)
{
    RESET_FAKE(uart_hal_receive);
    RESET_FAKE(uart_hal_transmit);
    FFF_RESET_HISTORY();
}

/**
 * @brief Unity teardown hook executed after each test.
 */
void tearDown(void)
{
}

/**
 * @brief Verify echo transmits once when UART receive returns 5 bytes.
 */
void test_echo_success(void)
{
    uart_hal_receive_fake.return_val = 5U;
    uart_hal_transmit_fake.return_val = true;

    bool result = cmd_process_echo();

    TEST_ASSERT_TRUE(result);
    TEST_ASSERT_EQUAL_UINT32(1U, uart_hal_transmit_fake.call_count);
    TEST_ASSERT_EQUAL_UINT32(5U, uart_hal_transmit_fake.arg1_val);
}

/**
 * @brief Verify echo does NOT transmit when UART receive returns 0 bytes.
 */
void test_echo_no_data(void)
{
    uart_hal_receive_fake.return_val = 0U;

    bool result = cmd_process_echo();

    TEST_ASSERT_FALSE(result);
    TEST_ASSERT_EQUAL_UINT32(0U, uart_hal_transmit_fake.call_count);
}

/**
 * @brief Test runner entry point executing all Unity + FFF tests.
 * @return 0 if all tests pass, non-zero otherwise.
 */
int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_echo_success);
    RUN_TEST(test_echo_no_data);

    return UNITY_END();
}

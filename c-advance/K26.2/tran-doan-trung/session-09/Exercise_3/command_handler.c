/**
 * @file command_handler.c
 * @brief Implementation of High-Level UART Command Handler (SUT).
 */

#include "uart_hal.h"

/** @brief Maximum echo frame buffer size in bytes. */
#define CMD_ECHO_BUF_SIZE 64U

/**
 * @brief Process one echo cycle over UART.
 * @details Reads up to CMD_ECHO_BUF_SIZE bytes from UART HAL. If bytes_read > 0,
 *          transmits the received data back; otherwise skips transmission.
 * @return true if data was received and transmitted successfully, false otherwise.
 */
bool cmd_process_echo(void);

bool cmd_process_echo(void)
{
    uint8_t buffer[CMD_ECHO_BUF_SIZE] = { 0 };
    uint32_t bytes_read = uart_hal_receive(buffer, (uint32_t)sizeof(buffer));

    if (bytes_read > 0U) {
        return uart_hal_transmit(buffer, bytes_read);
    }

    return false;
}

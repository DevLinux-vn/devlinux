/**
 * @file uart_hal.h
 * @brief UART Hardware Abstraction Layer (HAL) Interface.
 */

#ifndef UART_HAL_H
#define UART_HAL_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Receive bytes from the UART hardware peripheral.
 * @param[out] p_buf   Destination buffer for received bytes. Must not be NULL.
 * @param[in]  max_len Maximum number of bytes to read into p_buf.
 * @return Actual number of bytes received (0 if no data available).
 */
uint32_t uart_hal_receive(uint8_t *p_buf, uint32_t max_len);

/**
 * @brief Transmit bytes over the UART hardware peripheral.
 * @param[in] p_buf Source buffer containing bytes to send. Must not be NULL.
 * @param[in] len   Number of bytes to transmit.
 * @return true if transmission succeeded, false otherwise.
 */
bool uart_hal_transmit(const uint8_t *p_buf, uint32_t len);

#endif /* UART_HAL_H */

/**
 * @file fake_uart.h
 * @brief FFF Fake Declarations for UART Hardware Abstraction Layer.
 */

#ifndef FAKE_UART_H
#define FAKE_UART_H

#include "fff.h"
#include "uart_hal.h"

DECLARE_FAKE_VALUE_FUNC(uint32_t, uart_hal_receive, uint8_t *, uint32_t)
DECLARE_FAKE_VALUE_FUNC(bool, uart_hal_transmit, const uint8_t *, uint32_t)

#endif /* FAKE_UART_H */

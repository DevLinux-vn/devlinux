/**
 * @file crc_calc.h
 * @brief CRC-8 Calculation Library Interface.
 */

#ifndef CRC_CALC_H
#define CRC_CALC_H

#include <stdint.h>

/**
 * @brief Calculate simplified 8-bit CRC checksum over a byte buffer.
 * @param[in] p_data Pointer to input data buffer. Must not be NULL.
 * @param[in] length Number of bytes in the input buffer.
 * @return Computed 8-bit CRC value, or 0 if p_data is NULL.
 */
uint8_t crc8_calc(const uint8_t *p_data, uint32_t length);

#endif /* CRC_CALC_H */

/**
 * @file crc_calc.c
 * @brief Implementation of CRC-8 Calculation Library.
 */

#include "crc_calc.h"
#include <stddef.h>

uint8_t crc8_calc(const uint8_t *p_data, uint32_t length)
{
    if (NULL == p_data) {
        return 0U;
    }

    uint8_t crc = 0U;
    for (uint32_t i = 0U; i < length; ++i) {
        crc ^= p_data[i]; /* Simplified CRC */
    }

    return crc;
}

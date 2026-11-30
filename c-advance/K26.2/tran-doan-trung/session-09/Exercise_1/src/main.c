/**
 * @file main.c
 * @brief Main application linking CRC and Ring Buffer static libraries.
 */

#include <stdio.h>
#include "crc_calc.h"
#include "ring_buffer.h"

/**
 * @brief Main entry point testing CRC calculation and Ring Buffer operations.
 * @return 0 on success.
 */
int main(void)
{
    const uint8_t data[] = { 0x01U, 0x02U, 0x03U };
    printf("=== CRC-8 of {0x01, 0x02, 0x03} = 0x%02X ===\n", crc8_calc(data, 3U));

    int val = 0;
    if (ring_buf_push(3) && ring_buf_pop(&val)) {
        printf("=== Ring Buffer: Push 3, Pop %d — OK ===\n", val);
    }

    return 0;
}

/**
 * @file main.c
 * @brief L10 Lab 4: Binary Data vs. Strings (mem* vs str*) demonstration.
 */

#include <stdio.h>

#include "memory_ops.h"

#define PAYLOAD_LEN  8U
#define SHIFT_BUF_SZ 16U

/**
 * @brief Print a byte array as space-separated two-digit hex values.
 *
 * @param[in] p_data Byte array to print.
 * @param[in] len    Number of bytes to print.
 */
static void print_hex_bytes(const uint8_t *p_data, size_t len)
{
    for (size_t i = 0U; i < len; i++) {
        printf("%02X%s", p_data[i], (i + 1U < len) ? " " : "");
    }
}

/**
 * @brief Entry point demonstrating memset, memcpy vs strncpy, memcmp vs strcmp, and memmove.
 *
 * @return 0 on success.
 */
int main(void)
{
    printf("========== L10 Lab 4: Memory vs String Operations ==========\n\n");

    /* 1. memset */
    sensor_data_t sensor = {42, 36.5F};
    zero_init_sensor_data(&sensor);
    printf("--- memset ---\n");
    printf("Struct initialized to zeros (id=%d, temp=%.1f).\n\n",
           (int)sensor.id, (double)sensor.temp);

    /* 2. memcpy vs strncpy */
    const uint8_t payload[PAYLOAD_LEN] = {0x01U, 0x00U, 0xFFU, 0x00U, 0x10U, 0x20U, 0x30U, 0x40U};
    uint8_t dst_strncpy[PAYLOAD_LEN];
    uint8_t dst_memcpy[PAYLOAD_LEN];
    copy_binary_with_strncpy(dst_strncpy, payload, PAYLOAD_LEN);
    copy_binary_with_memcpy(dst_memcpy, payload, PAYLOAD_LEN);

    printf("--- memcpy vs strcpy ---\n");
    printf("Payload: ");
    print_hex_bytes(payload, PAYLOAD_LEN);
    printf("\nstrncpy result: ");
    print_hex_bytes(dst_strncpy, PAYLOAD_LEN);
    printf(" (TRUNCATED at 0x00!)\nmemcpy result : ");
    print_hex_bytes(dst_memcpy, PAYLOAD_LEN);
    printf(" (SUCCESS!)\n\n");

    /* 3. memcmp vs strcmp */
    const uint8_t id1[] = {0U, 1U, 0U, 5U};
    const uint8_t id2[] = {0U, 1U, 0U, 9U};
    int32_t cmp_str = compare_binary_with_strcmp(id1, id2);
    int32_t cmp_mem = compare_binary_with_memcmp(id1, id2, sizeof(id1));

    printf("--- memcmp vs strcmp ---\n");
    printf("strcmp(\"0105\", \"0109\") -> %d (INCORRECT: strings match due to early 0x00)\n",
           (int)cmp_str);
    printf("memcmp(\"0105\", \"0109\") -> %d (CORRECT: arrays differ)\n\n",
           (int)cmp_mem);

    /* 4. memmove */
    char buf[SHIFT_BUF_SZ] = "123456789";
    printf("--- memmove ---\n");
    printf("Before shift: %s\n", buf);
    (void)shift_substring_right(buf, sizeof(buf), 3U, 2U);
    printf("After shift : %s\n", buf);

    return 0;
}

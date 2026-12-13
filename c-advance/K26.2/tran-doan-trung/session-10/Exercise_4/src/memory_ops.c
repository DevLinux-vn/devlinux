/**
 * @file memory_ops.c
 * @brief Implementation of memory vs string operations on binary and overlapping buffers.
 */

#include "memory_ops.h"

#include <string.h>

void zero_init_sensor_data(sensor_data_t *p_data)
{
    if (p_data == NULL) {
        return;
    }

    /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
    (void)memset(p_data, 0, sizeof(*p_data));
}

void copy_binary_with_memcpy(uint8_t *p_dst, const uint8_t *p_src, size_t len)
{
    if ((p_dst == NULL) || (p_src == NULL) || (len == 0U)) {
        return;
    }

    /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
    (void)memcpy(p_dst, p_src, len);
}

void copy_binary_with_strncpy(uint8_t *p_dst, const uint8_t *p_src, size_t len)
{
    if ((p_dst == NULL) || (p_src == NULL) || (len == 0U)) {
        return;
    }

    /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
    (void)strncpy((char *)p_dst, (const char *)p_src, len);
}

int32_t compare_binary_with_memcmp(const uint8_t *p_a, const uint8_t *p_b, size_t len)
{
    if ((p_a == NULL) || (p_b == NULL)) {
        return 0;
    }

    return (int32_t)memcmp(p_a, p_b, len);
}

int32_t compare_binary_with_strcmp(const uint8_t *p_a, const uint8_t *p_b)
{
    if ((p_a == NULL) || (p_b == NULL)) {
        return 0;
    }

    return (int32_t)strcmp((const char *)p_a, (const char *)p_b);
}

int8_t shift_substring_right(char *p_buf, size_t buf_size, size_t start_idx, size_t shift)
{
    if ((p_buf == NULL) || (buf_size == 0U)) {
        return -1;
    }

    size_t str_len = strlen(p_buf);
    if ((start_idx > str_len) || ((str_len + shift + 1U) > buf_size)) {
        return -1;
    }

    size_t move_len = (str_len - start_idx) + 1U;
    /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
    (void)memmove(p_buf + start_idx + shift, p_buf + start_idx, move_len);

    return 0;
}

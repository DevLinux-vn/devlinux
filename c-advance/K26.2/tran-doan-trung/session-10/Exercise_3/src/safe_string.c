/**
 * @file safe_string.c
 * @brief Implementation of bounded string concatenation, formatting, and safe buffer passing.
 */

#include "safe_string.h"

#include <stdio.h>

void safe_concat(char *p_dst, size_t dst_size, const char *p_src)
{
    if ((p_dst == NULL) || (p_src == NULL) || (dst_size == 0U)) {
        return;
    }

    size_t dst_len = 0U;
    while ((dst_len < dst_size) && (p_dst[dst_len] != '\0')) {
        dst_len++;
    }

    if (dst_len >= dst_size) {
        return;
    }

    /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
    (void)snprintf(p_dst + dst_len, dst_size - dst_len, "%s", p_src);
}

void format_sensor_report(char *p_buf, size_t buf_size,
                          const char *p_sensor_name, int32_t value,
                          const char *p_unit)
{
    if ((p_buf == NULL) || (p_sensor_name == NULL) || (p_unit == NULL) || (buf_size == 0U)) {
        return;
    }

    /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
    (void)snprintf(p_buf, buf_size, "[%s] VAL:%d %s", p_sensor_name, value, p_unit);
}

void get_log_prefix_GOOD(char *p_buf, size_t buf_size)
{
    if ((p_buf == NULL) || (buf_size == 0U)) {
        return;
    }

    /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
    (void)snprintf(p_buf, buf_size, "[SYS_LOG] ");
}

/**
 * @file safe_string.h
 * @brief Safe bounded string manipulation and caller-provides-buffer APIs.
 */

#ifndef SAFE_STRING_H
#define SAFE_STRING_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Safely concatenate p_src onto p_dst without overflowing dst_size.
 *
 * @param[in,out] p_dst    Destination buffer containing a null-terminated string.
 * @param[in]     dst_size Total size of destination buffer in bytes.
 * @param[in]     p_src    Source null-terminated string to append.
 */
void safe_concat(char *p_dst, size_t dst_size, const char *p_src);

/**
 * @brief Format a sensor report into p_buf using bounded snprintf.
 *
 * @param[out] p_buf         Destination buffer for the formatted report.
 * @param[in]  buf_size      Total size of destination buffer in bytes.
 * @param[in]  p_sensor_name Name of the sensor.
 * @param[in]  value         Integer sensor reading.
 * @param[in]  p_unit        Measurement unit string.
 */
void format_sensor_report(char *p_buf, size_t buf_size,
                          const char *p_sensor_name, int32_t value,
                          const char *p_unit);

/**
 * @brief Write the standard log prefix into a caller-provided buffer.
 *
 * @param[out] p_buf    Destination buffer.
 * @param[in]  buf_size Total size of destination buffer in bytes.
 */
void get_log_prefix_GOOD(char *p_buf, size_t buf_size);

#endif /* SAFE_STRING_H */

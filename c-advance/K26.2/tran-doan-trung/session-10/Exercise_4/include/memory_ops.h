/**
 * @file memory_ops.h
 * @brief Memory vs string operations for binary data and overlapping buffers.
 */

#ifndef MEMORY_OPS_H
#define MEMORY_OPS_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Simulated sensor data record.
 */
typedef struct {
    int32_t id;   /**< Sensor identifier. */
    float   temp; /**< Temperature reading in Celsius. */
} sensor_data_t;

/**
 * @brief Zero-initialize a sensor_data_t structure using memset.
 *
 * @param[out] p_data Pointer to sensor_data_t struct to clear.
 */
void zero_init_sensor_data(sensor_data_t *p_data);

/**
 * @brief Copy raw binary bytes using memcpy.
 *
 * @param[out] p_dst Destination buffer.
 * @param[in]  p_src Source byte buffer.
 * @param[in]  len   Number of bytes to copy.
 */
void copy_binary_with_memcpy(uint8_t *p_dst, const uint8_t *p_src, size_t len);

/**
 * @brief Attempt to copy raw binary bytes using strncpy (demonstrates 0x00 truncation).
 *
 * @param[out] p_dst Destination buffer.
 * @param[in]  p_src Source byte buffer.
 * @param[in]  len   Maximum number of bytes to copy.
 */
void copy_binary_with_strncpy(uint8_t *p_dst, const uint8_t *p_src, size_t len);

/**
 * @brief Compare two binary buffers using memcmp.
 *
 * @param[in] p_a First buffer.
 * @param[in] p_b Second buffer.
 * @param[in] len Number of bytes to compare.
 * @return Negative, zero, or positive integer as memcmp.
 */
int32_t compare_binary_with_memcmp(const uint8_t *p_a, const uint8_t *p_b, size_t len);

/**
 * @brief Compare two buffers as C-strings using strcmp (demonstrates early stop at 0x00).
 *
 * @param[in] p_a First buffer.
 * @param[in] p_b Second buffer.
 * @return Negative, zero, or positive integer as strcmp.
 */
int32_t compare_binary_with_strcmp(const uint8_t *p_a, const uint8_t *p_b);

/**
 * @brief Safely shift a null-terminated substring to the right using memmove.
 *
 * @param[in,out] p_buf     Character buffer containing the string.
 * @param[in]     buf_size  Total size of p_buf in bytes.
 * @param[in]     start_idx Starting index of the substring to shift.
 * @param[in]     shift     Number of positions to shift right.
 * @return 0 on success, -1 if bounds are exceeded or arguments are invalid.
 */
int8_t shift_substring_right(char *p_buf, size_t buf_size, size_t start_idx, size_t shift);

#endif /* MEMORY_OPS_H */

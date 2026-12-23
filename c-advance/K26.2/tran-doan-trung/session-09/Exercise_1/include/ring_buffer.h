/**
 * @file ring_buffer.h
 * @brief Ring Buffer Library Interface.
 */

#ifndef RING_BUFFER_H
#define RING_BUFFER_H

#include <stdbool.h>

/**
 * @brief Push an integer value into the ring buffer.
 * @param[in] val Value to push into the buffer.
 * @return true if push succeeded, false otherwise.
 */
bool ring_buf_push(int val);

/**
 * @brief Pop an integer value from the ring buffer.
 * @param[out] p_val Pointer to store the popped value. Must not be NULL.
 * @return true if pop succeeded, false if p_val is NULL or buffer is empty.
 */
bool ring_buf_pop(int *p_val);

#endif /* RING_BUFFER_H */

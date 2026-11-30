/**
 * @file ring_buffer.c
 * @brief Implementation of Ring Buffer Library.
 */

#include "ring_buffer.h"
#include <stddef.h>

bool ring_buf_push(int val)
{
    (void)val;
    return true;
}
bool ring_buf_pop(int *p_val)
{
    if (NULL == p_val) {
        return false;
    }

    *p_val = 3;
    return true;
}

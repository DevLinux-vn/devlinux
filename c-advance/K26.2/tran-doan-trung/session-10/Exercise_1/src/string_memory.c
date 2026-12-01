/**
 * @file string_memory.c
 * @brief Implementation of string memory inspection and heap copy helpers.
 */

#include "string_memory.h"

#include <stdlib.h>
#include <string.h>

const char* get_memory_region(const void *p_addr)
{
    if (p_addr == NULL) {
        return "Unknown";
    }

    uint8_t stack_marker = 0U;
    static const char s_ro_marker = 'x';

    uintptr_t addr = (uintptr_t)p_addr;
    uintptr_t stack_addr = (uintptr_t)&stack_marker;
    uintptr_t ro_addr = (uintptr_t)&s_ro_marker;

    uintptr_t stack_diff = (addr > stack_addr) ? (addr - stack_addr) : (stack_addr - addr);
    if (stack_diff < 0x10000000U) {
        return "Stack";
    }

    uintptr_t ro_diff = (addr > ro_addr) ? (addr - ro_addr) : (ro_addr - addr);
    if (ro_diff < 0x100000U) {
        return "Read-Only Data";
    }

    return "Heap";
}

char* heap_string_copy(const char *p_src)
{
    if (p_src == NULL) {
        return NULL;
    }

    size_t len = strlen(p_src);
    char *p_dst = (char *)malloc(len + 1U);
    if (p_dst == NULL) {
        return NULL;
    }

    for (size_t i = 0U; i <= len; i++) {
        p_dst[i] = p_src[i];
    }
    return p_dst;
}

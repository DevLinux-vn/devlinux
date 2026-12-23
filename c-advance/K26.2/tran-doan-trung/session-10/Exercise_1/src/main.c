/**
 * @file main.c
 * @brief L10 Lab 1: String Memory Inspector demonstration.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "string_memory.h"

/**
 * @brief Entry point demonstrating string memory regions, modifiability, and null-terminator pitfall.
 *
 * @return 0 on success, non-zero on allocation failure.
 */
int main(void)
{
    const char *p_literal_str = "firmware";
    char stack_str[] = "firmware";
    char *p_heap_str = heap_string_copy("firmware");
    if (p_heap_str == NULL) {
        return 1;
    }

    printf("========== L10 Lab 1: String Memory Inspector ==========\n\n");

    printf("--- Memory Locations ---\n");
    printf("Literal String Address (%s): %p\n",
           get_memory_region((const void *)p_literal_str), (const void *)p_literal_str);
    printf("Stack String Address   (%s)  : %p\n",
           get_memory_region((const void *)stack_str), (const void *)stack_str);
    printf("Heap String Address    (%s)   : %p\n\n",
           get_memory_region((const void *)p_heap_str), (const void *)p_heap_str);

    /* Modify first character of stack and heap strings */
    stack_str[0] = 'F';
    p_heap_str[0] = 'F';
    /* p_literal_str[0] = 'F'; // Undefined Behavior: modifying string literal in .rodata */

    printf("--- String Modification ---\n");
    printf("Modified Stack String: %s\n", stack_str);
    printf("Modified Heap String : %s\n\n", p_heap_str);

    printf("--- sizeof() vs strlen() ---\n");
    printf("sizeof(stack_str) : %zu bytes (includes '\\0')\n", sizeof(stack_str));
    printf("strlen(stack_str) : %zu chars (excludes '\\0')\n\n", strlen(stack_str));

    /* Missing null terminator demonstration (intentional UB for educational demo) */
    /* cppcheck-suppress constVariable */
    char bad_str[5] = {'h', 'e', 'l', 'l', 'o'};
    printf("--- Missing Null Terminator ---\n");
    /* cppcheck-suppress invalidFunctionArgStr */
    printf("strlen(bad_str) returned: %zu (Garbage value if > 5!)\n\n", strlen(bad_str));

    free(p_heap_str);
    p_heap_str = NULL;
    printf("Heap memory freed successfully.\n");

    return 0;
}

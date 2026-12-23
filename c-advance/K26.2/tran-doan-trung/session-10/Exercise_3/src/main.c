/**
 * @file main.c
 * @brief L10 Lab 3: Safe String Operations demonstration.
 */

#include <stdio.h>

#include "safe_string.h"

#define NORMAL_BUF_SIZE 64U
#define TINY_BUF_SIZE   8U

/*
 * BAD example (commented out to satisfy -Werror=return-local-addr and CERT-C DCL30-C):
 *
 * static char* get_log_prefix_BAD(void)
 * {
 *     char local_prefix[] = "[SYS_LOG] ";
 *     return local_prefix; // Returning address of stack array creates a dangling pointer!
 * }
 */

/**
 * @brief Entry point demonstrating safe concatenation, truncation, and buffer passing.
 *
 * @return 0 on success.
 */
int main(void)
{
    printf("========== L10 Lab 3: Safe String Operations ==========\n\n");

    printf("--- Safe Concatenation ---\n");
    char normal_log[NORMAL_BUF_SIZE] = "[SYS_LOG] ";
    char tiny_log[TINY_BUF_SIZE] = "[SYS_";
    safe_concat(normal_log, sizeof(normal_log), "Voltage low.");
    safe_concat(tiny_log, sizeof(tiny_log), "LOG] Voltage low.");
    printf("Normal Buffer Log: %s\n", normal_log);
    printf("Tiny Buffer Log  : %s\n\n", tiny_log);

    printf("--- Sensor Formatting ---\n");
    char sensor_buf[NORMAL_BUF_SIZE];
    char tiny_sensor_buf[TINY_BUF_SIZE];
    format_sensor_report(sensor_buf, sizeof(sensor_buf), "PRESSURE", 1024, "hPa");
    format_sensor_report(tiny_sensor_buf, sizeof(tiny_sensor_buf), "PRESSURE", 1024, "hPa");
    printf("Sensor Data: %s\n", sensor_buf);
    printf("Truncated Sensor Data: %s\n\n", tiny_sensor_buf);

    printf("--- Buffer Passing Pattern ---\n");
    /* char *p_bad = get_log_prefix_BAD(); // Undefined Behavior: stack frame destroyed on return */
    char prefix_buf[NORMAL_BUF_SIZE];
    get_log_prefix_GOOD(prefix_buf, sizeof(prefix_buf));
    printf("Safe prefix generated: %s\n", prefix_buf);

    return 0;
}

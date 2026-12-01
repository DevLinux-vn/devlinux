/**
 * @file main.c
 * @brief L10 Lab 2: Mini Command Parser demonstration.
 */

#include <stdio.h>

#include "command_parser.h"

#define RESPONSE_BUF_SIZE 64U

/**
 * @brief Entry point parsing a list of simulated embedded commands.
 *
 * @return 0 on success.
 */
int main(void)
{
    const char *commands[] = {
        "LED:ON",
        "MOTOR:START:500",
        "TEMP:READ",
        "LED:OFF",
        "MOTOR:STOP"
    };
    const size_t cmd_count = sizeof(commands) / sizeof(commands[0]);
    char response[RESPONSE_BUF_SIZE];

    printf("========== L10 Lab 2: String Toolkit & Parsing ==========\n\n");
    printf("--- Command Parser ---\n");

    for (size_t i = 0U; i < cmd_count; i++) {
        if (parse_command(commands[i], response, sizeof(response)) == 0) {
            printf("Raw: %-16s -> Formatted Response: %s\n", commands[i], response);
        } else {
            printf("Raw: %-16s -> [ERR] Invalid command\n", commands[i]);
        }
    }

    return 0;
}

/**
 * @file command_parser.c
 * @brief Implementation of safe command string parsing without strtok.
 */

#include "command_parser.h"

#include <stdio.h>
#include <string.h>

#define DEVICE_BUF_SIZE 16U

/* cppcheck-suppress staticFunction */
int8_t extract_device_name(const char *p_cmd, char *p_device, size_t device_size)
{
    if ((p_cmd == NULL) || (p_device == NULL) || (device_size == 0U)) {
        return -1;
    }

    const char *p_delim = strchr(p_cmd, ':');
    if (p_delim == NULL) {
        return -1;
    }

    size_t len = (size_t)(p_delim - p_cmd);
    if (len == 0U) {
        return -1;
    }

    size_t copy_len = (len >= device_size) ? (device_size - 1U) : len;
    for (size_t i = 0U; i < copy_len; i++) {
        p_device[i] = p_cmd[i];
    }
    p_device[copy_len] = '\0';

    return 0;
}

int8_t parse_command(const char *p_cmd, char *p_response, size_t resp_size)
{
    if ((p_cmd == NULL) || (p_response == NULL) || (resp_size == 0U)) {
        return -1;
    }

    char device[DEVICE_BUF_SIZE];
    if (extract_device_name(p_cmd, device, sizeof(device)) != 0) {
        return -1;
    }

    const char *p_delim = strchr(p_cmd, ':');
    if (p_delim == NULL) {
        return -1;
    }
    const char *p_arg = p_delim + 1;

    if (strcmp(device, "LED") == 0) {
        if ((strcmp(p_arg, "ON") == 0) || (strcmp(p_arg, "OFF") == 0)) {
            /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
            (void)snprintf(p_response, resp_size, "[OK] LED set to %s", p_arg);
            return 0;
        }
        return -1;
    }

    if (strcmp(device, "MOTOR") == 0) {
        if (strncmp(p_arg, "START:", 6U) == 0) {
            int32_t rpm = 0;
            /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling,cert-err34-c) */
            if (sscanf(p_arg + 6, "%d", &rpm) != 1) {
                return -1;
            }
            /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
            (void)snprintf(p_response, resp_size, "[OK] MOTOR started at %d RPM", rpm);
            return 0;
        }
        if (strcmp(p_arg, "STOP") == 0) {
            /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
            (void)snprintf(p_response, resp_size, "[OK] MOTOR stopped");
            return 0;
        }
        return -1;
    }

    if (strcmp(device, "TEMP") == 0) {
        if (strcmp(p_arg, "READ") == 0) {
            /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */
            (void)snprintf(p_response, resp_size, "[OK] TEMP read requested");
            return 0;
        }
        return -1;
    }

    return -1;
}

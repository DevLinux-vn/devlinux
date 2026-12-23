/**
 * @file command_parser.h
 * @brief Command parser interface for embedded protocol strings.
 */

#ifndef COMMAND_PARSER_H
#define COMMAND_PARSER_H

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Parses a command string and generates a formatted response.
 *
 * @param[in]  p_cmd      Raw command string (e.g., "LED:ON").
 * @param[out] p_response Buffer to hold the formatted response.
 * @param[in]  resp_size  Size of the response buffer in bytes.
 * @return 0 on success, -1 on parse failure or invalid arguments.
 */
int8_t parse_command(const char *p_cmd, char *p_response, size_t resp_size);

/**
 * @brief Extracts the device name before the first ':' delimiter.
 *
 * @param[in]  p_cmd       Raw command string.
 * @param[out] p_device    Buffer to hold the extracted device name.
 * @param[in]  device_size Size of the device buffer in bytes.
 * @return 0 on success, -1 if no delimiter is found or arguments are invalid.
 */
int8_t extract_device_name(const char *p_cmd, char *p_device, size_t device_size);

#endif /* COMMAND_PARSER_H */

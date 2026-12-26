#pragma once
/**
 * @file dsh_status_wire.h
 * @brief Pure parser for the DSH v1 status heartbeat.
 *
 * Kept free of ESP-IDF/FreeRTOS includes so the exact parser can be compiled
 * and tested by the host C compiler (`tests/test_dsh_status_wire.c`).
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     working;
    uint8_t  active;
    uint8_t  live;
    uint32_t seq;
} dsh_status_wire_t;

/**
 * Parse one NUL-terminated, single-line JSON datagram:
 * {"t":"dsh_status","v":1,"working":true,"active":1,"live":2,"seq":42}
 *
 * Unknown top-level keys are ignored. Wrong type/version, out-of-range
 * counters, wrong string/bool literal and malformed numbers are rejected.
 */
bool dsh_status_wire_parse(const char *json, dsh_status_wire_t *out);

#ifdef __cplusplus
}
#endif

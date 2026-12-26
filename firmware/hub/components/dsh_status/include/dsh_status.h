#pragma once
/**
 * @file dsh_status.h
 * @brief DSH work status receiver (LAN UDP -> HUB UI)
 *
 * The PC-side DSH plugin broadcasts a tiny heartbeat to 255.255.255.255 and
 * each local IPv4 subnet's directed broadcast address on port 19821. The HUB
 * also sends a broadcast discovery query when it has no fresh heartbeat, so
 * the plugin can reply unicast as soon as the HUB joins Wi-Fi.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DSH_STATUS_UDP_PORT        19821
#define DSH_STATUS_FRESH_MS        6000
#define DSH_STATUS_QUERY_GAP_MS    2000

typedef struct {
    bool     online;       /* a valid packet arrived within DSH_STATUS_FRESH_MS */
    bool     working;      /* valid while online: at least one Agent is running */
    uint8_t  active;       /* valid while online: running Agents */
    uint8_t  live;         /* valid while online: live Agents / sessions with an Agent */
    uint32_t seq;          /* plugin heartbeat sequence, for diagnostics */
    uint32_t updated_ms;   /* esp_timer timestamp of the last valid packet */
} dsh_status_snapshot_t;

/** Start the UDP receiver task. Call after netwifi_init() and before ui_start(). */
esp_err_t dsh_status_init(void);

/** Thread-safe snapshot copy for UI/telemetry callers. Zeroed when never seen. */
void dsh_status_get(dsh_status_snapshot_t *out);

#ifdef __cplusplus
}
#endif

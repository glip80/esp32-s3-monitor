/*
 * Snapshot of the Mac behind the panel.
 *
 * The board has no way to ask the Mac anything itself, so `macmon.py` on the
 * Mac publishes one JSON document and this module keeps the newest parse of it
 * plus a short history for the graphs. Everything is guarded by its own mutex:
 * the poller writes, the UI copies under the lock, and a slow or dead Mac can
 * never stall rendering.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAC_CORES_MAX 16
#define MAC_PROCS_MAX 8
#define MAC_NAME_LEN  21
#define MAC_HISTORY   60

typedef struct {
    int32_t pid;
    char name[MAC_NAME_LEN];
    float cpu;
    float mem_kb;
} mac_proc_t;

typedef struct {
    float total_kb, used_kb, app_kb, cached_kb, wired_kb, comp_kb, free_kb;
    float swap_used_kb, swap_total_kb;
    uint8_t pressure; /*!< macOS memory pressure, percent                  */
} mac_mem_t;

typedef struct {
    float total_kb, free_kb;
} mac_disk_t;

typedef struct {
    char iface[8];
    float rx_bps, tx_bps;
} mac_net_t;

typedef struct {
    bool valid;          /*!< last poll succeeded and parsed              */
    uint32_t stamp_ms;   /*!< esp_timer time of the last good publish     */
    uint32_t uptime_s;   /*!< Mac uptime                                  */
    char host[24];
    char os[20];

    float load[3];
    float cpu_pct;
    uint8_t core_count;
    uint8_t p_count;
    float core_pct[MAC_CORES_MAX];
    uint16_t core_mhz[MAC_CORES_MAX];

    float gpu_pct;
    uint16_t gpu_mhz;
    float gpu_temp_c;
    float cpu_temp_c;
    uint16_t fan_rpm;
    float pkg_w;

    mac_mem_t mem;
    mac_disk_t disk;
    mac_net_t net;

    mac_proc_t procs[MAC_PROCS_MAX];
    uint8_t proc_count;
    uint16_t proc_total;

    /* Ring buffers for the graphs, oldest first once full. */
    float cpu_hist[MAC_HISTORY];
    float rx_hist[MAC_HISTORY];
    float tx_hist[MAC_HISTORY];
    uint16_t hist_head;
    uint16_t hist_count;

    uint32_t poll_ok;
    uint32_t poll_fail;
} mac_snapshot_t;

/** @brief Create the mutex; call once before the poller or the UI. */
esp_err_t mac_stats_init(void);

void mac_stats_lock(void);
void mac_stats_unlock(void);

/** @brief Snapshot accessor; valid only between lock/unlock. */
const mac_snapshot_t *mac_stats_get(void);

/** @brief Publish a parsed sample: copies s in, appends history, marks valid. */
void mac_stats_publish(const mac_snapshot_t *s);

/** @brief Mark the source dead without losing the last values. */
void mac_stats_invalidate(void);

/** @brief Copy the oldest-first CPU history; returns the sample count. */
uint16_t mac_stats_cpu_history(float *out, uint16_t max);

/** @brief Millisecond timestamp of the last good publish, 0 if never. */
uint32_t mac_stats_stamp_ms(void);

#ifdef __cplusplus
}
#endif

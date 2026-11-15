/*
 * Live metric store.
 *
 * One sampler task reads cheap on-chip sources once a second and publishes them
 * into a snapshot guarded by a mutex. The UI copies the snapshot under the lock
 * and renders from the copy, so a slow or missing network source can never
 * block the display.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "board_config.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MONITOR_HOST_MAX 32

typedef enum {
    METRIC_SOC_TEMP = 0, /*!< SoC temperature, degrees Celsius   */
    METRIC_HEAP,         /*!< Free internal heap, KiB            */
    METRIC_PSRAM,        /*!< Free PSRAM, KiB                    */
    METRIC_RSSI,         /*!< Wi-Fi RSSI, dBm                    */
    METRIC_UPTIME,       /*!< Uptime, seconds                    */
    METRIC_REMOTE,       /*!< Value fetched from the HTTP source */
    METRIC_COUNT
} metric_id_t;

typedef struct {
    float now[METRIC_COUNT];
    bool valid[METRIC_COUNT];

    /* Ring buffer of the last MONITOR_HISTORY_LEN samples per metric. */
    float history[METRIC_COUNT][MONITOR_HISTORY_LEN];
    uint16_t history_count; /*!< Samples currently in the ring, <= MONITOR_HISTORY_LEN */
    uint16_t history_head;  /*!< Index of the next write                     */

    bool wifi_connected;
    char ip[16];
    char remote_host[MONITOR_HOST_MAX];
    uint32_t uptime_s;
} monitor_snapshot_t;

/** @brief Start the sampler task (and the remote poller when a URL is set). */
esp_err_t monitor_metrics_start(void);

/** @brief Take the snapshot lock before reading with monitor_metrics_snapshot(). */
void monitor_metrics_lock(void);
void monitor_metrics_unlock(void);

/** @brief Snapshot accessor; valid only between lock/unlock. */
const monitor_snapshot_t *monitor_metrics_snapshot(void);

/** @brief Copy history for one metric, oldest first. Returns the sample count. */
uint16_t monitor_metrics_history(metric_id_t id, float *out, uint16_t max);

/**
 * @brief Publish the value fetched from the remote JSON source.
 *
 * Called by the HTTP poller; label is shown as the value's subtitle and is
 * expected to be a short endpoint name such as "nas:9100".
 */
void monitor_metrics_set_remote(float value, bool valid, const char *label);

/** @brief Human readable name of a metric, for labels. */
const char *monitor_metric_name(metric_id_t id);

/** @brief Unit suffix of a metric, may be empty. */
const char *monitor_metric_unit(metric_id_t id);

/**
 * @brief Append the current sample to every ring and advance the head.
 *
 * Defined in metrics_view.c, which has no FreeRTOS dependency so the host
 * simulator links the panel's ring walk instead of a copy. Call with the
 * snapshot lock held.
 */
void monitor_metrics_store_sample(monitor_snapshot_t *snap);

#ifdef __cplusplus
}
#endif

/*
 * Pure readers over a monitor_snapshot_t.
 *
 * These are the parts of metrics.c that need no FreeRTOS, no heap query and no
 * Wi-Fi: metric names, units, the history ring and its append. They live in
 * their own translation unit so the host simulator (sim/) links the panel's
 * exact ring walk instead of a copy that can drift -- a simulator that walks a
 * different ring proves nothing about the panel.
 *
 * The lock stays in the caller's build: a FreeRTOS semaphore on the panel, a
 * pthread mutex in the simulator.
 */
#include "metrics.h"

#include <stddef.h>

uint16_t monitor_metrics_history(metric_id_t id, float *out, uint16_t max)
{
    if ((int)id < 0 || id >= METRIC_COUNT || out == NULL || max == 0) {
        return 0;
    }

    uint16_t n = 0;
    monitor_metrics_lock();
    const monitor_snapshot_t *s = monitor_metrics_snapshot();
    const uint16_t count = s->history_count;
    const uint16_t head = s->history_head;
    /* Oldest sample sits at head when the ring is full, at 0 otherwise. */
    const uint16_t start = (count == MONITOR_HISTORY_LEN) ? head : 0;
    for (uint16_t i = 0; i < count && n < max; i++) {
        out[n++] = s->history[id][(start + i) % MONITOR_HISTORY_LEN];
    }
    monitor_metrics_unlock();
    return n;
}

void monitor_metrics_store_sample(monitor_snapshot_t *snap)
{
    if (snap == NULL) {
        return;
    }

    for (int id = 0; id < METRIC_COUNT; id++) {
        snap->history[id][snap->history_head] = snap->now[id];
    }
    snap->history_head = (uint16_t)((snap->history_head + 1) % MONITOR_HISTORY_LEN);
    if (snap->history_count < MONITOR_HISTORY_LEN) {
        snap->history_count++;
    }
}

const char *monitor_metric_name(metric_id_t id)
{
    switch (id) {
    case METRIC_SOC_TEMP: return "SOC";
    case METRIC_HEAP:     return "HEAP";
    case METRIC_PSRAM:    return "PSRAM";
    case METRIC_RSSI:     return "WIFI SIGNAL";
    case METRIC_UPTIME:   return "UPTIME";
    case METRIC_REMOTE:   return "REMOTE";
    default:              return "?";
    }
}

const char *monitor_metric_unit(metric_id_t id)
{
    switch (id) {
    case METRIC_SOC_TEMP: return "\u00b0C";
    case METRIC_HEAP:     return "KiB";
    case METRIC_PSRAM:    return "KiB";
    case METRIC_RSSI:     return "dBm";
    default:              return "";
    }
}

#include "mac_stats.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "macstats";

static mac_snapshot_t s_snapshot;
static SemaphoreHandle_t s_lock;

esp_err_t mac_stats_init(void)
{
    if (s_lock != NULL) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memset(&s_snapshot, 0, sizeof(s_snapshot));
    ESP_LOGI(TAG, "mac snapshot ready (%u bytes)", (unsigned)sizeof(s_snapshot));
    return ESP_OK;
}

void mac_stats_lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

void mac_stats_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

const mac_snapshot_t *mac_stats_get(void)
{
    return &s_snapshot;
}

void mac_stats_publish(const mac_snapshot_t *s)
{
    if (s_lock == NULL || s == NULL) {
        return;
    }

    mac_stats_lock();
    /* Keep the ring and the counters, replace everything the poller produced. */
    const uint16_t head = s_snapshot.hist_head;
    const uint16_t count = s_snapshot.hist_count;
    const uint32_t ok = s_snapshot.poll_ok;
    const uint32_t fail = s_snapshot.poll_fail;

    memcpy(&s_snapshot, s, sizeof(s_snapshot));

    s_snapshot.hist_head = head;
    s_snapshot.hist_count = count;
    s_snapshot.poll_ok = ok + 1;
    s_snapshot.poll_fail = fail;
    s_snapshot.valid = true;
    s_snapshot.stamp_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);

    s_snapshot.cpu_hist[head] = s->cpu_pct;
    s_snapshot.rx_hist[head] = s->net.rx_bps;
    s_snapshot.tx_hist[head] = s->net.tx_bps;
    s_snapshot.hist_head = (uint16_t)((head + 1) % MAC_HISTORY);
    if (s_snapshot.hist_count < MAC_HISTORY) {
        s_snapshot.hist_count++;
    }

    mac_stats_unlock();
}

void mac_stats_invalidate(void)
{
    if (s_lock == NULL) {
        return;
    }
    mac_stats_lock();
    s_snapshot.valid = false;
    s_snapshot.poll_fail++;
    mac_stats_unlock();
}

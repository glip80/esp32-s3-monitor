/*
 * Host stand-in for the panel's Mac store.
 *
 * The MAC tab reads mac_stats, which on the panel is filled by the poller from
 * macmon.py. Here one function synthesises a plausible Mac that moves with the
 * simulator clock, so the view can be rendered, tapped and screenshotted without
 * a board, a network or a Mac agent nearby.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "mac_stats.h"
#include "sim.h"

static mac_snapshot_t s;
static uint32_t s_built;
static bool s_seeded;

/* 0..1 triangle-free wave, cheap and deterministic. */
static float wave(uint32_t now, float period_s, float phase)
{
    return 0.5f + 0.5f * sinf((float)now / (period_s * 1000.0f) + phase);
}

static void seed(void)
{
    memset(&s, 0, sizeof(s));
    snprintf(s.host, sizeof(s.host), "ap-mini");
    snprintf(s.os, sizeof(s.os), "macOS 26.7");
    snprintf(s.net.iface, sizeof(s.net.iface), "en1");
    s.core_count = 14;
    s.p_count = 10;
    s.mem.total_kb = 64.0f * 1024.0f * 1024.0f;
    s.mem.swap_total_kb = 0.0f;
    s.disk.total_kb = 460.0f * 1024.0f * 1024.0f;
    s.proc_count = 8;
    s.proc_total = 731;
    s.hist_count = MAC_HISTORY;
    s_seeded = true;
}

static void build(uint32_t now)
{
    if (!s_seeded) {
        seed();
    }

    const float load = wave(now, 41.0f, 0.4f);
    s.valid = true;
    s.stamp_ms = now;
    s.uptime_s = 3u * 86400u + now / 1000u;
    s.load[0] = 2.0f + load * 4.0f;
    s.load[1] = 2.4f + load * 3.4f;
    s.load[2] = 2.8f + load * 2.6f;

    s.cpu_pct = 12.0f + wave(now, 17.0f, 0.0f) * 26.0f;

    for (uint8_t i = 0; i < s.core_count; i++) {
        s.core_pct[i] = 5.0f + wave(now, 9.0f + (float)(i % 5), (float)i * 0.7f) * 70.0f;
        s.core_mhz[i] = (i < s.p_count)
                            ? (uint16_t)(3200 + wave(now, 13.0f, (float)i) * 1400.0f)
                            : (uint16_t)(1250 + wave(now, 11.0f, (float)i) * 250.0f);
    }

    s.gpu_pct = 4.0f + wave(now, 23.0f, 1.2f) * 30.0f;
    s.gpu_mhz = 338;
    s.cpu_temp_c = 42.0f + s.cpu_pct * 0.35f;
    s.gpu_temp_c = 48.0f + s.gpu_pct * 0.3f;
    s.fan_rpm = (uint16_t)(1000 + s.cpu_pct * 12.0f);
    s.pkg_w = 6.0f + s.cpu_pct * 0.18f;

    const float total = s.mem.total_kb;
    s.mem.app_kb = total * 0.41f;
    s.mem.cached_kb = total * 0.33f;
    s.mem.wired_kb = total * 0.05f;
    s.mem.comp_kb = total * 0.08f;
    s.mem.free_kb = total - (s.mem.app_kb + s.mem.cached_kb + s.mem.wired_kb + s.mem.comp_kb);
    s.mem.used_kb = s.mem.app_kb + s.mem.wired_kb + s.mem.comp_kb;
    s.mem.swap_used_kb = 0;
    s.mem.pressure = 12;

    s.disk.free_kb = 33.0f * 1024.0f * 1024.0f;

    s.net.rx_bps = 180000.0f + wave(now, 7.0f, 0.9f) * 1400000.0f;
    s.net.tx_bps = 40000.0f + wave(now, 5.0f, 2.1f) * 220000.0f;

    static const char *names[MAC_PROCS_MAX] = {
        "com.apple.Virtual", "WindowServer", "Google Chrome He", "mds_stores",
        "python3.12",        "opencode",     "Terminal",         "launchd",
    };
    static const float base_cpu[MAC_PROCS_MAX] = {96.0f, 41.0f, 18.0f, 9.0f, 4.0f, 2.5f, 1.2f, 0.4f};
    static const int32_t pids[MAC_PROCS_MAX] = {1197, 175, 2795, 292, 8442, 6753, 4112, 1};
    for (uint8_t i = 0; i < s.proc_count; i++) {
        s.procs[i].pid = pids[i];
        snprintf(s.procs[i].name, sizeof(s.procs[i].name), "%s", names[i]);
        s.procs[i].cpu = base_cpu[i] * (0.7f + wave(now, 4.0f + (float)i, (float)i) * 0.6f);
        s.procs[i].mem_kb = (float)(60 + i * 240) * 1024.0f;
    }

    s.hist_head = 0;
    s.hist_count = MAC_HISTORY;
    for (uint16_t i = 0; i < MAC_HISTORY; i++) {
        const uint32_t past = now - (uint32_t)(MAC_HISTORY - i) * 2000u;
        s.cpu_hist[i] = 12.0f + wave(past, 17.0f, 0.0f) * 26.0f;
        s.rx_hist[i] = 180000.0f + wave(past, 7.0f, 0.9f) * 1400000.0f;
        s.tx_hist[i] = 40000.0f + wave(past, 5.0f, 2.1f) * 220000.0f;
    }

    s.poll_ok++;
}

esp_err_t mac_stats_init(void)
{
    seed();
    s_built = 0;
    return ESP_OK;
}

void mac_stats_lock(void)
{
}

void mac_stats_unlock(void)
{
}

const mac_snapshot_t *mac_stats_get(void)
{
    const uint32_t now = sim_now_ms();
    if (s_built == 0 || now - s_built >= 100) {
        build(now);
        s_built = now;
    }
    return &s;
}

void mac_stats_publish(const mac_snapshot_t *src)
{
    (void)src;
}

void mac_stats_invalidate(void)
{
}

/* ui_mac.c throttles itself with this; on the panel it comes from esp_timer. */
int64_t esp_timer_get_time(void)
{
    return (int64_t)sim_now_ms() * 1000;
}

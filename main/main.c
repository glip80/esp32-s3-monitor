/*
 * esp32-s3-monitor -- instrument panel for the Waveshare ESP32-S3-Touch-LCD-7.
 */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app_creds.h"
#include "bsp_display.h"
#include "cJSON.h"
#include "cam_client.h"
#include "console.h"
#include "diag.h"
#include "esp_app_desc.h"
#include "esp_lv_adapter.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ha_client.h"
#include "ai_chat.h"
#include "http_service.h"
#include "mac_poll.h"
#include "mac_stats.h"
#include "metrics.h"
#include "monitor_remote.h"
#include "monitor_wifi.h"
#include "wifi_creds.h"
#include "weather.h"
#include "nvs_flash.h"
#include "ui_dashboard.h"

static const char *TAG = "app";

/* Internal RAM is the scarce resource on this board (~27 KiB idle with Wi-Fi
   and LVGL up); PSRAM has megabytes free. Log both after each bring-up step so
   a new feature that eats the margin shows up in the boot log. */
static void log_heap(const char *step)
{
    ESP_LOGI(TAG, "%s: internal %u KiB, psram %u KiB", step,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

#define FIRST_FRAME_DELAY_MS 150

/* ------------------------------------------------------------------------- */
/* JSON allocator                                                             */
/* ------------------------------------------------------------------------- */
static void *json_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

static void json_free(void *ptr)
{
    heap_caps_free(ptr);
}

/* The cJSON hooks are process-global and every component that parses JSON here
   wants its tree in PSRAM. Installing them once, before the first of those
   components starts, removes the ordering hazard: weather, the remote poll,
   Home Assistant and the AI tab all start in this function, and the one that
   happens to install last would otherwise switch the allocator under a task
   that is already mid-parse. */
static void json_psram_init(void)
{
    cJSON_Hooks hooks = {.malloc_fn = json_alloc, .free_fn = json_free};
    cJSON_InitHooks(&hooks);
}

/* Which slot this image came from, and the version baked into it: the two facts
   needed to tell a fresh OTA boot from the one before it. */
static void log_firmware_slot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *desc = esp_app_get_description();
    ESP_LOGI(TAG, "firmware %s (%s %s) in %s @0x%05lx",
             desc->version, desc->date, desc->time,
             running != NULL ? running->label : "?",
             running != NULL ? (unsigned long)running->address : 0UL);
}

#if CONFIG_MONITOR_FB_DUMP
static void diag_dump_task(void *arg)
{
    (void)arg;
    /* Wait for a few frames: with double buffering the buffer that is read back
       may otherwise be the one LVGL is still drawing into. */
    vTaskDelay(pdMS_TO_TICKS(30000));
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        /* With two full buffers one redraw fills only the back buffer, so the
           dump would read the previous frame. Two redraws leave both buffers
           holding the same picture. */
        for (int i = 0; i < 2; i++) {
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(NULL);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        esp_lv_adapter_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(300));
    diag_dump_fb_thumbnail(160, 96);
    vTaskDelete(NULL);
}
#endif

void app_main(void)
{
    ESP_LOGI(TAG, "app_main start");
    log_firmware_slot();

#if CONFIG_MONITOR_BOOT_CRASH
    /* Rollback test hook: die before the OTA state can be confirmed. */
    ESP_LOGE(TAG, "MONITOR_BOOT_CRASH is on: panicking instead of running");
    abort();
#endif

    ESP_LOGI(TAG, "free internal heap %u B, PSRAM %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* The application credential store shares the NVS flash that was just
       initialised. Every feed reads its token from here, so a namespace that
       cannot be opened means those feeds stay offline; booting continues so
       the serial console remains available for provisioning. */
    const esp_err_t app_creds_err = app_creds_init();
    if (app_creds_err != ESP_OK) {
        ESP_LOGW(TAG, "application credential store unavailable (%s); feeds stay offline",
                 esp_err_to_name(app_creds_err));
    }

    /* Before any parser: see json_psram_init(). */
    json_psram_init();

    /* The credential store and the console come before the display: a board
       whose panel never came up must still be provisionable over the serial
       port, and the console is what reads (and writes) the stored Wi-Fi
       credential. */
    const esp_err_t creds_err = wifi_creds_init();
    if (creds_err != ESP_OK) {
        ESP_LOGW(TAG, "credential store unavailable (%s); using the sdkconfig seed",
                 esp_err_to_name(creds_err));
    }
    /* Wi-Fi's locks must exist before the console starts: monitor_wifi_start()
       runs on this task and monitor_wifi_reconnect() on the console task, and
       the two serialise on them. */
    const esp_err_t wifi_err = monitor_wifi_init();
    if (wifi_err != ESP_OK) {
        ESP_LOGE(TAG, "wifi locks unavailable: %s", esp_err_to_name(wifi_err));
    }
#if CONFIG_MONITOR_REPL_ENABLE
    log_heap("before console");
    console_start();
    log_heap("after console");
#endif

    /* Sampler first, so the first paint already has numbers. */
    ESP_ERROR_CHECK(monitor_metrics_start());
    /* The Mac store must exist before the UI can draw its tab. */
    ESP_ERROR_CHECK(mac_stats_init());

    static bsp_display_t disp;
    bool have_display = (bsp_display_init(&disp) == ESP_OK);
    if (!have_display) {
        /* Do not abort: without the expander there is no backlight, so the panel
           stays dark, but a booting board with a live console is far more useful
           for diagnosis than a reboot loop. */
        ESP_LOGE(TAG, "display bring-up failed; check the log above. "
                      "Running headless so the console stays reachable.");
    } else {
        ESP_ERROR_CHECK(ui_dashboard_create());
        log_heap("after dashboard");

        /* Let the LVGL task render once before lighting the panel, otherwise the
           first thing the user sees is uninitialised PSRAM. */
        vTaskDelay(pdMS_TO_TICKS(FIRST_FRAME_DELAY_MS));
        ESP_ERROR_CHECK(bsp_display_backlight(true));

        /* A checksum proves the panel memory holds a rendered frame; with double
           buffering the two buffers are written alternately, so comparing one
           buffer against itself would be meaningless. */
        ESP_LOGI(TAG, "framebuffer checksum 0x%08X", (unsigned)bsp_display_fb_checksum());

#if CONFIG_MONITOR_FB_DUMP
        /* Own task: a synchronous full redraw needs several KB of stack, and the
           main task only has ~3.5 KB (rendering there overflows and reboots). */
        xTaskCreate(diag_dump_task, "diag_dump", 12288, NULL, 2, NULL);
#endif
    }

    const bool have_net = (monitor_wifi_start() == ESP_OK);
    log_heap("after wifi");
    if (!have_net) {
        ESP_LOGW(TAG, "no Wi-Fi configured: local metrics only");
    } else {
#if CONFIG_MONITOR_HTTPS_ENABLE
        if (http_service_start() != ESP_OK) {
            ESP_LOGW(TAG, "HTTPS service unavailable; OTA is off");
        }
#endif

        /* Every client below speaks HTTP through lwIP, so none of them may run
           before monitor_wifi_start() has brought esp_netif up. Without
           credentials it returns early, the tcpip thread never exists, and the
           first socket call asserts "Invalid mbox" and reboots the board. */
        log_heap("after display+ui");
        monitor_remote_start();
        weather_start();
        log_heap("after weather");

        /* Home Assistant last: it polls over the link brought up above, and its
           192 KB body buffer is the largest optional allocation on the heap. No
           token is a valid configuration, not an error. */
        const esp_err_t ha_err = ha_start();
        if (ha_err != ESP_OK && ha_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "Home Assistant feed off: %s", esp_err_to_name(ha_err));
        }

        /* The Mac poller is optional in exactly the same way: no URL, no
           traffic. Started last so its 4 KB stack comes out of what the
           services above left on the internal heap. */
        const esp_err_t mac_err = mac_poll_start();
        if (mac_err != ESP_OK && mac_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "Mac metrics off: %s", esp_err_to_name(mac_err));
        }

        /* Camera stills are the largest PSRAM user (four decoded 368x154 frames
           plus four copies for LVGL), so this starts after the smaller feeds.
           It is an HTTP client too: same lwIP precondition as the rest. */
        const esp_err_t cam_err = cam_start();
        if (cam_err != ESP_OK && cam_err != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "camera feed off: %s", esp_err_to_name(cam_err));
        }
    }

    /* The AI tab last: it needs the link the block above brought up, and its
       view store is PSRAM so it cannot starve internal RAM. No URL or key is a
       valid configuration, not an error. */
    const esp_err_t ai_err = ai_chat_start();
    if (ai_err != ESP_OK && ai_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "AI chat off: %s", esp_err_to_name(ai_err));
    }
    log_heap("after ai");

    /* A freshly updated image boots as PENDING_VERIFY and has to be confirmed,
       or the bootloader rolls it back on the next reset. Reaching the steady
       state is the criterion: display failures are tolerated by design (see
       above), so a dark panel must not veto an otherwise working image. */
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running != NULL &&
        esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        const esp_err_t mark = esp_ota_mark_app_valid_cancel_rollback();
        if (mark == ESP_OK) {
            ESP_LOGW(TAG, "OTA image confirmed valid (display %s)",
                     have_display ? "up" : "down");
        } else {
            ESP_LOGE(TAG, "could not confirm the OTA image: %s", esp_err_to_name(mark));
        }
    }
#endif

    ESP_LOGI(TAG, "running");

    /* Report the wall clock every 30 s: proves SNTP is alive even when the panel
       is unreadable, and shows how long the board has been up. */
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(30000));
        time_t now = time(NULL);
        struct tm tm_local;
        char buf[32] = "--:--:--";
        if (localtime_r(&now, &tm_local) != NULL && tm_local.tm_year > 120) {
            strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_local);
        }
        ESP_LOGI(TAG, "clock %s | internal %u KiB | psram %u KiB", buf,
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    }
}

/*
 * Serial command console for the panel.
 *
 * The transport sits behind repl_install()/repl_read()/repl_write() below:
 * UART0 today, USB Serial/JTAG when CONFIG_MONITOR_REPL_USB_JTAG is selected,
 * so changing the channel is a Kconfig choice rather than a rewrite. Nothing
 * here touches LVGL: the console has to work on a board whose panel never came
 * up, which is exactly when the panel needs provisioning.
 */
#include "console.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app_creds.h"
#include "console_line.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "monitor_wifi.h"
#include "nvs_flash.h"
#include "ota_switch.h"
#include "wifi_creds.h"

#if defined(CONFIG_MONITOR_REPL_USB_JTAG)
#include "driver/usb_serial_jtag.h"
#define REPL_CHANNEL_NAME "usb-serial-jtag"
#else
#include "driver/uart.h"
#define REPL_CHANNEL_NAME "uart0"
#endif

static const char *TAG = "console";

/* 320 bytes covers the longest provisioned line -- "secret panel-token " plus
   a 255-byte credential value -- as well as a 32-character SSID and a
   63-character passphrase. The splitter writes at most 8 tokens. A longer line
   is refused as a whole rather than silently truncated, so no command can
   receive a half-written secret. */
#define CONSOLE_LINE_MAX 320
#define CONSOLE_ARG_MAX 8
#define CONSOLE_PRINTF_MAX 224

/* A blocking reader, so the priority only decides how quickly a queued byte is
   handled: 3 keeps it below the UI and the Wi-Fi task, and 4096 bytes covers
   the command table, the line buffer and the printf buffer with room for the
   monitor_wifi_reconnect() call chain. */
#define CONSOLE_TASK_STACK 4096
#define CONSOLE_TASK_PRIO 3
#define CONSOLE_TASK_CORE 0

/* The UART driver's receive ring. The driver owns only RX here: TX stays with
   IDF's log path, which writes straight to the FIFO, so the install passes 0
   for the TX ring and neither path steals the other's bytes. */
#define REPL_RX_BUF 512

/* ------------------------------------------------------------------------- */
/* Transport                                                                  */
/* ------------------------------------------------------------------------- */
static esp_err_t repl_install(void)
{
#if defined(CONFIG_MONITOR_REPL_USB_JTAG)
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = REPL_RX_BUF;
    cfg.tx_buffer_size = REPL_RX_BUF;
    return usb_serial_jtag_driver_install(&cfg);
#else
    /* UART0 is already at 115200 8N1 from the second-stage bootloader; the
       install only adds the RX buffer the task reads from. No TX ring: a
       command answer is one short line, and IDF's log path already writes to
       the FIFO directly. */
    return uart_driver_install(UART_NUM_0, REPL_RX_BUF, 0, 0, NULL, 0);
#endif
}

/* @return 1 when a byte was read, 0 on timeout. */
static int repl_read(uint8_t *byte)
{
#if defined(CONFIG_MONITOR_REPL_USB_JTAG)
    return usb_serial_jtag_read_bytes(byte, 1, pdMS_TO_TICKS(20)) == 1 ? 1 : 0;
#else
    return uart_read_bytes(UART_NUM_0, byte, 1, pdMS_TO_TICKS(20)) == 1 ? 1 : 0;
#endif
}

static void repl_write(const char *text)
{
    const size_t len = strlen(text);
    if (len == 0) {
        return;
    }
#if defined(CONFIG_MONITOR_REPL_USB_JTAG)
    usb_serial_jtag_write_bytes(text, len, pdMS_TO_TICKS(50));
#else
    uart_write_bytes(UART_NUM_0, text, len);
#endif
}

__attribute__((format(printf, 1, 2)))
static void console_printf(const char *fmt, ...)
{
    char line[CONSOLE_PRINTF_MAX];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    repl_write(line);
}

/* ------------------------------------------------------------------------- */
/* Commands                                                                   */
/* ------------------------------------------------------------------------- */
static const char *wifi_state_name(monitor_wifi_state_t state)
{
    switch (state) {
    case MONITOR_WIFI_CONNECTING:
        return "connecting";
    case MONITOR_WIFI_CONNECTED:
        return "connected";
    case MONITOR_WIFI_FAILED:
        return "failed";
    case MONITOR_WIFI_OFF:
    default:
        return "off";
    }
}

static void print_heap(void)
{
    /* The high-water mark is this task's own: the console is the only task a
       typed command runs on, so this is the number to compare with the 4096 B
       it was created with (docs/baseline/platform-1.6.0.txt). */
    console_printf("heap: internal %u KiB free, largest block %u KiB, psram %u KiB free | console stack high-water %u B\r\n",
                   (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                   (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                   (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                   (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static void print_status(void)
{
    monitor_wifi_status_t st;
    monitor_wifi_status(&st);

    const esp_partition_t *running = esp_ota_get_running_partition();
    const char *slot = running != NULL ? running->label : "?";

    console_printf("fw %s | wifi %s ssid=%s ip=%s rssi=%d time=%s | heap %u KiB psram %u KiB | slot %s\r\n",
                   esp_app_get_description()->version,
                   wifi_state_name(st.state),
                   st.ssid[0] != '\0' ? st.ssid : "-",
                   st.ip[0] != '\0' ? st.ip : "-",
                   st.rssi,
                   st.time_synced ? "synced" : "pending",
                   (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                   (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                   slot);
}

static void cmd_wifi(int argc, char *argv[])
{
    if (argc >= 2 && strcmp(argv[1], "clear") == 0) {
        /* Empty the stored record first: it is the tombstone that keeps the
           board offline across a reboot even when sdkconfig carries a seed. */
        const esp_err_t cleared = wifi_creds_clear();
        if (cleared != ESP_OK) {
            console_printf("error: could not clear credentials: %s\r\n",
                           esp_err_to_name(cleared));
            return;
        }
        /* monitor_wifi_off() owns the disconnect: it records the intent, empties
           the driver's config and stops SNTP, so the event that follows cannot
           arm a retry and rejoin. */
        monitor_wifi_off();
        console_printf("ok: credentials cleared\r\n");
        return;
    }

    if (argc < 2) {
        console_printf("usage: wifi <ssid> [pass] | wifi clear\r\n");
        return;
    }

    const char *ssid = argv[1];
    /* No password means an open network, not "reuse the old password". */
    const char *pass = argc >= 3 ? argv[2] : "";

    /* Whether this boot already started the Wi-Fi stack decides whether the
       feeds that follow it are running: on an offline boot they are not. */
    const bool had_stack = monitor_wifi_started();
    const esp_err_t joined = monitor_wifi_reconnect(ssid, pass);
    if (joined == ESP_ERR_INVALID_ARG) {
        console_printf("error: ssid must be 1-32 characters, pass 0-63\r\n");
        return;
    }
    if (joined != ESP_OK) {
        /* reconnect stores first and joins second, so a failure can be either
           step; the wifi log names the one that returned the error. */
        console_printf("error: %s; the wifi log names the failed step\r\n",
                       esp_err_to_name(joined));
        return;
    }
    console_printf("ok: connecting to %s\r\n", ssid);
    if (!had_stack) {
        console_printf("note: this boot had no network; reboot to start the HTTP, weather, Home Assistant, Mac and camera feeds\r\n");
    }
}

static void cmd_reboot(void)
{
    console_printf("rebooting\r\n");
    /* Let the line leave the FIFO: esp_restart() does not drain it. */
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

/* One mapping for both directions: running label -> slot and target slot ->
   label/subtype. Keeping them together stops the two lookups from disagreeing. */
static const struct {
    const char *label;
    esp_partition_subtype_t subtype;
} ota_slots[] = {
    { "ota_0", ESP_PARTITION_SUBTYPE_APP_OTA_0 },
    { "ota_1", ESP_PARTITION_SUBTYPE_APP_OTA_1 },
};

/* Boot the other OTA slot. The running slot is a number, but the partition is
   looked up by both subtype and label so a table with unexpected app partitions
   cannot make this switch into something that is not an OTA slot. */
static void cmd_switch(int argc, char *argv[])
{
    (void)argv;
    if (argc != 1) {
        console_printf("usage: switch (no arguments)\r\n");
        return;
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    int slot = -1;
    if (running != NULL) {
        for (size_t i = 0; i < sizeof(ota_slots) / sizeof(ota_slots[0]); i++) {
            if (strcmp(running->label, ota_slots[i].label) == 0) {
                slot = (int)i;
                break;
            }
        }
    }

    const int target_slot = ota_other_slot(slot);
    if (target_slot < 0) {
        console_printf("error: running image is not in an OTA slot; nothing to switch to\r\n");
        return;
    }

    /* ota_other_slot() returns only 0 or 1 here, so this index is in range. */
    const char *label = ota_slots[target_slot].label;
    const esp_partition_t *target = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ota_slots[target_slot].subtype, label);
    if (target == NULL) {
        console_printf("error: %s partition not found; nothing to switch to\r\n", label);
        return;
    }

    /* find_first() also succeeds for a present but unwritten slot. Read the
       app descriptor before set-boot so an empty target fails safely here. */
    uint8_t first_byte = 0;
    const esp_err_t read_err = esp_partition_read(target, 0, &first_byte, 1);
    if (read_err != ESP_OK) {
        console_printf("error: read %s partition: %s; nothing to switch to\r\n",
                       label, esp_err_to_name(read_err));
        return;
    }
    if (!ota_is_app_image_magic(first_byte)) {
        console_printf("error: %s has no app image (magic 0x%02x); nothing to switch to\r\n",
                       label, first_byte);
        return;
    }

    const esp_err_t err = esp_ota_set_boot_partition(target);
    if (err != ESP_OK) {
        console_printf("error: set boot partition: %s\r\n", esp_err_to_name(err));
        return;
    }
    console_printf("switching to %s\r\n", label);
    /* Let the line leave the FIFO before esp_restart() drains it away. */
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

static void cmd_factory_reset(int argc, char *argv[])
{
    if (argc < 2 || strcmp(argv[1], "yes") != 0) {
        console_printf("refusing: factory-reset erases Wi-Fi and settings, send \"factory-reset yes\"\r\n");
        return;
    }
    console_printf("ok: erasing NVS\r\n");
    vTaskDelay(pdMS_TO_TICKS(50));
    const esp_err_t err = nvs_flash_erase();
    if (err != ESP_OK) {
        console_printf("error: nvs erase: %s\r\n", esp_err_to_name(err));
        return;
    }
    esp_restart();
}

/* Provision the application credentials of record. Names are the hyphenated
   spellings from app_creds_common.h; the underscored NVS keys are an internal
   detail and are never accepted or printed here. */
static void cmd_secret(int argc, char *argv[])
{
    if (argc < 2) {
        console_printf("usage: secret list | secret <name> <value> | secret <name> clear\r\n");
        return;
    }

    if (strcmp(argv[1], "list") == 0) {
        /* Names only: no values, no lengths, no NVS keys. */
        for (app_cred_id_t id = 0; id < APP_CRED_COUNT; ++id) {
            console_printf("%s\r\n", app_creds_name(id));
        }
        return;
    }

    app_cred_id_t id = APP_CRED_COUNT;
    if (!app_creds_from_name(argv[1], &id)) {
        console_printf("error: unknown credential name (type 'secret list')\r\n");
        return;
    }

    if (argc >= 3 && strcmp(argv[2], "clear") == 0) {
        const esp_err_t err = app_creds_clear(id);
        if (err != ESP_OK) {
            console_printf("error: %s clear: %s\r\n", app_creds_name(id),
                           esp_err_to_name(err));
            return;
        }
        console_printf("ok: %s cleared\r\n", app_creds_name(id));
        return;
    }

    if (argc < 3) {
        console_printf("usage: secret <name> <value> | secret <name> clear\r\n");
        return;
    }
    if (!app_creds_value_valid(argv[2])) {
        console_printf("error: %s value must be 1-%u bytes with no CR or LF\r\n",
                       app_creds_name(id), (unsigned)APP_CRED_MAX_LEN);
        return;
    }

    const esp_err_t err = app_creds_set(id, argv[2]);
    if (err != ESP_OK) {
        console_printf("error: %s set: %s\r\n", app_creds_name(id),
                       esp_err_to_name(err));
        return;
    }
    /* Name and byte count only: this line must never become a second copy of
       the secret, in a terminal transcript or in a log. */
    console_printf("ok: %s stored (%u bytes)\r\n", app_creds_name(id),
                   (unsigned)strlen(argv[2]));
}

static void print_help(void)
{
    console_printf("wifi <ssid> [pass]  join and store in NVS (ssid 1-32, pass 0-63; no pass = open)\r\n");
    console_printf("wifi clear          store an empty credential; stays offline across reboots\r\n");
    console_printf("secret list         list credential names (never values)\r\n");
    console_printf("secret <name> <value>  store a credential; value is not echoed (1-255 bytes)\r\n");
    console_printf("secret <name> clear clear a credential; stays clear across reboots\r\n");
    console_printf("status              firmware, wifi, heap and slot in one line\r\n");
    console_printf("heap                internal free, largest block, psram free, console stack\r\n");
    console_printf("reboot              restart the board\r\n");
    console_printf("switch              boot the other OTA slot and restart (no arguments)\r\n");
    console_printf("factory-reset yes   erase NVS and restart (the sdkconfig Wi-Fi seed applies again)\r\n");
    console_printf("help                this list\r\n");
}

static void handle_line(char *line)
{
    char *argv[CONSOLE_ARG_MAX];
    const int argc = console_line_split(line, argv, CONSOLE_ARG_MAX);
    if (argc == 0) {
        return;
    }

    if (strcmp(argv[0], "wifi") == 0) {
        cmd_wifi(argc, argv);
    } else if (strcmp(argv[0], "secret") == 0) {
        cmd_secret(argc, argv);
    } else if (strcmp(argv[0], "status") == 0) {
        print_status();
    } else if (strcmp(argv[0], "heap") == 0) {
        print_heap();
    } else if (strcmp(argv[0], "reboot") == 0) {
        cmd_reboot();
    } else if (strcmp(argv[0], "switch") == 0) {
        cmd_switch(argc, argv);
    } else if (strcmp(argv[0], "factory-reset") == 0) {
        cmd_factory_reset(argc, argv);
    } else if (strcmp(argv[0], "help") == 0) {
        print_help();
    } else {
        console_printf("unknown command: %s (type help)\r\n", argv[0]);
    }
}

/* ------------------------------------------------------------------------- */
/* Task                                                                       */
/* ------------------------------------------------------------------------- */
static void console_task(void *arg)
{
    (void)arg;

    char line[CONSOLE_LINE_MAX];
    size_t len = 0;
    bool last_was_cr = false;
    bool overflow = false;
    /* Latched when whitespace ends the "secret" token and cleared only on
       Enter. Backspace and overflow must not release it: after overflow the
       user can backspace below the limit and keep typing the same value.
       While set, the value is collected but never echoed, and backspace edits
       it silently; the command word itself still echoes. */
    bool suppress_echo = false;

    repl_write("\r\nconsole: type help\r\n> ");

    while (true) {
        uint8_t byte;
        if (repl_read(&byte) != 1) {
            continue;
        }

        /* A terminal sends "\r\n"; treat the pair as one Enter so no blank
           command is executed between them. */
        if (byte == '\n' && last_was_cr) {
            last_was_cr = false;
            continue;
        }
        last_was_cr = (byte == '\r');

        if (byte == '\r' || byte == '\n') {
            repl_write("\r\n");
            line[len] = '\0';
            if (overflow) {
                /* Refused as a whole: a truncated SSID would silently name a
                   different network, so the line is not executed at all. */
                console_printf("error: line too long (max %u characters); command ignored\r\n",
                               (unsigned)(CONSOLE_LINE_MAX - 1));
            } else if (len > 0) {
                handle_line(line);
            }
            len = 0;
            overflow = false;
            /* Clear only after the line has been handled: nothing below here
               writes the completed line, so a secret cannot reach a log. */
            suppress_echo = false;
            repl_write("> ");
        } else if (byte == 0x08 || byte == 0x7f) {
            if (len > 0) {
                len--;
                /* Erasing on screen would step over the space that opened the
                   hidden value, so backspace only edits the buffer here. */
                if (!suppress_echo) {
                    repl_write("\b \b");
                }
            }
            overflow = false;
        } else if (byte >= 0x20 && byte < 0x7f) {
            if (len + 1 < sizeof(line)) {
                const bool starts_secret = console_secret_value_start(
                    line, len, (char)byte);
                line[len++] = (char)byte;
                if (!suppress_echo) {
                    char echo[2] = {(char)byte, '\0'};
                    repl_write(echo);
                }
                if (starts_secret) {
                    suppress_echo = true;
                }
            } else if (!overflow) {
                repl_write("\a"); /* BEL: the line is at its limit */
                overflow = true;
                /* Keep suppress_echo latched: the user may backspace below the
                   limit and continue the same hidden value. */
            }
        }
        /* Other control bytes are dropped: the console has no escape parser
           and nothing here should react to an arrow key or a paste marker. */
    }
}

void console_start(void)
{
    static bool started;
    if (started) {
        return;
    }
    started = true;

    const esp_err_t err = repl_install();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s driver install failed (%s); no REPL", REPL_CHANNEL_NAME,
                 esp_err_to_name(err));
        return;
    }

    if (xTaskCreatePinnedToCore(console_task, "console", CONSOLE_TASK_STACK, NULL,
                                CONSOLE_TASK_PRIO, NULL, CONSOLE_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the console task");
        return;
    }
    ESP_LOGI(TAG, "console on %s, stack %d B", REPL_CHANNEL_NAME, CONSOLE_TASK_STACK);
}

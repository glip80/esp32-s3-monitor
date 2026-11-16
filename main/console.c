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

#include "console_line.h"
#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "monitor_wifi.h"
#include "nvs_flash.h"
#include "wifi_creds.h"

#if defined(CONFIG_MONITOR_REPL_USB_JTAG)
#include "driver/usb_serial_jtag.h"
#define REPL_CHANNEL_NAME "usb-serial-jtag"
#else
#include "driver/uart.h"
#define REPL_CHANNEL_NAME "uart0"
#endif

static const char *TAG = "console";

/* 160 bytes is a typed command with a 32-character SSID and a 64-character
   passphrase plus the command word; the splitter writes at most 8 tokens. */
#define CONSOLE_LINE_MAX 160
#define CONSOLE_ARG_MAX 8
#define CONSOLE_PRINTF_MAX 192

/* A blocking reader, so the priority only decides how quickly a queued byte is
   handled: 3 keeps it below the UI and the Wi-Fi task, and 4096 bytes covers
   the command table, the line buffer and the printf buffer with room for the
   monitor_wifi_reconnect() call chain. */
#define CONSOLE_TASK_STACK 4096
#define CONSOLE_TASK_PRIO 3
#define CONSOLE_TASK_CORE 0

/* UART0's ring buffer. The driver owns it from here, so IDF's log output and
   the REPL share the port without stealing each other's bytes. */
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
       install only adds the buffer the task reads from. No TX ring: a command
       answer is one short line, and a ring would only add latency. */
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
    console_printf("heap: internal %u KiB free, largest block %u KiB, psram %u KiB free\r\n",
                   (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                   (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                   (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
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
        const esp_err_t cleared = wifi_creds_clear();
        if (cleared != ESP_OK) {
            console_printf("error: could not clear credentials: %s\r\n",
                           esp_err_to_name(cleared));
            return;
        }
        const esp_err_t err = esp_wifi_disconnect();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT && err != ESP_ERR_WIFI_NOT_STARTED) {
            console_printf("warn: disconnect: %s\r\n", esp_err_to_name(err));
        }
        /* Deliberate leave: the event handler ignores ASSOC_LEAVE, and this is
           what tells `status` the board is offline rather than joining. */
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
    const esp_err_t stored = wifi_creds_set(ssid, pass);
    if (stored != ESP_OK) {
        console_printf("error: %s (ssid 1-32 chars, pass 0-64)\r\n", esp_err_to_name(stored));
        return;
    }
    const esp_err_t joined = monitor_wifi_reconnect(ssid, pass);
    if (joined != ESP_OK) {
        console_printf("error: saved, but joining failed: %s\r\n", esp_err_to_name(joined));
        return;
    }
    console_printf("ok: connecting to %s\r\n", ssid);
}

static void cmd_reboot(void)
{
    console_printf("rebooting\r\n");
    /* Let the line leave the FIFO: esp_restart() does not drain it. */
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

static void print_help(void)
{
    console_printf("wifi <ssid> [pass]  join, store in NVS (no pass = open network)\r\n");
    console_printf("wifi clear          forget the credentials, stay offline\r\n");
    console_printf("status              firmware, wifi, heap and slot in one line\r\n");
    console_printf("heap                internal free, largest block, psram free\r\n");
    console_printf("reboot              restart the board\r\n");
    console_printf("factory-reset yes   erase NVS (Wi-Fi and settings) and restart\r\n");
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
    } else if (strcmp(argv[0], "status") == 0) {
        print_status();
    } else if (strcmp(argv[0], "heap") == 0) {
        print_heap();
    } else if (strcmp(argv[0], "reboot") == 0) {
        cmd_reboot();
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
            if (len > 0) {
                handle_line(line);
            }
            len = 0;
            repl_write("> ");
        } else if (byte == 0x08 || byte == 0x7f) {
            if (len > 0) {
                len--;
                repl_write("\b \b");
            }
        } else if (byte >= 0x20 && byte < 0x7f) {
            if (len + 1 < sizeof(line)) {
                line[len++] = (char)byte;
                char echo[2] = {(char)byte, '\0'};
                repl_write(echo);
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

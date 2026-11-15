#include "diag.h"

#include <stdio.h>
#include <string.h>

#include "board_config.h"
#include "bsp_display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "diag";

#define CHUNK_BYTES 141 /* 141 raw bytes -> 188 base64 chars, inside one log line */

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void b64_encode(const uint8_t *in, size_t len, char *out)
{
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t v = ((uint32_t)in[i] << 16) |
                           (i + 1 < len ? ((uint32_t)in[i + 1] << 8) : 0) |
                           (i + 2 < len ? (uint32_t)in[i + 2] : 0);
        out[o++] = B64[(v >> 18) & 0x3F];
        out[o++] = B64[(v >> 12) & 0x3F];
        out[o++] = (i + 1 < len) ? B64[(v >> 6) & 0x3F] : '=';
        out[o++] = (i + 2 < len) ? B64[v & 0x3F] : '=';
    }
    out[o] = '\0';
}

static inline uint8_t expand5(uint16_t v)
{
    return (uint8_t)((v << 3) | (v >> 2));
}

static inline uint8_t expand6(uint16_t v)
{
    return (uint8_t)((v << 2) | (v >> 4));
}

void diag_dump_fb_thumbnail(int cols, int rows)
{
    const uint16_t *fb = (const uint16_t *)bsp_display_fb();
    if (fb == NULL || cols <= 0 || rows <= 0) {
        ESP_LOGE(TAG, "no framebuffer to dump");
        return;
    }

    const int bw = BSP_LCD_H_RES / cols;
    const int bh = BSP_LCD_V_RES / rows;

    /* From PSRAM: a static buffer of this size lands in internal RAM and starves
       the LVGL tear-buffer allocation. */
    const size_t need = (size_t)cols * rows * 3;
    uint8_t *rgb = heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
    if (rgb == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the thumbnail");
        return;
    }

    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            uint32_t r = 0, g = 0, b = 0;
            for (int dy = 0; dy < bh; dy++) {
                const uint16_t *line = fb + (size_t)(y * bh + dy) * BSP_LCD_H_RES + x * bw;
                for (int dx = 0; dx < bw; dx++) {
                    const uint16_t px = line[dx];
                    r += expand5((px >> 11) & 0x1F);
                    g += expand6((px >> 5) & 0x3F);
                    b += expand5(px & 0x1F);
                }
            }
            const uint32_t n = (uint32_t)(bw * bh);
            uint8_t *p = &rgb[((size_t)y * cols + x) * 3];
            p[0] = (uint8_t)(r / n);
            p[1] = (uint8_t)(g / n);
            p[2] = (uint8_t)(b / n);
        }
    }

    const size_t total = (size_t)cols * rows * 3;
    /* One log line printed by another task in the middle of a base64 line costs
       that chunk, and every pixel after it shifts. Silence the log for the
       duration; the dump restores it afterwards. */
    esp_log_level_set("*", ESP_LOG_NONE);
    printf("THUMB-BEGIN %d %d\n", cols, rows);
    char line[CHUNK_BYTES * 4 / 3 + 8];
    int printed = 0;
    for (size_t off = 0; off < total; off += CHUNK_BYTES) {
        const size_t len = (total - off < CHUNK_BYTES) ? (total - off) : CHUNK_BYTES;
        b64_encode(rgb + off, len, line + 6);
        memcpy(line, "THUMB ", 6);
        printf("%s\n", line);
        /* The USB-Serial-JTAG peripheral drops output when the host does not
           drain fast enough, and one dropped line shifts every pixel after it.
           One tick per 24 lines (~8 KB/s) keeps the whole frame intact. */
        if (++printed % 24 == 0) {
            fflush(stdout);
            vTaskDelay(1);
        }
    }
    printf("THUMB-END\n");
    fflush(stdout);
    esp_log_level_set("*", ESP_LOG_INFO);
    heap_caps_free(rgb);
}

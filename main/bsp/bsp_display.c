#include "bsp_display.h"

#include <assert.h>
#include <inttypes.h>
#include <string.h>

#include "board_config.h"
#include "ch422g.h"
#include "touch_gt911.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bsp_display";

static bool s_backlight_on;
static esp_lcd_panel_handle_t s_panel;

/* ------------------------------------------------------------------------- */
/* GT911 reset                                                                */
/* ------------------------------------------------------------------------- */
/*
 * The touch panel's reset is not a plain SoC pin: EXIO1 on the CH422G gates it,
 * while GPIO4 has to be pulled low during the pulse. The sequence below is the
 * one the vendor demo uses; it leaves the controller at its default 7-bit
 * address 0x5D.
 */
/* Panel power and reset are both on the expander: VDD first, then release reset,
   then wait for the panel to settle before any pixels are clocked out. */
static esp_err_t panel_power_and_reset(void)
{
    ESP_RETURN_ON_ERROR(ch422g_set_exio(BSP_EXP_PA_CTRL, false), TAG, "pa off");
    ESP_RETURN_ON_ERROR(ch422g_set_exio(BSP_EXP_LCD_VDD_EN, true), TAG, "panel vdd on");
    vTaskDelay(pdMS_TO_TICKS(20));

    ESP_RETURN_ON_ERROR(ch422g_set_exio(BSP_EXP_LCD_RST, false), TAG, "panel reset low");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(ch422g_set_exio(BSP_EXP_LCD_RST, true), TAG, "panel reset high");
    vTaskDelay(pdMS_TO_TICKS(120));
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* Panel + touch                                                              */
/* ------------------------------------------------------------------------- */
static esp_err_t panel_init(esp_lcd_panel_handle_t *out, uint8_t num_fbs)
{
    const esp_lcd_rgb_panel_config_t panel_config = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .timings = {
            .pclk_hz = BSP_LCD_PIXEL_CLOCK_HZ,
            .h_res = BSP_LCD_H_RES,
            .v_res = BSP_LCD_V_RES,
            .hsync_pulse_width = 4,
            .hsync_back_porch = 8,
            .hsync_front_porch = 8,
            .vsync_pulse_width = 4,
            .vsync_back_porch = 8,
            .vsync_front_porch = 8,
            .flags.pclk_active_neg = 1,
        },
        .data_width = BSP_LCD_DATA_WIDTH,
        .bits_per_pixel = BSP_LCD_BPP,
        .num_fbs = num_fbs,
        .bounce_buffer_size_px = BSP_LCD_H_RES * BSP_LCD_BOUNCE_LINES,
        .sram_trans_align = 4,
        .psram_trans_align = 64,
        .hsync_gpio_num = BSP_LCD_GPIO_HSYNC,
        .vsync_gpio_num = BSP_LCD_GPIO_VSYNC,
        .de_gpio_num = BSP_LCD_GPIO_DE,
        .pclk_gpio_num = BSP_LCD_GPIO_PCLK,
        .disp_gpio_num = BSP_LCD_GPIO_DISP,
        .data_gpio_nums = {
            BSP_LCD_GPIO_DATA0,  BSP_LCD_GPIO_DATA1,  BSP_LCD_GPIO_DATA2,  BSP_LCD_GPIO_DATA3,
            BSP_LCD_GPIO_DATA4,  BSP_LCD_GPIO_DATA5,  BSP_LCD_GPIO_DATA6,  BSP_LCD_GPIO_DATA7,
            BSP_LCD_GPIO_DATA8,  BSP_LCD_GPIO_DATA9,  BSP_LCD_GPIO_DATA10, BSP_LCD_GPIO_DATA11,
            BSP_LCD_GPIO_DATA12, BSP_LCD_GPIO_DATA13, BSP_LCD_GPIO_DATA14, BSP_LCD_GPIO_DATA15,
        },
        .flags.fb_in_psram = 1,
    };

    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&panel_config, out), TAG, "rgb panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(*out), TAG, "panel init");
    return ESP_OK;
}

static esp_err_t touch_init(i2c_master_bus_handle_t bus, gt911_t *tp)
{
    /* The GT911 latches its I2C address from the INT level at the moment reset is
       released: INT low gives 0x5D, INT high gives 0x14. Both combinations are
       tried and the winner is confirmed by reading the product id, so this cannot
       silently attach to the wrong address. */
    const gpio_config_t int_cfg = {
        .pin_bit_mask = 1ULL << BSP_TOUCH_IRQ_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&int_cfg), TAG, "int gpio");

    static const uint8_t addrs[] = {0x5D, 0x14};
    for (int level = 0; level <= 1; level++) {
        gpio_set_level(BSP_TOUCH_IRQ_GPIO, level);

        ESP_RETURN_ON_ERROR(ch422g_set_exio(BSP_EXP_TOUCH_RST, false), TAG, "reset low");
        vTaskDelay(pdMS_TO_TICKS(15));
        ESP_RETURN_ON_ERROR(ch422g_set_exio(BSP_EXP_TOUCH_RST, true), TAG, "reset high");
        vTaskDelay(pdMS_TO_TICKS(120));

        for (size_t i = 0; i < sizeof(addrs); i++) {
            if (gt911_init(tp, bus, CH422G_I2C_FREQ_HZ, addrs[i]) == ESP_OK) {
                ESP_LOGI(TAG, "touch ready (INT=%d, addr 0x%02X)", level, addrs[i]);
                /* Release the IRQ line; the address is already latched. */
                gpio_set_direction(BSP_TOUCH_IRQ_GPIO, GPIO_MODE_INPUT);
                return ESP_OK;
            }
        }
    }

    gpio_set_direction(BSP_TOUCH_IRQ_GPIO, GPIO_MODE_INPUT);
    return ESP_ERR_NOT_FOUND;
}

static bool s_pressed_logged;

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    static int32_t last_x, last_y;
    static gt911_t *tp;

    if (tp == NULL) {
        tp = (gt911_t *)lv_indev_get_user_data(indev);
    }

    int32_t x = 0, y = 0;
    bool pressed = false;
    if (tp != NULL && gt911_poll(tp, &x, &y, &pressed) == ESP_OK && pressed) {
        last_x = x;
        last_y = y;
        data->state = LV_INDEV_STATE_PRESSED;
        /* Rate-limited so a drag does not flood the console. */
        static TickType_t last_log;
        const TickType_t now = xTaskGetTickCount();
        if ((now - last_log) > pdMS_TO_TICKS(400)) {
            ESP_LOGI(TAG, "touch %" PRId32 ",%" PRId32, x, y);
            last_log = now;
        }
        if (!s_pressed_logged) {
            s_pressed_logged = true;
            ESP_LOGI(TAG, "indev PRESSED at %" PRId32 ",%" PRId32, x, y);
        }
    } else {
        if (s_pressed_logged) {
            s_pressed_logged = false;
            ESP_LOGI(TAG, "indev RELEASED (last %" PRId32 ",%" PRId32 ")", last_x, last_y);
        }
        data->state = LV_INDEV_STATE_RELEASED;
    }
    data->point.x = last_x;
    data->point.y = last_y;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */
esp_err_t bsp_display_init(bsp_display_t *out)
{
    assert(out != NULL);
    memset(out, 0, sizeof(*out));

    i2c_master_bus_handle_t bus = NULL;
    ESP_RETURN_ON_ERROR(ch422g_init(&bus), TAG, "expander");

    /* Power and reset the panel before the RGB peripheral claims its pins. */
    ESP_RETURN_ON_ERROR(panel_power_and_reset(), TAG, "panel power");

    /* Two framebuffers at 768 KB each; ask the adapter how many it needs so the
       panel and the tear-avoiding renderer agree. */
    /* Triple partial: the tear-free mode the dashboard was verified with on this
       panel. Two full buffers leave the readback buffer half drawn. */
    const esp_lv_adapter_tear_avoid_mode_t tear_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_DOUBLE_FULL;
    const esp_lv_adapter_rotation_t rotation = ESP_LV_ADAPTER_ROTATE_0;
    const uint8_t num_fbs = esp_lv_adapter_get_required_frame_buffer_count(tear_mode, rotation);
    if (num_fbs == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(panel_init(&out->panel, num_fbs), TAG, "panel");
    s_panel = out->panel;
    ESP_LOGI(TAG, "RGB panel up: %dx%d, %u frame buffer(s) in PSRAM", BSP_LCD_H_RES, BSP_LCD_V_RES, num_fbs);
    /* Blank all framebuffers: uninitialised PSRAM shows as coloured noise along
       the bottom of the panel, where LVGL has nothing to draw over it yet. */
    bsp_display_clear(0x0882); /* #0E1116 */

    static gt911_t tp;
    if (touch_init(bus, &tp) != ESP_OK) {
        /* A dead touch panel must not stop the dashboard from rendering. */
        ESP_LOGW(TAG, "GT911 not responding; running without touch");
        out->touch_ok = false;
    } else {
        out->touch_ok = true;
    }

    esp_lv_adapter_config_t adapter_config = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_config.task_stack_size = 12 * 1024;
    /* Keep the LVGL stack in internal RAM: a PSRAM-backed stack is unreadable
       to the debugger and its saved context comes back as garbage on a halt. */
    adapter_config.stack_in_psram = false;
    ESP_RETURN_ON_ERROR(esp_lv_adapter_init(&adapter_config), TAG, "adapter init");

    esp_lv_adapter_display_config_t disp_config = ESP_LV_ADAPTER_DISPLAY_RGB_DEFAULT_CONFIG(
        out->panel, NULL, BSP_LCD_H_RES, BSP_LCD_V_RES, rotation);
    disp_config.profile.use_psram = true;
    disp_config.tear_avoid_mode = tear_mode;

    out->display = esp_lv_adapter_register_display(&disp_config);
    if (out->display == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (out->touch_ok) {
        out->indev = lv_indev_create();
        if (out->indev != NULL) {
            lv_indev_set_type(out->indev, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(out->indev, touch_read_cb);
            lv_indev_set_user_data(out->indev, &tp);
            lv_indev_set_display(out->indev, out->display);
        }
    }

    ESP_RETURN_ON_ERROR(esp_lv_adapter_start(), TAG, "adapter start");
    return ESP_OK;
}

esp_err_t bsp_display_backlight(bool on)
{
    ESP_RETURN_ON_ERROR(ch422g_backlight(on), TAG, "backlight");
    s_backlight_on = on;
    return ESP_OK;
}

bool bsp_display_backlight_state(void)
{
    return s_backlight_on;
}

void bsp_display_clear(uint16_t rgb565)
{
    if (s_panel == NULL) {
        return;
    }
    /* The panel owns 1..3 buffers depending on the tear mode; ask for the largest
       set that exists rather than assuming three. */
    void *fbs[3] = {0};
    int count = 3;
    for (; count >= 1; count--) {
        if (esp_lcd_rgb_panel_get_frame_buffer(s_panel, count, &fbs[0], &fbs[1], &fbs[2]) == ESP_OK) {
            break;
        }
    }
    if (count < 1) {
        return;
    }
    const size_t px = (size_t)BSP_LCD_H_RES * BSP_LCD_V_RES;
    for (int i = 0; i < count; i++) {
        if (fbs[i] == NULL) {
            continue;
        }
        uint16_t *p = (uint16_t *)fbs[i];
        for (size_t n = 0; n < px; n++) {
            p[n] = rgb565;
        }
    }
    ESP_LOGI(TAG, "cleared %d framebuffer(s) to 0x%04X", count, rgb565);
}

const void *bsp_display_fb(void)
{
    if (s_panel == NULL) {
        return NULL;
    }
    void *fb = NULL;
    if (esp_lcd_rgb_panel_get_frame_buffer(s_panel, 1, &fb) != ESP_OK) {
        return NULL;
    }
    return fb;
}

uint32_t bsp_display_fb_checksum(void)
{
    if (s_panel == NULL) {
        return 0;
    }
    void *fb = NULL;
    if (esp_lcd_rgb_panel_get_frame_buffer(s_panel, 1, &fb) != ESP_OK || fb == NULL) {
        return 0;
    }
    /* Sample a few thousand words: enough to tell a rendered frame from blank
       PSRAM without reading 1.5 MB over the console. */
    const volatile uint32_t *words = (const volatile uint32_t *)fb;
    uint32_t hash = 2166136261u;
    for (int i = 0; i < 4096; i++) {
        hash = (hash ^ words[i * 32]) * 16777619u;
    }
    return hash;
}

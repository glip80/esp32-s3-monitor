idf_component_register(
    SRCS
        "main.c"
        "metrics.c"
        "diag.c"
        "bsp/ch422g.c"
        "bsp/i2c_sweep.c"
        "bsp/touch_gt911.c"
        "bsp/bsp_display.c"
        "net/monitor_wifi.c"
        "net/monitor_remote.c"
        "net/weather.c"
        "net/ha_client.c"
        "net/http_service.c"
        "ui/ui_dashboard.c"
        "ui/ui_weather.c"
        "ui/ui_devices.c"
        "ui/ui_icons.c"
        "ui/lv_mem_psram.c"
    INCLUDE_DIRS "." "bsp" "net" "ui"
    REQUIRES
        driver
        esp_lcd
        esp_timer
        esp_wifi
        esp_netif
        nvs_flash
        esp_http_client
        mbedtls
        esp_http_server
        app_update
        bootloader_support
        json
        lvgl
        esp_lcd_touch
        esp_lcd_touch_gt911
        esp_lvgl_adapter
)

# lv_mem_psram.c implements LVGL's custom allocator. Only liblvgl references
# those symbols, and the linker scans libmain.a after liblvgl.a, so without an
# explicit undefined symbol the object would be dropped and the link fails.
target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--undefined=lv_mem_init")

idf_component_register(
    SRCS
        "main.c"
        "metrics.c"
        "mac_stats.c"
        "diag.c"
        "bsp/ch422g.c"
        "bsp/i2c_sweep.c"
        "bsp/touch_gt911.c"
        "bsp/bsp_display.c"
        "net/monitor_wifi.c"
        "net/monitor_remote.c"
        "net/mac_poll.c"
        "net/weather.c"
        "net/ha_client.c"
        "net/http_service.c"
        "ui/ui_dashboard.c"
        "ui/ui_mac.c"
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

# LVGL's allocator (ui/lv_mem_psram.c) is referenced from liblvgl, which the
# linker scans *before* libmain: without forcing the symbol the object is never
# pulled in and lv_mem_init/lv_malloc_core stay undefined. -u keeps it in.
# Only when the custom allocator is selected -- with the C-library one the
# symbol does not exist and the link would fail.
if(CONFIG_LV_USE_CUSTOM_MALLOC)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,-u,lv_mem_init")
endif()

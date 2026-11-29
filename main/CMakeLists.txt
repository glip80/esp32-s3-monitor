file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/generated)

# The board's TLS identity is generated, never committed: certs.sh reads the
# addresses from backend/.env and writes ca.crt, board.crt and board.key into
# net/certs/. `make build` runs it first (so those addresses are honoured), but
# bootstrap it here too so a bare `idf.py build` cannot silently fall back to an
# unauthenticated listener. Missing files are fatal, never a downgrade.
# IDF includes this file a second time in script mode to scan requirements;
# there CMAKE_SOURCE_DIR/CMAKE_CURRENT_SOURCE_DIR do not point at this project,
# while CMAKE_CURRENT_LIST_DIR always points at main/.
get_filename_component(MONITOR_PROJECT_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(MONITOR_CERT_DIR "${CMAKE_CURRENT_LIST_DIR}/net/certs")
if(NOT EXISTS "${MONITOR_CERT_DIR}/board.key")
    execute_process(
        COMMAND "${MONITOR_PROJECT_DIR}/tools/certs.sh"
        WORKING_DIRECTORY "${MONITOR_PROJECT_DIR}"
        RESULT_VARIABLE certs_result
        OUTPUT_VARIABLE certs_output
        ERROR_VARIABLE certs_error
    )
    if(NOT certs_result EQUAL 0)
        message(FATAL_ERROR "board certificate bootstrap failed (${certs_result}): ${certs_error}")
    endif()
endif()
foreach(cert ca.crt board.crt board.key)
    if(NOT EXISTS "${MONITOR_CERT_DIR}/${cert}")
        message(FATAL_ERROR
            "missing ${MONITOR_CERT_DIR}/${cert}: run tools/certs.sh; refusing to build without the board's TLS bundle")
    endif()
endforeach()

idf_component_register(
    SRCS
        "main.c"
        "metrics.c"
        "mac_stats.c"
        "metrics_view.c"
        "diag.c"
        "console.c"
        "console_line.c"
        "ota_switch.c"
        "bsp/ch422g.c"
        "bsp/i2c_sweep.c"
        "bsp/touch_gt911.c"
        "bsp/bsp_display.c"
        "bsp/audio_spectrum.c"
        "net/monitor_wifi.c"
        "net/wifi_creds.c"
        "net/app_creds.c"
        "net/monitor_remote.c"
        "net/mac_poll.c"
        "net/weather.c"
        "net/weather_text.c"
        "net/ha_client.c"
        "net/ai_sse.c"
        "net/ai_chat.c"
        "net/cam_client.c"
        "net/http_service.c"
        "ui/ui_dashboard.c"
        "ui/ui_sources.c"
        "ui/ui_mac.c"
        "ui/ui_weather.c"
        "ui/ui_devices.c"
        "ui/ui_cameras.c"
        "ui/ui_icons.c"
        "ui/ui_visual.c"
        "ui/ui_orb.c"
        "ui/ui_ai.c"
        "ui/lv_mem_psram.c"
    INCLUDE_DIRS "." "bsp" "net" "ui" "${CMAKE_BINARY_DIR}/generated"
    EMBED_TXTFILES
        "net/certs/ca.crt"
        "net/certs/board.crt"
        "net/certs/board.key"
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
        esp_https_server
        app_update
        bootloader_support
        json
        esp_new_jpeg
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

# The panel footer shows the build, not the release: monitor_version.h is
# rewritten from git on every build, so the number follows the commit that is
# being flashed. Runs as a target so a new commit does not need a reconfigure.
add_custom_target(monitor_version
    COMMAND ${CMAKE_COMMAND}
            -DREPO=${CMAKE_SOURCE_DIR}
            -DBASE=${PROJECT_VER}
            -DOUT=${CMAKE_BINARY_DIR}/generated/monitor_version.h
            -P ${CMAKE_SOURCE_DIR}/cmake/version.cmake
    BYPRODUCTS ${CMAKE_BINARY_DIR}/generated/monitor_version.h
    COMMENT "monitor_version.h from git")
add_dependencies(${COMPONENT_LIB} monitor_version)

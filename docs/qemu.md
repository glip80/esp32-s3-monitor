# Running the firmware in QEMU

Status: **planned, not wired up.** The host simulator in `sim/` covers UI work;
this document is the path for running the whole image without a board.

## What the emulator gives us

Espressif's QEMU fork (`esp-develop-9.2.2` and later) emulates an ESP32-S3 with:

| Peripheral | State | Why it matters here |
|---|---|---|
| Virtual RGB framebuffer | yes | an 800x480 panel is what the dashboard drives |
| Octal PSRAM | yes | the board is N32R16, and the UI keeps two 750 KiB frame buffers in PSRAM |
| Wi-Fi / Bluetooth | no | weather and Home Assistant cards stay empty |
| I2C | no | no CH422G expander, no GT911 touch |
| GPIO matrix / IOMUX | no | the RGB pin map is inert; the virtual panel replaces it |

The panel is reached through `espressif/esp_lcd_qemu_rgb`, which returns a normal
`esp_lcd_panel_handle_t`, so `esp_lvgl_adapter` can attach to it unchanged.
`idf.py qemu --graphics monitor` opens the framebuffer window.

## Why it is a second stage, not the first

- No input path: QEMU exposes no mouse or touch, so the card → detail chart flow
  can only be exercised by the firmware's own synthetic click
  (`CONFIG_MONITOR_UI_SELFTEST`, already implemented in `ui_dashboard.c`).
- No I2C: `ch422g.c` and `touch_gt911.c` cannot run, and the panel's VDD_EN and
  backlight live on the expander. The QEMU build must skip both.
- The loop is still a build + boot: 35–60 s per iteration against ~1 s for
  `make sim`.

Use it as an integration gate before flashing (task priorities, PSRAM pressure,
adapter locking, chart memory), not as the everyday loop.

## Wiring it up

1. Install the emulator, which IDF already knows about:

   ```sh
   source ~/.espressif/tools/activate_idf_v5.5.6.sh
   python "$IDF_PATH/tools/idf_tools.py" install qemu-xtensa
   ```

2. Add the panel driver as a conditional dependency in `main/idf_component.yml`:

   ```yaml
   espressif/esp_lcd_qemu_rgb:
     version: "^1"
     rules:
       - if: $CONFIG{MONITOR_QEMU}
   ```

3. `main/Kconfig.projbuild`: `config MONITOR_QEMU` (bool, default n, depends on
   `IDF_TARGET_ESP32S3`), documented as "run against the QEMU RGB framebuffer
   instead of the board".

4. `bsp_display.c`: under `#if CONFIG_MONITOR_QEMU`, create the panel with
   `esp_lcd_new_rgb_qemu()` and skip `ch422g_*` and `touch_gt911_*`. Keep the
   LVGL adapter path, the buffer sizes and the refresh mode identical, otherwise
   the run says nothing about the panel.

5. `main/main.c`: skip `monitor_wifi_start()` and `weather_start()` under the same
   flag (no Wi-Fi stack in the emulator); the UI already renders "no link".

6. A defaults overlay, so the emulator build never touches the board config:

   ```sh
   idf.py -B build-qemu -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.qemu" \
          -D SDKCONFIG=build-qemu/sdkconfig build
   idf.py -B build-qemu qemu --graphics monitor
   ```

   `sdkconfig.qemu` sets `CONFIG_MONITOR_QEMU=y`, keeps octal PSRAM and the
   existing partition table, and enables `CONFIG_MONITOR_UI_SELFTEST` so a card
   opens on its own.

7. Add `qemu` and `qemu-shot` targets to the root `Makefile` next to `sim`.

## Open questions

- Does `esp_lvgl_adapter` accept the virtual panel handle without the
  `esp_lcd_rgb_panel_*` calls it makes today (bounce buffers, restart-in-vsync)?
- Is the emulated octal PSRAM fast enough for the DOUBLE_FULL tear-avoid mode at
  16 MHz pixel clock, or does the frame drop to a crawl and hide real behaviour?
- `esp_lcd_qemu_rgb` supports RGB565 and ARGB8888 only; the board is RGB565, so
  that part is settled.

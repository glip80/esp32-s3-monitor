---
name: esp32-s3-touch-lcd-7c
description: Bring up and debug firmware on the Waveshare ESP32-S3-Touch-LCD-7C / 7C-BOX (7" 800x480 ST7262 RGB panel, GT911 touch, 16-bit IO expander at 0x24) with ESP-IDF. Use whenever an ESP32-S3 7-inch RGB board stays dark, the backlight never comes on, touch does not respond, the expander does not acknowledge, or a dashboard needs building/flashing on this hardware.
---

# ESP32-S3-Touch-LCD-7C bring-up

Everything here was verified on a real 7C-BOX, not copied from a datasheet.
The board looks like the plain `ESP32-S3-Touch-LCD-7` but is wired differently;
using that board's pinout produces a panel that initialises and stays dark.

## Hardware facts (measured)

| Item | Value |
|---|---|
| SoC | ESP32-S3 rev v0.2, 240 MHz, 16 MB PSRAM @ 80 MHz octal, 32 MB octal flash |
| Panel | 800x480 RGB565, ST7262, PCLK 16 MHz, HSYNC 46, VSYNC 3, DE 5, PCLK 7 |
| Data bits | R3–R7 = 1,2,42,41,40 · G2–G7 = 39,0,45,**9,8**,21 · B3–B7 = 14,38,18,17,10 |
| I2C | **SDA GPIO47, SCL GPIO48**, 100 kHz (400 kHz NACKs) |
| Expander | **16-bit IO extension at 0x24**, not CH422G, not PCA9554 |
| Touch | GT911, reset on expander IO1, IRQ on GPIO4 |
| Bench | USB-C "USB" socket = native USB-Serial-JTAG (`/dev/cu.usbmodem*`), no driver |
| Audio | ES8389 codec, ES7210 ADC, amp enable = EXIO3 (mute it at boot to avoid a pop) |

### Expander register map (the single biggest trap)

```
0x02  direction mask, 16-bit, TWO bytes (lo, hi), 1 = output
0x03  output states,  16-bit, TWO bytes (lo, hi)
0x04  input states
0x05  PWM
0x06  ADC
0x07  RTC interrupt
```

Pin map: IO0 LCD_RST (active low), IO1 CTP_RST, IO2 DISP/backlight (active
high), IO3 PA_CTRL, IO4 SD_CS, IO5 LCD_VDD_EN, IO6+ spare/header.

A PCA9554 (0x03 = config, 0x01 = output) writes everything into the wrong
registers and leaves all pins as **inputs** — the panel is then perfectly
initialised, the framebuffer fills, and the screen stays black. If the register
readback of `0x01` does not equal what you wrote but `0x02`/`0x03` do, you are
on the 16-bit map.

## Order of operations that works

1. `log_line_levels()` — SDA/SCL should float high before you claim the bus.
2. Create the I2C bus (internal pull-ups are enough), add device 0x24 @ 100 kHz.
3. Write `{0x02, 0xFF, 0xFF}` (all outputs), then the pin states to `0x03`.
4. Panel rail on (IO5), pulse LCD_RST (IO0) low→high, 120 ms settle.
5. `esp_lcd_new_rgb_panel` + `esp_lcd_panel_init`.
6. Clear **every** framebuffer to the background colour.
7. GT911: drive INT (GPIO4) low, pulse IO1 low→high, probe **0x5D then 0x14**
   and confirm by reading the product id at 0x8140 == "911".
8. Register the LVGL display, then `lv_obj_invalidate(screen)` once so the first
   frame paints all of it.
9. Backlight on (IO2) only after the first frame, so nobody sees PSRAM noise.

## Register reads need two transactions

`i2c_master_transmit_receive()` (repeated START) returns stale bytes on this
expander. Do `transmit(reg)` then `receive(buf)` as separate transactions, or
your register probe will report nonsense that changes between boots.

## LVGL + RGB specifics

- Use `espressif/esp_lvgl_adapter` (the manifest name `esp_lv_adapter` in
  Waveshare's demo does not exist; the header is still `esp_lv_adapter.h`).
- `TRIPLE_PARTIAL` (3 x 768 KB PSRAM buffers) works. Adding a 46 KB diagnostic
  buffer on top can make `panel framebuffer setup failed for tear mode 4`
  appear — it is memory pressure, not a timing bug. `DOUBLE_FULL` is lighter.
- LVGL only repaints invalidated areas: on a fresh framebuffer the untouched
  regions show uninitialised PSRAM as a coloured band. Clear the framebuffers
  **and** invalidate the screen once.
- `E (...) lcd_panel.rgb: esp_lcd_rgb_panel_get_frame_buffer(483): invalid frame
  buffer number` once per boot is **benign**: it is the deliberate 3→2→1 probe in
  the framebuffer clear, printed after the panel is already up. The display works;
  do not chase it as a fault.
- Full redraw before a screenshot: `lv_obj_invalidate(lv_screen_active());
  lv_refr_now(NULL);`

## Verify without looking at the panel

Dump a thumbnail of the framebuffer as base64 over the console and decode it —
this distinguishes "graphics broken" from "backlight off" in one boot:

```c
/* panel is RGB565; average 5x5 blocks into 160x96 RGB888, base64, print
   "THUMB-BEGIN 160 96" ... "THUMB <chunk>" ... "THUMB-END" */
```

`scripts/decode_thumb.py` turns the captured log into a PNG. Compare it with
`docs/baseline/base.v2.weather.png` in the project.

## Triage: panel is black

1. Log shows `RGB panel up` and a checksum that changes → graphics are fine,
   the fault is the backlight/power path.
2. Does `0x03` read back what you wrote? No → wrong expander map (see above).
3. Is IO2 (DISP) high in the latch? It is active high.
4. Is IO5 (LCD_VDD_EN) high? Panel rail off looks exactly like backlight off.
5. Try the DC 7–36 V input: a 7" backlight may exceed what a Mac USB port gives.
6. Only then suspect RGB timing. Wrong data-bit mapping (G5/G6 on 47/48 instead
   of 9/8) gives a *visible but wrong* image, not a black one.

## Build and flash

```sh
# EIM installs IDF outside ~/esp on macOS; activate with its script
source ~/.espressif/tools/activate_idf_v5.5.6.sh
idf.py build
idf.py -p /dev/cu.usbmodem31101 flash monitor
```

EIM needs Python 3.10–3.13; the macOS system Python 3.9 is rejected. Put
`/opt/homebrew/opt/python@3.12/libexec/bin` first on PATH for `eim install`.

## Wi-Fi / time

Station mode + SNTP with a POSIX TZ (`setenv("TZ", ...); tzset();` before
`esp_sntp_init()`), otherwise the clock renders UTC no matter the zone. If the
AP is 5 GHz-only the S3 cannot see it: the disconnect reason is **201
(NO_AP_FOUND)**, which looks identical to a typo — scan and print visible SSIDs
to tell them apart.

macOS hides the SSID from tools unless the terminal holds Location permission:
`system_profiler SPAirPortDataType` prints `<redacted>:` and
`networksetup -getairportnetwork en1` answers "not associated" on a Mac that is
plainly connected. Do not infer the network name from the host — ask for it, and
ask for the **2.4 GHz** name. A dual-band router normally presents the 5 GHz band
under a different SSID, and the Mac will be joined to that one, which the board
cannot see at all.

A POSIX TZ with a numeric name needs angle brackets on this newlib:
`<+02>-2<+03>,M3.4.4/26,M10.5.0` is correct for Israel; a bare `IST-2...` renders
two hours the wrong way.

## Adding a weather card (Open-Meteo, no key)

`https://api.open-meteo.com/v1/forecast?latitude=..&longitude=..&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m&daily=temperature_2m_max,temperature_2m_min&hourly=temperature_2m&forecast_hours=24&timezone=Asia%2FJerusalem`

`forecast_hours=24` returns exactly 24 points from now, so no index maths against
`hourly.time`. Weather codes are WMO: 0 clear, 2 partly, 3 overcast, 45/48 fog,
51-67 drizzle/rain, 71-86 snow, 95+ thunder.

Two things that bit here:

- The first poll runs before Wi-Fi has an address. Retry after ~15 s on failure
  instead of sleeping the full period, or the card stays empty for 15 minutes.
- HTTPS failed the handshake on this build (`ESP_ERR_HTTP_CONNECT`, status 0)
  even with `MBEDTLS_CERTIFICATE_BUNDLE=y`; the same URL over plain HTTP works.
  Either debug the bundle or accept HTTP for a public feed.

## Memory and task stack traps

- A synchronous full redraw (`lv_refr_now`) needs several KB of stack. Running it
  on the main task (~3.5 KB) panics and boot-loops the board — give it its own
  12 KB task.
- Internal RAM settles around **27 KiB free** with Wi-Fi + HTTP + LVGL running,
  and **21–23 KiB** once the Home Assistant poll, the weather poll and the AI chat
  client are started too (measured 2026-11-16). PSRAM is plentiful (13 MB), internal
  is not: each extra network task costs 2–4 KiB, so budget before adding one.
- `esp_http_client_get_errno()` must be read *before* `esp_http_client_cleanup()`.

## Reference

- Docs: https://docs.waveshare.com/ESP32-S3-Touch-LCD-7C-BOX
- Official examples (authoritative pins + expander driver):
  https://github.com/waveshareteam/ESP32-S3-Touch-LCD-7C
- Do not trust `ESP32-S3-Touch-LCD-7` resources for this board.

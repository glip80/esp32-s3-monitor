# Hermes Gadget on the 7C with a Dual-Firmware Switch — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Flash a Hermes Gadget firmware image for the Waveshare ESP32-S3-Touch-LCD-7C into the second OTA slot, switch between it and the dashboard at runtime, and roll back automatically when the gadget image fails to pair.

**Architecture:** The dashboard firmware stays the primary image in `ota_0`; a second firmware built from `Adolanium/hermes-gadget-sdk` v0.6.0 lives in `ota_1`. Both share this repo's `partitions.csv`. A console command on each image flips `otadata` to the other slot and reboots; ESP-IDF rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`) reverts to the dashboard when the gadget image never marks itself valid. The gadget talks to the existing Dockerized Hermes over one WebSocket at `ws://<mac-lan-ip>:8765/gadget`.

**Tech Stack:** ESP-IDF 5.5, C, LVGL 9.6 (dashboard), C++17 + `firmware/core` (gadget), ESP32-S3 RGB LCD, GT911 touch, TCA9554/PCA9554 expander, ES7210 mic, ES8389 speaker codec, Docker Hermes Agent 0.23.5 with gadget plugin 0.6.0.

**Spec:** the Design section below; `docs/ota.md` (partition layout and rollback); `main/bsp/board_config.h` and `main/bsp/bsp_display.c` (hardware truth).

## Design

- **Host:** the `hermes-agent` container already has gadget plugin `0.6.0` and Hermes `0.23.5`. Enable the platform, publish TCP 8765, pair the device.
- **Firmware home:** a separate checkout at `/Users/alex/projects/hermes-gadget-sdk`, pinned to release `v0.6.0`. Do not modify `firmware/core`.
- **Board profile:** `waveshare-esp32-s3-touch-lcd-7c`, built from the SDK's `crowpanel-5.0` profile (800×480 RGB + GT911). Display and touch are existing drivers; the 0x24 expander and ES8389 codec need port work.
- **Switch:** a serial-console command in the dashboard and an equivalent action/console command in the gadget image select the other OTA slot. No reflashing, no partition-table change.
- **Rollback:** the dashboard already marks itself valid after the UI starts. The gadget image marks itself valid only after the WebSocket connects and the device is paired; before that, a reset lets the bootloader return to the dashboard.
- **Out of scope:** porting dashboard features (cameras, HA, Mac metrics, weather, AI chat) into the gadget. This repo remains the reference.

## Global Constraints

- Hermes Agent floor: `>= 0.21.6`; deployed version is `0.23.5` in container `hermes-agent`.
- Gadget plugin and firmware must both be release `v0.6.0` (installed plugin reports `0.6.0`; latest SDK release is `v0.6.0`).
- Board: `Waveshare ESP32-S3-Touch-LCD-7C(-BOX)`, `CONFIG_IDF_TARGET="esp32s3"`, 32 MB octal flash, 16 MB octal PSRAM at 1.8 V.
- I2C: SDA GPIO47, SCL GPIO48; expander at `0x24`; GT911 at `0x5D` (fallback `0x14`).
- Panel: 800×480 RGB565, PCLK 16 MHz, data GPIOs 14,38,18,17,10,39,0,45,9,8,21,1,2,42,41,40.
- Timings: HSYNC 4/8/8, VSYNC 4/8/8, `pclk_active_neg = 1`, DE GPIO5, HSYNC GPIO46, VSYNC GPIO3, PCLK GPIO7.
- Expander outputs: 0 LCD_RST, 1 CTP_RST, 2 backlight, 3 PA_CTRL, 4 SD_CS, 5 LCD_VDD_EN.
- Partition table: `partitions.csv` unchanged — `ota_0` 0x20000/0x780000, `ota_1` 0x7a0000/0x780000, `otadata` 0xf000/0x2000, `storage` 0xf20000/0x10e0000.
- Transport: plain `ws://` on the home LAN, port 8765. The dashboard's `POST /update` is unauthenticated; never expose port 80.
- No pushes to remotes. Local commits only when the operator asks.
- Secrets stay in `sdkconfig`, `~/.hermes/.env`, or the container; never in this repo or the vault.

## Review Focus

- **Switching to an invalid or empty slot:** `esp_ota_set_boot_partition()` must reject it and the device must stay on the running image rather than boot a blank slot.
- **Gadget image hangs before pairing:** the bootloader rollback must still revert on the next reset; a gadget image that crashes before `app_main()` must not leave a dead panel.
- **Wi-Fi credentials across images:** the gadget image uses its own NVS namespace; it must join Wi-Fi without erasing the dashboard's `wifi_creds` namespace.
- **Panel timings and polarity on the 7C:** wrong `pclk_active_neg` or swapped data order shows a shifted or inverted panel; verify against `main/bsp/bsp_display.c:55-87`.
- **ES8389 register compatibility:** if the ES8388 driver is not compatible, failed codec init must not block boot, mic capture, or the display.

---

### Task 1: Publish the gadget port and enable the platform in Docker

**Files:**
- Modify: `/Users/alex/projects/hermes-agent/docker-compose-my.yml:10-12`
- Read: `/Users/alex/projects/hermes-agent/docker-compose-my.yml`

**Interfaces:**
- Consumes: running container `hermes-agent`, image `nousresearch/hermes-agent:latest`, env `HERMES_UID=501`, `HERMES_GID=20`.
- Produces: published `0.0.0.0:8765->8765/tcp`, `platforms.gadget.enabled: true`, reachable `ws://<mac-lan-ip>:8765/gadget`.

- [ ] **Step 1: Record the current container identity**

Run:
```bash
docker inspect hermes-agent --format '{{.Image}} {{.Config.Image}} {{range .Config.Env}}{{println .}}{{end}}' | grep -E '^sha256|HERMES_(UID|GID)'
docker image ls --digests nousresearch/hermes-agent:latest
```
Expected: the image digest and `HERMES_UID=501` / `HERMES_GID=20` are written down for rollback.

- [ ] **Step 2: Add the port mapping**

Add one line under the existing `ports:` block:
```yaml
      - "0.0.0.0:8765:8765"                  # Hermes Gadget WebSocket
```

- [ ] **Step 3: Recreate the container**

Run:
```bash
cd /Users/alex/projects/hermes-agent
HERMES_UID=501 HERMES_GID=20 docker compose -f docker-compose-my.yml up -d
```
Expected: `hermes-agent` is recreated; startup runs the `/opt/data` chown and takes about four minutes.

- [ ] **Step 4: Wait for health and clear a stale gateway socket**

Run from the host:
```bash
for i in $(seq 1 84); do curl -sf http://127.0.0.1:8642/health && break; sleep 5; done
ls -l ~/.hermes/gateway.sock
```
Expected: health returns `{"status":"ok"}`; if `gateway.sock` is stale (no listener, or mode `s????????`), remove it from the host only, then restart the container once. After it appears, run `chmod 600 ~/.hermes/gateway.sock` from the host.

- [ ] **Step 5: Verify no gateway socket crash loop**

Run:
```bash
grep -c "already in use" ~/.hermes/logs/errors.log || true
docker logs --tail 40 hermes-agent
```
Expected: no new `already in use` lines; gateway start is logged once.

- [ ] **Step 6: Enable the gadget platform**

Run:
```bash
docker exec hermes-agent hermes config set platforms.gadget.enabled true
docker exec hermes-agent hermes config set platforms.gadget.extra.host 0.0.0.0
docker exec hermes-agent hermes config set platforms.gadget.extra.port 8765
docker exec hermes-agent hermes gateway restart
```
Expected: the gateway restarts and `docker exec hermes-agent hermes gadget info` reports `platform enabled : True`.

- [ ] **Step 7: Verify the published port and the WebSocket upgrade**

Run:
```bash
docker port hermes-agent 8765
nc -z <mac-lan-ip> 8765
curl -i -s -N -H "Connection: Upgrade" -H "Upgrade: websocket" \
  -H "Sec-WebSocket-Version: 13" -H "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==" \
  "http://<mac-lan-ip>:8765/gadget" | head -5
```
Expected: `0.0.0.0:8765`; the upgrade returns `101` (or a protocol error, not connection refused).

- [ ] **Step 8: Commit**

This change lives in the `hermes-agent` repo; commit only if the operator asks. Otherwise leave it uncommitted and record the edited path.

---

### Task 2: Pin the SDK and create the 7C board skeleton

**Files:**
- Create: `/Users/alex/projects/hermes-gadget-sdk` (git clone, checkout `v0.6.0`)
- Create: `firmware/esp32/boards/ws-touch-lcd-7c/sdkconfig.defaults`
- Create: `firmware/esp32/boards/ws-touch-lcd-7c/board.json`
- Create: `partitions.csv` (copy of this repo's file) in the SDK project root
- Modify: `firmware/esp32/platformio.ini` (add `[env:ws-touch-lcd-7c]`, 32 MB flash)
- Modify: `firmware/esp32/main/Kconfig.projbuild` (add `HG_BOARD_WS_TOUCH_LCD_7C`)
- Modify: `firmware/esp32/main/board.cpp` (add `#elif CONFIG_HG_BOARD_WS_TOUCH_LCD_7C` block)
- Modify: `firmware/esp32/main/board.hpp` (add board tag/name constant if the file enumerates them)
- Modify: `python/hermes_gadget/sim/runner.py` (`BOARDS` entry, 800×480 landscape)
- Read: `firmware/esp32/main/board.cpp` (`CONFIG_HG_BOARD_CROWPANEL_50` block), `firmware/esp32/boards/crowpanel-5.0/sdkconfig.defaults`

**Interfaces:**
- Consumes: SDK v0.6.0 tree, this repo's `main/bsp/board_config.h` and `partitions.csv`.
- Produces: `BoardConfig make()` for the 7C with `lcd.bus.type = LcdBus::Type::Rgb`, `touch.controller = TouchController::Gt911`, `codec.mic = MicCodec::Es7210`; a buildable S3 profile selected by `CONFIG_HG_BOARD_WS_TOUCH_LCD_7C=y`.

- [ ] **Step 1: Clone and pin the SDK**

Run:
```bash
git clone https://github.com/Adolanium/hermes-gadget-sdk /Users/alex/projects/hermes-gadget-sdk
cd /Users/alex/projects/hermes-gadget-sdk
git checkout v0.6.0
git status --short
```
Expected: clean checkout at tag `v0.6.0`.

- [ ] **Step 2: Copy the partition table**

Run:
```bash
cp /Users/alex/projects/esp32-s3-monitor/partitions.csv \
   /Users/alex/projects/hermes-gadget-sdk/partitions.csv
```
Expected: identical bytes (`cmp` returns 0).

- [ ] **Step 3: Add the Kconfig choice**

Insert after the CrowPanel 5.0 entry:
```kconfig
config HG_BOARD_WS_TOUCH_LCD_7C
    bool "Waveshare ESP32-S3-Touch-LCD-7C (800x480 RGB, GT911, ES7210, ES8389)"
```

- [ ] **Step 4: Add the board defaults**

`firmware/esp32/boards/ws-touch-lcd-7c/sdkconfig.defaults` must set:
```text
CONFIG_IDF_TARGET="esp32s3"
CONFIG_ESPTOOLPY_OCT_FLASH=y
CONFIG_ESPTOOLPY_FLASHMODE_OPI=y
CONFIG_ESPTOOLPY_FLASH_SAMPLE_MODE_DTR=y
CONFIG_ESPTOOLPY_FLASHFREQ_80M=y
CONFIG_ESPTOOLPY_FLASHSIZE_32MB=y
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_SPIRAM_XIP_FROM_PSRAM=y
CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y
CONFIG_HG_BOARD_WS_TOUCH_LCD_7C=y
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"
CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y
CONFIG_LWIP_TCP_WND_DEFAULT=32768
CONFIG_LWIP_TCP_SND_BUF_DEFAULT=32768
CONFIG_LWIP_TCP_RECVMBOX_SIZE=32
CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y
```

- [ ] **Step 5: Add the `make()` block**

In `board.cpp`, add `#elif CONFIG_HG_BOARD_WS_TOUCH_LCD_7C` and return a `BoardConfig` modeled on `CONFIG_HG_BOARD_CROWPANEL_50` with: `name = "ws-touch-lcd-7c"`, `lcd.width = 800`, `lcd.height = 480`, `lcd.bus.type = LcdBus::Type::Rgb`, `lcd.rgb.controller = RgbController::Ili6122`, `lcd.rgb.pclk_hz = 16000000`, timings `4/8/8` both axes, `lcd.rgb.data[16]` set to the GPIO list from Global Constraints, `touch.controller = TouchController::Gt911`, `touch.width = 800`, `touch.height = 480`, `touch.ppi = 114`, and `codec.enabled = false`.
Expected: `make` compiles with `CONFIG_HG_BOARD_WS_TOUCH_LCD_7C=y`. Tasks 5 and 6 set `codec.enabled = true` and fill the codec fields.

- [ ] **Step 6: Add `board.json` and the simulator entry**

`board.json`:
```json
{"title": "Waveshare ESP32-S3-Touch-LCD-7C", "summary": "7-inch 800x480 RGB panel with GT911 touch and ES7210/ES8389 audio.", "docs": "docs/hardware.md#waveshare-esp32-s3-touch-lcd-7c"}
```
In `runner.py`, add an 800×480 landscape profile with touch, mic and speaker enabled.

- [ ] **Step 7: Add the PlatformIO env and build the profile**

Append to `firmware/esp32/platformio.ini` (no dots in env names) so CI discovers the board:
```ini
[env:ws-touch-lcd-7c]
board = esp32-s3-devkitc-1
board_build.flash_size = 32MB
board_upload.flash_size = 32MB
board_build.cmake_extra_args =
    -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/ws-touch-lcd-7c/sdkconfig.defaults"
```
Build locally with the installed ESP-IDF 5.5.6 (PlatformIO is not installed on this Mac):
```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh
cd /Users/alex/projects/hermes-gadget-sdk/firmware/esp32
idf.py -B build-7c -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/ws-touch-lcd-7c/sdkconfig.defaults" set-target esp32s3 build
python tools/check_size.py --app build-7c/hermes_gadget.bin --partitions build-7c/partition_table/partition-table.bin
```
Expected: build succeeds; `build-7c/hermes_gadget.bin` exists; `check_config.py` ran during configure and `check_size.py` passes.

- [ ] **Step 8: Commit the board skeleton**

```bash
cd /Users/alex/projects/hermes-gadget-sdk
git add firmware/esp32/main/Kconfig.projbuild firmware/esp32/main/board.cpp firmware/esp32/main/board.hpp \
        firmware/esp32/platformio.ini firmware/esp32/boards/ws-touch-lcd-7c \
        python/hermes_gadget/sim/runner.py partitions.csv
git commit -m "feat: add Waveshare ESP32-S3-Touch-LCD-7C board skeleton"
```

---

### Task 3: Bring up the 800×480 RGB panel

**Files:**
- Create: `firmware/esp32/main/port_expander.h`
- Create: `firmware/esp32/main/port_expander.cpp`
- Modify: `firmware/esp32/main/port_rgb.cpp` (only if the 7C needs a new controller/table or `swap_red_blue`)
- Modify: `firmware/esp32/main/board.cpp:CONFIG_HG_BOARD_WS_TOUCH_LCD_7C` block
- Test: on-device `diag` / serial boot log; simulator screenshot at 800×480

**Interfaces:**
- Consumes: `hg::Display::info()`, `flush(y0, y1)`, `set_backlight(percent)`.
- Produces: `RgbDisplay::begin(cfg, i2c_bus) == true`; a stable 800×480 image with correct colours and orientation.

- [ ] **Step 1: Compare the 7C timings with the driver**

Read `main/bsp/bsp_display.c:55-87` and `firmware/esp32/main/port_rgb.cpp`. Record whether the driver already sets `pclk_active_neg`, `fb_in_psram`, `bounce_buffer_size_px`, and `num_fbs`.
Expected: a short written gap list; only missing fields are added.

- [ ] **Step 2: Add the expander power/reset sequence**

Create `firmware/esp32/main/port_expander.h` with:
```cpp
namespace hgp {
bool expander_begin(i2c_master_bus_handle_t bus, uint8_t addr);  // 0x24
bool expander_write(uint8_t bit, bool level);                     // shadow latch, EXIO0..5
}
```
Implement in `firmware/esp32/main/port_expander.cpp`, porting the shadow-latch and direction-register logic from `/Users/alex/projects/esp32-s3-monitor/main/bsp/ch422g.c` (registers `0x02` direction, `0x03` output). Call it from the 7C board block: drive EXIO5 high, wait 20 ms, pulse EXIO0 low 20 ms then high 20 ms, wait 120 ms before `esp_lcd_new_rgb_panel()`.
Expected: the panel powers on before the RGB peripheral starts; a second call does not glitch EXIO2/EXIO3.

- [ ] **Step 3: Flash and check the boot log**

Run:
```bash
source ~/.espressif/tools/activate_idf_v5.5.6.sh && idf.py -B build-7c -p <port> flash monitor
```
Expected: `esp_lcd_new_rgb_panel` succeeds, no `panel init` error, and the SDK logo/status screen appears.

- [ ] **Step 4: Check colours and orientation**

Expected: white text on dark background; red and blue channels not swapped; no shifted image. If swapped, set `lcd.rgb.swap_red_blue`; if rotated, adjust `madctl`/`swap_xy`.

- [ ] **Step 5: Verify the simulator layout**

Run:
```bash
hermes-gadget sim --board sim-800x480-landscape
```
Expected: text scale 4, mascot visible, no clipping; save a screenshot.

- [ ] **Step 6: Commit**

```bash
git add firmware/esp32/main/board.cpp firmware/esp32/main/port_rgb.cpp
git commit -m "feat: bring up the 7C 800x480 RGB panel"
```

---

### Task 4: GT911 touch and the 0x24 expander

**Files:**
- Modify: `firmware/esp32/main/board.cpp:CONFIG_HG_BOARD_WS_TOUCH_LCD_7C` block
- Modify: `firmware/esp32/main/port_touch.cpp` (only if the GT911 probe path lacks the 0x24 reset hook)
- Read: `main/bsp/touch_gt911.c` (reset sequence and product-id check)

**Interfaces:**
- Consumes: `TouchController::Gt911`, `TouchGestures`.
- Produces: touches reach `App::on_button(Talk/Cancel/...)`; a tap answers a choice; a swipe down cancels.

- [ ] **Step 1: Wire the GT911 reset through EXIO1**

Call `expander_write(1, false)` (EXIO1) for 20 ms, then high, then release CTP_RST after the panel is up; probe `0x5D` then `0x14`; confirm product id `911`.
Expected: `port_touch.cpp` logs the detected address once.

- [ ] **Step 2: Set touch geometry and PPI**

Set `touch.width = 800`, `touch.height = 480`, `touch.ppi = 114`. The SDK converts this with `set_touch_px((70 * ppi + 253) / 254)`, so a profile-grid cell should come out about 314 px tall (≈7 mm). If it does not, correct `ppi` until the measured cell is 6.5–7.5 mm.
Expected: profile-grid cells are about 7 mm tall; no double-tap-to-wake needed.

- [ ] **Step 3: Flash and exercise gestures**

Expected: hold-to-talk starts a recording; a tap on a card dismisses it; a swipe down sends Cancel.

- [ ] **Step 4: Commit**

```bash
git add firmware/esp32/main/board.cpp firmware/esp32/main/port_touch.cpp
git commit -m "feat: add GT911 touch and expander reset for the 7C"
```

---

### Task 5: ES7210 microphone

**Files:**
- Modify: `firmware/esp32/main/board.cpp:CONFIG_HG_BOARD_WS_TOUCH_LCD_7C` block (`codec.mic`, I2S pins, gain)
- Read: `firmware/esp32/main/port_codec.cpp` (ES7210 reference)

**Interfaces:**
- Consumes: `CodecAudio`, `CodecMic`, `MicCodec::Es7210`.
- Produces: `App::on_mic_samples()` receives 16 kHz PCM16 chunks; the settings menu's microphone level moves.

- [ ] **Step 1: Confirm the 7C I2S pins and mic count**

Read the Waveshare 7C schematic or wiki pin table and record the six I2S signals (BCLK, LRCLK, MCLK, DIN, DOUT, and the codec I2C address) in a comment in the 7C `make()` block. Set `codec.i2s_*` and `codec.es7210_mics` from that table (mono for this panel unless the schematic shows two ADC inputs).
Expected: one documented pin set in the board block, each line citing its source.

- [ ] **Step 2: Enable the codec and set gain**

Set `codec.enabled = true`, `codec.mic = MicCodec::Es7210`, `codec.mic_gain_db` from the ES7210 reference, `codec.vad_min_rms` after a quiet-room measurement.
Expected: the settings menu shows a live level; `diag` reports mic frames.

- [ ] **Step 3: Verify a spoken utterance reaches Hermes**

Expected: hold TALK, speak, release; Hermes logs a VOICE `MessageEvent` and echoes the transcript.

- [ ] **Step 4: Commit**

```bash
git add firmware/esp32/main/board.cpp
git commit -m "feat: enable the ES7210 microphone on the 7C"
```

---

### Task 6: ES8389 speaker codec

**Files:**
- Modify: `firmware/esp32/main/board.hpp` (add `SpeakerCodec::Es8389`)
- Modify: `firmware/esp32/main/port_codec.cpp` (add the ES8389 branch)
- Modify: `firmware/esp32/main/board.cpp` (select `SpeakerCodec::Es8389`, PA on EXIO3)
- Test: on-device speaker tone; `hermes gadget speak` playback

**Interfaces:**
- Consumes: `CodecSpeaker`, `AudioOut::begin/write/end/abort/busy`.
- Produces: spoken replies and `gadget_play` audio from the 7C speaker; the amp enabled on EXIO3.

- [ ] **Step 1: Test ES8388 compatibility**

Temporarily select `SpeakerCodec::Es8388` with the 7C codec I2C address and the Task 5 I2S pins, then play a 1 kHz tone.
Decision rule: if audio is audible, the ES8388 driver is compatible — rename the enum value to `Es8389`, keep `es8388_codec_new`, and record the compatibility in `docs/hardware.md`. If `es8388_codec_new` returns an error or the tone is silent, record the error code and proceed to Step 2.

- [ ] **Step 2: Implement the ES8389 branch**

If not compatible, add `SpeakerCodec::Es8389` and build the codec on `audio_codec_new_i2c_ctrl()` with the ES8389 register init, sample-rate/I2S config, volume and PA enable; disable the amp on `abort()`.
Expected: `CodecSpeaker::begin(rate)` returns true and `write()` accepts 20 ms frames without blocking.

- [ ] **Step 3: Verify a spoken reply**

Expected: `hermes gadget speak "test"` plays from the speaker; holding CANCEL stops it.

- [ ] **Step 4: Commit**

```bash
git add firmware/esp32/main/board.hpp firmware/esp32/main/port_codec.cpp firmware/esp32/main/board.cpp
git commit -m "feat: add the ES8389 speaker codec for the 7C"
```

---

### Task 7: Dual-image switch and rollback

**Files:**
- Create: `/Users/alex/projects/esp32-s3-monitor/main/ota_switch.h`
- Create: `/Users/alex/projects/esp32-s3-monitor/main/ota_switch.c`
- Create: `/Users/alex/projects/esp32-s3-monitor/sim/tests/ota_switch_test.c`
- Modify: `/Users/alex/projects/esp32-s3-monitor/sim/Makefile`
- Modify: `/Users/alex/projects/esp32-s3-monitor/main/console.c` (add `switch`)
- Modify: `/Users/alex/projects/esp32-s3-monitor/main/net/http_service.c` (optional `POST /switch`)
- Modify: `/Users/alex/projects/hermes-gadget-sdk/firmware/esp32/main/main.cpp` (gadget `switch` action + mark-valid)
- Modify: `/Users/alex/projects/hermes-gadget-sdk/firmware/esp32/main/board.cpp` (register the action)

**Interfaces:**
- Consumes: `esp_ota_get_running_partition()`, `esp_ota_get_boot_partition()`, `esp_ota_set_boot_partition()`, `esp_ota_mark_app_valid_cancel_rollback()`, `esp_restart()`.
- Produces: `int ota_other_slot(int running_slot)` in `main/ota_switch.h`; console command `switch`; gadget action `firmware.switch`; boot log line `OTA image marked valid` once paired.

- [ ] **Step 1: Write the failing test for slot selection**

Create `sim/tests/ota_switch_test.c`:
```c
#include <assert.h>
#include "ota_switch.h"

int main(void) {
    assert(ota_other_slot(0) == 1);
    assert(ota_other_slot(1) == 0);
    assert(ota_other_slot(2) == -1);
    return 0;
}
```
Add it to `sim/Makefile` as `$(BUILD)/ota_switch_test: tests/ota_switch_test.c ../main/ota_switch.c ../main/ota_switch.h` and include it in the `console-test` target's run list.
Expected: `make -C sim console-test` fails because `ota_switch.h` does not exist.

- [ ] **Step 2: Implement the helper and the dashboard command**

Create `main/ota_switch.h` with `int ota_other_slot(int running_slot);` and `main/ota_switch.c` mapping `0 -> 1`, `1 -> 0`, otherwise `-1`.
In `console.c`, add `switch`: map the running OTA slot to `ota_0`/`ota_1`, find it with `esp_partition_find_first(ESP_PARTITION_TYPE_APP, subtype, NULL)`, call `esp_ota_set_boot_partition(target)`, print `switching to ota_X`, then `esp_restart()`.
Expected: `make test` passes; a serial `switch` with an empty target prints an error and does not reboot.

- [ ] **Step 3: Add the gadget switch action**

Register `firmware.switch` before `app.begin()`; the handler calls the same helper, returns `{"slot":"ota_0"}`, and schedules `esp_restart()` after the result is sent.
Expected: `gadget_action name=firmware.switch` returns the target slot, then the device reboots into it.

- [ ] **Step 4: Mark the gadget image valid only after pairing**

In the gadget `main.cpp`, poll the app state and call `esp_ota_mark_app_valid_cancel_rollback()` once when the device is online and paired. Log `OTA image marked valid`.
Expected: before pairing, `esp_ota_get_state_partition()` reports `ESP_OTA_IMG_PENDING_VERIFY`; after pairing it reports `ESP_OTA_IMG_VALID`.

- [ ] **Step 5: Flash the gadget image into `ota_1`**

From dashboard mode, push the **app-only** image (the SDK build's application binary, never the merged/full-flash image):
```bash
curl --data-binary @build-7c/hermes_gadget.bin http://<board-ip>/update
```
Confirm the file is an app image (its first bytes start with the ESP-IDF app descriptor `0xE9`), not a merged flash image.
Expected: the dashboard writes `ota_1`, sets it as boot, and reboots into the gadget. Never push the merged/full-flash image.

- [ ] **Step 6: Verify the switch back**

On the gadget, run `switch` (serial or `gadget_action`).
Expected: reboots into the dashboard; `GET /api/metrics` reports `"partition":"ota_0"`.

- [ ] **Step 7: Commit both repos**

```bash
git -C /Users/alex/projects/esp32-s3-monitor add main/console.c main/net/http_service.c
git -C /Users/alex/projects/esp32-s3-monitor commit -m "feat: switch OTA slot from the console"
git -C /Users/alex/projects/hermes-gadget-sdk add firmware/esp32/main/main.cpp firmware/esp32/main/board.cpp
git -C /Users/alex/projects/hermes-gadget-sdk commit -m "feat: add firmware switch action and pairing-gated mark-valid"
```

---

### Task 8: Pair, verify, and document

**Files:**
- Modify: `/Users/alex/projects/esp32-s3-monitor/docs/ota.md` (record the dual-image switch)
- Modify: `/Users/alex/projects/hermes-gadget-sdk/docs/hardware.md` (7C wiring)
- Create: `/Users/alex/projects/obsidian-docker/vault/Projects/esp32-s3-monitor.md` update (durable commands/gotchas)

**Interfaces:**
- Consumes: all prior tasks.
- Produces: a paired device, a passing end-to-end check, and documentation that a fresh operator can follow.

- [ ] **Step 1: Pair the device**

Run:
```bash
docker exec hermes-agent hermes gadget pair
```
Expected: the device shows a code, the command approves it, and the device reaches Ready.

- [ ] **Step 2: Exercise the gadget tools**

Expected: `gadget_display` shows a card; `gadget_ask` returns the tapped option; `gadget_speak` plays audio; `gadget_action name=firmware.switch` is listed.

- [ ] **Step 3: Test rollback with a deliberately broken image**

Build a gadget image that calls `abort()` before pairing, push it over OTA, and let the bootloader reset.
Expected: the boot log shows `Rollback`; the device returns to the dashboard slot.

- [ ] **Step 4: Test the manual switch and power cycle**

Expected: `switch` from each image boots the other; a power cycle keeps the last selection.

- [ ] **Step 5: Write the documentation**

Add to `docs/ota.md`: the two-image model, the `switch` command, the rollback rule, and the warning that only app images go to `/update`. Add the 7C wiring and codec notes to the SDK's `docs/hardware.md`.
Expected: a fresh operator can repeat the switch and rollback without reading this plan.

- [ ] **Step 6: Commit**

```bash
git -C /Users/alex/projects/esp32-s3-monitor add docs/ota.md
git -C /Users/alex/projects/esp32-s3-monitor commit -m "docs: record the dual-image switch and rollback"
git -C /Users/alex/projects/hermes-gadget-sdk add docs/hardware.md
git -C /Users/alex/projects/hermes-gadget-sdk commit -m "docs: describe the 7C board and audio path"
```

## Execution rulings

These rulings were made during the SDD run and lived only in the git-ignored
ledger at `.superpowers/sdd/2026-11-29-hermes-gadget-7c-dual-firmware/progress.md`.
They are copied here so a fresh clone keeps them. The ledger itself is unchanged.

### Execution layout

Execute in place across three checkouts (`esp32-s3-monitor`, `hermes-agent`, and
a new `hermes-gadget-sdk` clone). One worktree cannot hold a cross-repo plan, and
Tasks 3–8 need the physical board and the Docker host. Cost if wrong: edits land
on `main` in two repos; recoverable with `git revert`.

### Hardware and flashing boundaries

- Tasks 3–8 end at a hardware or container checkpoint the operator performs. The
  implementer writes code and host-side scripts; the operator flashes, pairs, and
  confirms serial output.
- For Tasks 3–6, do **not** flash by USB: `idf.py flash` rewrites the bootloader
  and partition table across both slots and would destroy the resident dashboard.
  Implementers build and simulate only. The gadget app image is pushed into
  `ota_1` through the dashboard's `POST /update` in Task 7.
- On-device display, touch, mic and speaker checks are operator hardware steps,
  recorded in each task report. Agents run neither USB flashing nor OTA pushes.

### Parked: IDF 5.5.6 vs 6.1 mbedtls test mismatch

`test_every_board_trusts_a_chain_at_any_bundled_root` is red because the 7C
defaults disable `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CROSS_SIGNED_VERIFY`, which
IDF 5.5.6 does not define while the SDK targets IDF 6.1. The finding is real but
caused by the plan-mandated 5.5.6 toolchain; fixing it requires changes to SDK
tooling/Kconfig outside this plan. Parked for final review and for an upstream
build with IDF 6.1. Related deferred minor: the cross-signed verify `is not set`
line is inert on 5.5.6 but relevant after an upgrade.

### Deferred SDK minors

Carried from the ledger; none is fixed by this plan.

- Task 2: I2C 400 kHz vs the reference 100 kHz for expander/GT911 behind the
  ribbon; simulator `BOARDS` entry only `py_compile`-checked, not imported at
  runtime.
- Task 3: expander register map needs a hardware sanity check; backlight is
  binary on the 7C; ready-screen screenshot not reached; shadow-latch not
  unit-tested; duplicate `expander_write` name in two namespaces; CTP_RST is a
  no-op if RGB init fails.
- Task 4: duplicate address log; `0x14` chosen when both addresses answer;
  string-based source guard; 400 kHz bus vs 100 kHz device comment; arithmetic
  typo in the report.
- Task 5: redundant `vad_min_rms = 500` reassertion.
- Task 6: PA missing when `expander_begin` fails; mutex leak on the error path;
  ES8389 address/mute assumptions; audible checks not run.
- Task 7: SDK source guard hard-fails without a sibling dashboard checkout
  instead of skipping; SDK `xTaskCreate` return ignored; `ota_confirm_attempted`
  set before the mark succeeds; inaccurate "both partitions carry this firmware"
  comment; RED evidence wording. (The Task 7 `sim/Makefile` `console-test` minor
  was a dashboard item and is fixed in this final-review wave.)

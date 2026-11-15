# Architecture — esp32-s3-monitor

A wall-mounted instrument panel for a Waveshare **ESP32-S3-Touch-LCD-7C**: an
800×480 RGB panel with a GT911 touch controller, a 16-bit I²C expander and no
host link. The board samples its own health, fetches a weather forecast and the
active half of a Home Assistant house over Wi-Fi, and serves a small HTTP page
and JSON API for OTA updates.

This file is the codebase map: the system boundary, the runtime tasks, the
functional areas, the five flows that matter, the memory and locking model, and
where to change what. It is generated from the GitNexus knowledge graph and
verified against the source; see [Provenance](#provenance).

## Provenance

| | |
|---|---|
| Repository | `esp32-s3-monitor` (`/Users/alex/projects/esp32-s3-monitor`) |
| Tree mapped | branch `feat/host-sim`, commit `5d6d150` (2026-11-15) |
| Graph index | refreshed 2026-11-15 19:00 · **73 files, 715 symbols, 1,259 edges, 30 communities, 44 processes** |
| Graph reads | `gitnexus://repo/esp32-s3-monitor/context` plus targeted Cypher traces via the GitNexus CLI (the MCP server bound in this session was on an older storage version, so its `clusters`/`processes` resources were empty) |
| Source checks | every flow below was re-read in `main/` and `sim/`; the graph's C process extraction is partial, so the flows are source-verified |
| Refresh | `node .gitnexus/run.cjs analyze .` (CLI 1.6.12; the `--index-only` flag in `AGENTS.md` does not exist in this version — use `--skip-agents-md --skip-skills` to keep the tree clean) |

The graph's communities are directory-derived (`Ui`, `Bsp`, `Net`, `Sim`,
`Main`, `Scripts`), not semantic, so the functional areas below are named from
the source. The graph traces that were sampled still line up with the flows:

| Graph process | Steps | Files |
|---|---|---|
| `Ui_dashboard_create → Build_page` | `ui_dashboard_create` → `build_screen` → `build_page` | `main/ui/ui_dashboard.c` |
| `On_refresh_timer → Format_value` | `on_refresh_timer` → `update_cards` → `format_value` | `main/ui/ui_dashboard.c` |
| `Weather_task → Number_at` | `weather_task` → `parse_into` → `number_at` | `main/net/weather.c` |
| `Ha_task → Kind_rank` | `ha_task` → `parse_states` → `sort_devices` → `kind_rank` | `main/net/ha_client.c` |
| `Api_metrics_get → Put` | `api_metrics_get` → `put_metric` → `put` | `main/net/http_service.c` |

## 1. Purpose and constraints

- **A fixed instrument face, not a scrollable app.** The dashboard is a fixed
  3×2 card grid on an 800×480 panel; only the devices list scrolls vertically
  when the house has more active entities than fit. The layout lives in
  `main/ui/ui_theme.h` and is shared by the firmware and the host simulator
  through `main/bsp/board_geometry.h`.
- **Internal RAM is the scarce pool.** After Wi-Fi and LVGL come up the board
  has roughly 27–30 KiB of internal RAM and ~13 MB of PSRAM. Everything large —
  frame buffers, LVGL widgets, Home Assistant bodies and cJSON nodes — must be
  placed deliberately; see [Memory model](#8-memory-model).
- **No host link.** The USB sockets carry the console only. All data arrives
  over Wi-Fi; the board is a client, not a USB peripheral.
- **Optional feeds must not take the panel down.** No Wi-Fi, no weather, no HA
  token and even a failed display are supported degradations, not boot failures
  (`main/main.c`). A failed image update rolls back via the OTA bootloader.

## 2. System context

```mermaid
flowchart LR
    subgraph LAN["Home LAN"]
        HA["Home Assistant<br/>/api/states"]
        OM["Open-Meteo<br/>forecast API"]
        REMOTE["Remote JSON endpoint<br/>(optional)"]
        OPS["Operator browser"]
    end

    BOARD["ESP32-S3 panel<br/>800x480 + GT911"]
    CONSOLE["USB serial console<br/>logs, panic, THUMB dump"]

    BOARD -->|"GET /api/states + Bearer"| HA
    BOARD -->|"GET forecast (plain HTTP)"| OM
    BOARD -->|"GET, numeric key"| REMOTE
    OPS -->|"GET / and /api/metrics"| BOARD
    OPS -->|"POST /update, .bin"| BOARD
    BOARD -->|"log lines"| CONSOLE
```

The board is both a client (weather, Home Assistant, optional remote JSON) and a
server (dashboard page, `/api/metrics`, OTA `/update`). None of the HTTP
endpoints on the board require authentication; the design assumes a trusted LAN
and documents that in `README.md` and `docs/ota.md`.

## 3. Runtime architecture

### Tasks

| Task | Created in | Stack | Prio | Cadence | Writes |
|---|---|---|---|---|---|
| `metrics` | `main/metrics.c` | 4096 | 4 | 1 s (`vTaskDelayUntil`) | `monitor_snapshot_t` under the metrics mutex |
| `weather` | `main/net/weather.c` | 8192 | 3 | 900 s; 15 s retry; 5 s first delay | `weather_data_t` under the weather mutex |
| `ha_poll` | `main/net/ha_client.c` | 8192 | 3 | 30 s; 10 s retry; 6 s first delay | `ha_device_t[]` + `last_ok` under the HA mutex |
| `remote` | `main/net/monitor_remote.c` | 4096 | 3 | 5 s | `METRIC_REMOTE` through `monitor_metrics_set_remote()` |
| `httpd` | `main/net/http_service.c` | 8192 | IDF-managed | request-driven | reads metrics; OTA writes flash |
| `LVGL` | `esp_lvgl_adapter` | 12 KiB, **PSRAM stack** | adapter | 15 ms refresh period; UI timer 500 ms | widgets and styles on the LVGL heap |
| `ota_reboot` | `main/net/http_service.c` | 3072 | 5 | one-shot, 1.5 s | none |
| `diag_dump` (opt.) | `main/main.c` | 12288 | 2 | one-shot, 30 s | console (THUMB base64) |
| `main` | ESP-IDF | ~3.5 KiB | 1 | 30 s log loop | logs |

ESP-IDF's own Wi-Fi, event-loop, lwIP, timer and HTTP-server tasks are not
listed; they are created by the framework. `MONITOR_SAMPLE_PERIOD_MS` is 1000 in
`main/bsp/board_config.h`; `MONITOR_HISTORY_LEN` is 60 in
`main/bsp/board_geometry.h`.

### Locking rules

- **`monitor_metrics_lock()`** guards `monitor_snapshot_t` (current values, the
  six history rings, IP/Wi-Fi fields). The sampler takes it around one update;
  the UI takes it around one repaint; the HTTP handler takes it around one JSON
  build. It is created first, so it is always valid.
- **`weather_lock()` / `ha_lock()`** guard their own snapshots. Both tolerate a
  `NULL` mutex: the UI's 500 ms timer starts before `weather_start()` and
  `ha_start()`, and a first repaint between those calls must not assert in
  `xQueueSemaphoreTake`. This is documented in `README.md` and implemented in
  both modules.
- **No lock is held across network I/O.** A poll fills its own buffer, parses
  outside the lock, then publishes under the lock. A slow Mac, HA instance or
  weather server can never stall the display.
- **Network tasks never touch LVGL.** They publish into their stores; only the
  UI task (the adapter's task, including the LVGL timer) reads them and mutates
  widgets.
- The metrics lock is released before the UI takes the weather or HA lock; no
  path holds two store locks at once, and no path takes a store lock and then
  the LVGL adapter lock, so there is no lock-order inversion.

## 4. Functional areas

| Area | Files | Responsibility | Key entry points |
|---|---|---|---|
| **App shell** | `main/main.c` | Boot order, heap logging, NVS, display tolerance, OTA confirm, 30 s health log | `app_main` |
| **Metrics store** | `main/metrics.[ch]`, `main/metrics_view.c` | 1 s sampler, mutex-guarded snapshot, per-metric 60-sample ring, names/units; the pure readers are shared with the host build | `monitor_metrics_start`, `monitor_metrics_history`, `monitor_metrics_store_sample` |
| **Board support** | `main/bsp/board_config.h`, `board_geometry.h`, `bsp_display.[ch]`, `ch422g.[ch]`, `touch_gt911.[ch]`, `i2c_sweep.[ch]` | Pin map, 16-bit expander latch, RGB panel + touch + LVGL adapter, backlight, framebuffer diagnostics | `bsp_display_init`, `bsp_display_backlight`, `ch422g_set_exio`, `gt911_poll` |
| **Network services** | `main/net/monitor_wifi.[ch]`, `monitor_remote.[ch]`, `weather.[ch]`, `weather_text.c`, `ha_client.[ch]`, `http_service.[ch]` | Station mode + SNTP + reconnect, optional JSON key poller, Open-Meteo forecast, Home Assistant active-devices feed, on-board HTTP page/API/OTA | `monitor_wifi_start`, `weather_start`, `ha_start`, `http_service_start` |
| **UI** | `main/ui/ui_dashboard.[ch]`, `ui_weather.[ch]`, `ui_devices.[ch]`, `ui_icons.[ch]`, `ui_theme.h`, `lv_mem_psram.c` | Header/tabs/cards, weather card + detail, device list, primitive icons, palette/layout constants, LVGL allocator in PSRAM | `ui_dashboard_create`, `ui_weather_create`, `ui_devices_create`, `ui_icon_create` |
| **Diagnostics** | `main/diag.[ch]`, `main/bsp/i2c_sweep.[ch]` | Framebuffer thumbnail over the console, I²C pin-pair sweep | `diag_dump_fb_thumbnail`, `i2c_sweep_run` |
| **Host simulator** | `sim/` | Compiles the real UI + pure readers, replaces the board and network, SDL window or deterministic PPM | `sim_run_sdl`, `sim_run_headless` |
| **Build / config** | `CMakeLists.txt`, `main/CMakeLists.txt`, `main/Kconfig.projbuild`, `sdkconfig.defaults`, `partitions.csv`, `cmake/version.cmake` | IDF component, Kconfig menu, flash/PSRAM/LVGL defaults, OTA slots, git-derived version | `make` targets |

## 5. Boot sequence

```mermaid
sequenceDiagram
    participant App as app_main
    participant NVS
    participant Met as metrics task
    participant BSP as bsp_display
    participant UI as ui_dashboard
    participant Net as Wi-Fi
    participant HTTP as http_service
    participant WX as weather task
    participant HA as ha_poll task
    participant OTA as bootloader state

    App->>NVS: nvs_flash_init / erase if needed
    App->>Met: monitor_metrics_start (1 s sampler)
    App->>BSP: bsp_display_init
    Note over BSP: expander -> panel power/reset -> RGB panel<br/>-> GT911 -> LVGL adapter (backlight still off)
    App->>UI: ui_dashboard_create
    Note over UI: build screen, start 500 ms timer<br/>invalidate the whole screen
    App->>BSP: wait 150 ms, backlight on, framebuffer checksum
    App->>Net: monitor_wifi_start (STA + SNTP)
    alt link up and HTTP enabled
        App->>HTTP: http_service_start
    end
    App->>WX: weather_start (5 s delay)
    App->>HA: ha_start (6 s delay; needs URL + token)
    App->>OTA: confirm PENDING_VERIFY image, else rollback
    loop every 30 s
        App->>App: log clock + internal/PSRAM free
    end
```

Notes:

- The **backlight stays off** until the first frame has been rendered
  (`FIRST_FRAME_DELAY_MS`), otherwise the user sees uninitialised PSRAM.
- **Display failure is tolerated.** If `bsp_display_init` fails, the board keeps
  running headless so the console stays reachable; `ui_dashboard_create` is
  skipped.
- The UI timer is created **before** the weather and HA tasks. Both modules
  therefore accept a `NULL` mutex.
- **The HTTP server is only started when Wi-Fi came up**, and only when
  `MONITOR_HTTP_ENABLE` is set; OTA is then available.
- **OTA confirmation is the last bring-up step.** A freshly updated image boots
  as `PENDING_VERIFY`; reaching the steady state calls
  `esp_ota_mark_app_valid_cancel_rollback()`. A display failure does not veto
  the image.

## 6. Key execution flows

### 6.1 Local metrics → dashboard refresh

```mermaid
sequenceDiagram
    participant S as metrics task
    participant M as monitor_snapshot + mutex
    participant T as LVGL timer, 500 ms
    participant D as dashboard widgets
    participant X as detail overlay

    loop every 1000 ms
        S->>S: read SoC temp, heap, PSRAM, Wi-Fi/IP, uptime
        S->>M: lock
        S->>M: update now[]/valid[]/ip, append history ring
        S->>M: unlock
    end
    loop every 500 ms
        T->>M: lock, read snapshot
        T->>D: clock, link pill, cards (or devices header)
        T->>M: unlock
        alt Dashboard tab
            T->>D: ui_weather_refresh()
        else Devices tab
            T->>D: ui_devices_refresh()
        end
        opt detail overlay open
            T->>M: monitor_metrics_history(id, 60)
            T->>X: line chart + min/avg/max
        end
    end
```

- The sampler reads only cheap on-chip sources: `temperature_sensor_get_celsius`
  (optional), `heap_caps_get_free_size` for internal and PSRAM,
  `esp_wifi_sta_get_ap_info` for RSSI, `esp_netif_get_ip_info` for the address,
  and `esp_timer_get_time` for uptime.
- `monitor_metrics_store_sample()` (in `metrics_view.c`, no FreeRTOS
  dependency) appends to all six rings and advances the head; the UI's history
  read rotates oldest-first. The host simulator links **this same code**, not a
  copy.
- Cards show `--` in muted text when `valid[id]` is false; RSSI and SoC
  temperature get colour thresholds.
- The detail overlay is a full-screen object built on tap; the chart holds 60
  samples and the footer line shows min / avg / max with units.

### 6.2 Weather poll → card and 24 h detail

```mermaid
sequenceDiagram
    participant W as weather task
    participant OM as Open-Meteo
    participant S as weather_data + mutex
    participant UI as ui_weather

    W->>W: delay 5 s after boot
    loop every 900 s on success, 15 s on failure
        W->>OM: GET forecast (lat/lon, current, daily, hourly, TZ)
        alt HTTP 200 and non-empty body
            OM-->>W: JSON, up to 6 KiB into PSRAM
            W->>W: cJSON parse (current, daily, hourly)
            W->>S: lock, parse_into, unlock
        else failure
            W->>W: log and retry after 15 s
        end
    end
    loop UI timer
        UI->>S: lock, read weather_data_t
        UI->>UI: icon by WMO code, temp, condition, humidity, wind
    end
    Note over UI: tap the card -> 24 h temperature chart
```

The weather feed is fetched over **plain HTTP** — the comment in `weather.c`
records that the HTTPS handshake fails against this build's certificate bundle
and the payload is public. The task still installs `esp_crt_bundle_attach` for
compatibility; the URL is `http://`.

### 6.3 Home Assistant poll → devices tab

```mermaid
sequenceDiagram
    participant H as ha_poll task
    participant HA as Home Assistant
    participant P as parse_states
    participant D as ha_device_t[] + mutex
    participant U as ui_devices

    H->>H: delay 6 s after boot
    loop every 30 s on success, 10 s on failure
        H->>HA: GET /api/states, Authorization: Bearer token
        alt 200
            HA-->>H: JSON, up to 192 KiB into PSRAM
            H->>P: cJSON with PSRAM alloc hooks
            P->>P: classify domain+state, keep active, rank, sort
            P-->>H: scratch array
            H->>D: lock, memcpy scratch -> s_devices, last_ok = now, unlock
        else 401/403
            H->>H: log "token rejected"
        else other
            H->>H: log and retry after 10 s
        end
    end
    loop UI timer
        U->>D: lock, read count/age/online
        U->>U: status line (NO DATA / OFFLINE Ns / SYNCING / UPDATED Ns AGO)
        alt active set signature changed
            U->>U: rebuild rows from scratch
        end
    end
```

- `classify()` keeps only what is doing something: switch/light/fan on, cover
  not closed, media playing/paused/buffering, climate not off, binary sensor on,
  lock unlocked, vacuum cleaning/returning. Housekeeping domains are dropped.
- `sort_devices()` ranks loads → openings → media → climate → sensors → locks →
  vacuums, then by name.
- The UI hashes `entity_id + state` (FNV) and rebuilds the list only when the
  active set or online flag changes, so a steady house does not flicker.
- The **body and cJSON nodes live in PSRAM** via `cJSON_InitHooks`; the device
  array (`HA_MAX_DEVICES = 32`) stays in internal RAM (~4 KiB).

### 6.4 Optional remote JSON → REMOTE metric

```mermaid
sequenceDiagram
    participant R as remote task
    participant URL as Remote endpoint
    participant M as metrics store

    loop every MONITOR_REMOTE_PERIOD_S (5 s default)
        alt MONITOR_REMOTE_URL empty
            R->>R: start returns INVALID_STATE, no task
        else configured
            R->>URL: GET
            URL-->>R: JSON, up to 4 KiB
            R->>R: extract MONITOR_REMOTE_KEY (top level, or one object deep)
            R->>M: monitor_metrics_set_remote(value, valid, label)
        end
    end
```

This is a best-effort feed: a failed poll publishes `valid = false` and the
value greys out. In this revision the **sixth card slot is the weather card**,
so the REMOTE value is still sampled, published to `/api/metrics`, and kept in
the history ring, but has no card of its own.

### 6.5 OTA update and rollback

```mermaid
sequenceDiagram
    participant Op as Operator
    participant H as httpd
    participant OTA as esp_ota
    participant Boot as bootloader
    participant App as app_main

    Op->>H: POST /update, Content-Length, .bin
    H->>H: reject non-0xE9 magic before erasing a slot
    H->>OTA: esp_ota_begin(inactive slot)
    loop chunks (1 KiB)
        H->>OTA: esp_ota_write; 5 timeouts allowed
    end
    H->>OTA: esp_ota_end + set_boot_partition
    H-->>Op: 200 JSON {ok, slot, version, reboot}
    H->>App: ota_reboot task, 1.5 s delay
    App->>Boot: esp_restart
    Boot->>App: boot new image as PENDING_VERIFY
    App->>Boot: mark valid after bring-up
    Note over Boot: crash before that -> rollback on next reset
```

`partitions.csv` gives two 4 MB app slots (`ota_0`, `ota_1`); the ~24 MB after
them is deliberately unallocated for a future data partition. The image is
checked for the ESP32 application magic before the slot is erased, and the
upload is streamed, so a dropped connection aborts cleanly.

## 7. UI composition

```mermaid
flowchart TB
    SCR["screen (gradient background)"] --> HDR["header: chip, title, clock, link pill (dot, IP, RSSI)"]
    SCR --> TABS["tab strip: DASHBOARD / DEVICES"]
    SCR --> DASH["Dashboard page (fixed 3x2 grid)"]
    SCR --> DEV["Devices page (scrollable list)"]
    SCR --> FOOT["footer: build version, hint"]

    DASH --> C1["card: SoC temperature"]
    DASH --> C2["card: internal heap"]
    DASH --> C3["card: PSRAM"]
    DASH --> C4["card: Wi-Fi RSSI"]
    DASH --> C5["card: uptime"]
    DASH --> WX["weather card"]

    C1 --> DET["detail overlay: 60-sample chart + min/avg/max"]
    C2 --> DET
    C3 --> DET
    C4 --> DET
    C5 --> DET
    WX --> WXDET["detail overlay: next 24 h temperature"]

    DEV --> ROW["device row: kind colour, name, state"]
```

- **One theme.** `ui_theme.h` owns the palette, margins (24 px), card size
  (154 px), tab strip and footer positions. `board_geometry.h` owns the panel
  size and the 60-sample history depth so the host build compiles at the same
  geometry.
- **No image assets.** `ui_icons.c` draws each glyph from two to eight rounded
  rectangles in a transparent box (chip, thermometer, memory, server, signal,
  clock, sun, Wi-Fi, droplet, wind). The weather card builds its icon from the
  same primitives and colours it by WMO code.
- **Two tabs.** `set_tab()` hides one page and shows the other; the tab strip is
  always visible. The footer hint changes between "tap a card for detail" and
  the devices status.
- **Devices list.** Rows are 50 px high with a kind-coloured dot, a name, and an
  upper-cased state. Empty states distinguish "Home Assistant offline",
  "nothing is active", and "syncing".
- **Detail overlays** are created on demand and deleted on close; they do not
  persist across tab switches.

## 8. Memory model

| Consumer | Pool | Size / notes |
|---|---|---|
| RGB frame buffers | PSRAM | 800×480×2 B ≈ 750 KiB each; `DOUBLE_FULL` tear-avoid mode, count negotiated with the adapter |
| LVGL heap | PSRAM | `CONFIG_LV_USE_CUSTOM_MALLOC` → `ui/lv_mem_psram.c`; `-u lv_mem_init` forces the allocator into the link |
| HA body | PSRAM | 192 KiB (`HA_MAX_BODY`) |
| HA parse scratch | PSRAM | `HA_MAX_DEVICES × sizeof(ha_device_t)` |
| Weather body | PSRAM | 6 KiB (`WEATHER_MAX_BODY`) |
| Remote body | internal `.bss` | 4 KiB static in the remote task |
| Metrics snapshot | internal `.bss` | 6 metrics × 60 floats + fields (~1.5 KiB) |
| HA device array | internal `.bss` | 32 × ~128 B ≈ 4 KiB |
| Internal free | internal | ~27–30 KiB after Wi-Fi + LVGL; `log_heap()` prints it after each bring-up step |

Rules that fall out of this:

- Do not add widgets or per-cell objects without checking the **LVGL heap**
  (PSRAM) and the redraw cost; internal RAM is for the network stacks and the
  HTTP server.
- Do not put a 192 KiB body on a task stack. The HA task uses a PSRAM buffer and
  PSRAM cJSON hooks; the remote task uses a static 4 KiB body.
- The display's frame buffers and the adapter's task stack are in PSRAM
  (`stack_in_psram = true`), which is why the LVGL task can afford 12 KiB.
- The OTA HTTP handler reads in 1 KiB chunks; it never allocates the image.

## 9. Host simulator

`make sim` builds a host binary that links **the panel's own UI**:

- `sim/Makefile` compiles `main/ui/ui_*.c`, `main/metrics_view.c` and
  `main/net/weather_text.c` against the same LVGL 9.6 tree
  (`managed_components/lvgl__lvgl`) with `sim/lv_conf.h` and the ESP-IDF
  stand-ins in `sim/include`.
- `sim/fake_data.c` implements the metrics, weather and HA stores (including the
  locks) with smooth deterministic values and four presets: 0 nominal, 1 hot +
  starved heap, 2 offline, 3 busy house with rain.
- `sim/platform.c` overrides `time()` while a screenshot is being rendered and
  provides a pthread-backed `esp_lv_adapter_lock`; the headless backend drives a
  virtual 100 ms clock, so two runs of the same command are byte-identical.
- Backends: `backend_sdl.c` opens an 800×480 window (mouse = finger, keys 0–3
  switch scenario, `w` toggles the link, space freezes); `backend_headless.c`
  renders a PPM with `--shot`, `--frames`, `--preset` and `--tap`.
- `sim/check.sh` asserts determinism (two identical runs), four distinct
  scenarios, and that a tap at the weather card changes pixels.
- **What it cannot test:** RGB panel timing/tearing, PSRAM bandwidth, the
  expander/GT911 bring-up, real Wi-Fi/SNTP, heap pressure or fragmentation. The
  README's "when to use it" table is the contract: UI under `main/ui/` belongs in
  the simulator; `main/bsp/` and `main/net/` need the board.

## 10. Build, configuration, deployment

- **Toolchain:** ESP-IDF 5.5.6 via EIM at `~/.espressif/v5.5.6/esp-idf`; the
  Makefile re-sources `activate_idf_v5.5.6.sh`, so a plain shell works.
- **Components:** `main/idf_component.yml` pulls LVGL `^9`,
  `espressif/esp_lvgl_adapter` `^0.7` and `esp_lcd_touch_gt911` `^1`.
- **Kconfig** (`main/Kconfig.projbuild`, menu "Monitor dashboard"):
  - Wi-Fi: `MONITOR_WIFI_SSID`, `MONITOR_WIFI_PASSWORD` (empty = offline).
  - Weather: `MONITOR_WEATHER_LAT/LON/LABEL/TZ/PERIOD_S`, `MONITOR_TZ`.
  - Remote: `MONITOR_REMOTE_URL/KEY/PERIOD_S` (empty = no task).
  - Home Assistant: `MONITOR_HA_URL/TOKEN/PERIOD_S`.
  - HTTP: `MONITOR_HTTP_ENABLE`, `MONITOR_HTTP_PORT`.
  - Board: expander type/address, backlight bit, touch reset bit, I²C pins.
  - Diagnostics: `MONITOR_UI_SELFTEST`, `MONITOR_FB_DUMP`, `MONITOR_I2C_SWEEP`,
    `MONITOR_BOOT_CRASH`.
- **Flash/PSRAM defaults** (`sdkconfig.defaults`): 240 MHz, 32 MB OPI flash,
  16 MB OPI PSRAM at 80 MHz, XIP from PSRAM, LVGL custom malloc, 16-bit colour,
  Montserrat 12–40, SNTP, OTA rollback.
- **Partitions:** `nvs` 0x9000/0x6000, `otadata`, `phy_init`, `ota_0` and
  `ota_1` 4 MB each; the remaining ~24 MB is unallocated.
- **Version:** `PROJECT_VER` in the root `CMakeLists.txt` is the base;
  `cmake/version.cmake` rewrites `monitor_version.h` from git on every build, and
  the footer shows `v<build>`. `/api/metrics` returns both the version and the
  running/next partition labels.
- **Targets:** `make build|flash|monitor|flash-monitor|menuconfig|size|ports`,
  plus `make sim|sim-shot|sim-check`.

## 11. Where to change what

| Change | Start here |
|---|---|
| Add a metric card | `metric_id_t` in `metrics.h` → name/unit in `metrics_view.c` → sample it in `metrics.c` → `format_value()` in `ui_dashboard.c`; the card grid is driven by `METRIC_COUNT` |
| Add a network feed | Copy the weather or HA pattern: own task, own mutex/snapshot, PSRAM body, publish under lock, start it after Wi-Fi in `app_main`, read it in the UI timer |
| Add a device domain | `classify()`, `kind_rank()` in `ha_client.c`; `kind_color()` in `ui_devices.c` |
| Change layout/palette | `ui_theme.h` (margins, cards, tabs, colours); `board_geometry.h` only for panel size/history depth |
| Add a screen | Build it under `main/ui/`, attach it in `build_screen()`/`set_tab()`, reuse the theme; add the same path to the sim |
| Add an HTTP endpoint | Register a `httpd_uri_t` in `http_service_start()`; keep the no-auth LAN caveat and a bounded response buffer |
| Change pins or board variant | `main/bsp/board_config.h` and the expander choice in `Kconfig.projbuild`; `i2c_sweep` finds a moved bus |
| Add a simulator scenario | `sim/fake_data.c` preset + `sim/main.c` argument + a `sim/check.sh` assertion |

## 12. Failure modes

- **No Wi-Fi credentials:** `monitor_wifi_start` returns `ESP_ERR_INVALID_STATE`;
  the dashboard runs as a local instrument panel, HTTP/OTA is off, weather and
  HA never start.
- **No HA token/URL:** `ha_start` returns `ESP_ERR_INVALID_STATE`; the devices
  tab shows "Home Assistant offline" and the rest is unaffected.
- **Weather failure:** 15 s retry (the first poll often beats DHCP); the card
  keeps its last good data and marks validity.
- **Display init failure:** the board runs headless, keeps the console, and the
  backlight stays off; OTA confirmation is not vetoed.
- **Touch failure:** the dashboard renders and the console reports it; no
  navigation.
- **OTA interrupted:** `esp_ota_abort` leaves the running image intact; a bad
  image that boots as `PENDING_VERIFY` is rolled back by the bootloader.
- **Mutual-exclusion before init:** weather/HA locks are NULL-tolerant by
  design; do not "fix" that into an assert.

## 13. Graph notes

The GitNexus index for this tree contains 73 files, 715 symbols and 44
processes; its communities are directory-based and its C process traces stop at
short call chains (for example `Ui_dashboard_create → Build_page` rather than a
full boot flow). This map therefore uses the graph for structure (files,
symbols, call edges, process membership) and the source for the flow detail.
Refresh and re-read with:

```sh
node .gitnexus/run.cjs analyze . --skip-agents-md --skip-skills
node .gitnexus/run.cjs status
```

Resources: `gitnexus://repo/esp32-s3-monitor/context`,
`/clusters`, `/processes`, `/cluster/{name}`, `/process/{name}`.

# Architecture

Instrument-panel firmware for the **Waveshare ESP32-S3-Touch-LCD-7C** (800×480 RGB565
panel, GT911 capacitive touch, CH422G I²C expander), built with ESP-IDF 5.5 and LVGL 9,
plus a host simulator that renders the real UI on macOS.

This document is derived from the GitNexus knowledge graph for the repository
(`gitnexus://repo/esp32-s3-monitor/*`), cross-checked against the source. The graph facts
were read from the index at commit `5d6d150` (branch `feat/host-sim`); see
[Index provenance](#index-provenance) for what that means and how to refresh it.

---

## Overview

| Fact | Value |
|---|---|
| Source files indexed | 73 (firmware `main/`, host `sim/`, skills and docs) |
| Symbols | 715 |
| Detected communities | 30 (Leiden), labelled into 6 functional areas |
| Traced execution flows | 44 |
| Language / framework | C, ESP-IDF 5.5, FreeRTOS, LVGL 9.6 |
| Entry point | `app_main()` in `main/main.c` |
| Runs on | ESP32-S3 (32 MB octal flash, 16 MB octal PSRAM) and macOS (simulator) |

The design is a **single-producer / snapshot-reader** architecture. Every data source is
owned by one FreeRTOS task, which publishes into a mutex-guarded struct. Nothing but the
LVGL timer callback touches LVGL, and that callback renders from a snapshot it reads under
the lock: metrics and weather are copied out first (one small struct per frame), while
`ui_devices_refresh()` keeps `ha_lock` held across the grid rebuild because the device
array is too large to copy every frame. Either way a stalled Wi-Fi link, a slow Home
Assistant instance or a failed poll can never block or corrupt a frame.

```
              one writer per source                     one reader
  ┌──────────────────────────────┐            ┌───────────────────────────┐
  │ sampler_task    (1 s)        │            │ on_refresh_timer (500 ms) │
  │ remote_task     (5 s)        │  mutexed   │   copy → render           │
  │ weather_task    (900 s)      │ ─────────► │ ui_devices_refresh()      │
  │ ha_task         (30 s)       │ snapshots  │ ui_sources_refresh()      │
  │ cam_poll        (15 s)       │            │ ui_weather_refresh()      │
  │ ui_actions ── POST ─────────►│            │ update_detail()           │
  └──────────────────────────────┘            └───────────────────────────┘
```

### Runtime tasks

| Task | Created by | Period | Writes | Guarded by |
|---|---|---|---|---|
| `sampler` | `monitor_metrics_start()` | 1 s | `monitor_snapshot_t` (SoC temp, heap, PSRAM, RSSI, uptime, remote, 60-sample history) | `monitor_metrics_lock()` |
| `remote` | `monitor_remote_start()` | 5 s (configurable) | `metrics.remote` | `monitor_metrics_lock()` |
| `weather` | `weather_start()` | 900 s, 15 s retry after failure | `weather_data_t` | `weather_lock()` |
| `ha` | `ha_start()` | 30 s (configurable) | `ha_device_t[32]` | `ha_lock()` |
| `httpd` | `http_service_start()` | event-driven | none (read-only + OTA slot) | — |
| LVGL / adapter | `esp_lv_adapter` | 500 ms UI timer | the screen | adapter lock + snapshot lock |
| `diag_dump` | `main.c`, only with `CONFIG_MONITOR_FB_DUMP` | one-shot at 30 s | console | adapter lock |

`main.c` starts them in a deliberate order — sampler → display → UI → backlight → Wi-Fi →
HTTP → remote → weather → **Home Assistant last** — because HA allocates the largest
optional buffer (a 192 KiB PSRAM body) and needs the link that Wi-Fi just brought up.
`log_heap()` prints the internal/PSRAM split after each step so a feature that eats the
~27 KiB internal-RAM margin shows up in the boot log.

Memory policy: **internal RAM is the scarce pool, PSRAM is not.** LVGL's allocator is
routed to PSRAM through `main/ui/lv_mem_psram.c` (`LV_USE_CUSTOM_MALLOC`), frame buffers
and JSON bodies live in PSRAM, and everything that can be deferred to PSRAM is.

---

## Functional areas

The graph's 30 communities aggregate into six areas. Cohesion is the graph's clustering
score (how tightly the members call each other), not a quality metric.

| Area | Symbols | Cohesion | Files | Responsibility |
|---|---:|---:|---|---|
| **Ui** | 59 | 84 % | `main/ui/*` | LVGL widget tree, theme, icon vocabulary, the dashboard grid, card → tab and card → detail navigation |
| **Bsp** | 31 | 93 % | `main/bsp/*` | Pin map, CH422G expander, RGB panel + GT911 + adapter, I²C bus discovery |
| **Net** | 24 | 100 % | `main/net/*` | Wi-Fi/SNTP, Open-Meteo, Home Assistant, optional JSON poller, HTTP + OTA |
| **Sim** | 18 | 83 % | `sim/*` | Host build: SDL/headless backends, fake data, ESP-IDF stand-ins |
| **Main** | 12 | 100 % | `main/main.c`, `metrics.c`, `metrics_view.c`, `diag.c` | Boot sequence, metric store, framebuffer diagnostics |
| **Scripts** | 5 | 100 % | `skills/…/decode_thumb.py` | Console thumbnail → PNG for headless verification |

### Ui — `main/ui/`

| File | Role |
|---|---|
| `ui_theme.h` | Colours, margins, the 800×480 grid constants |
| `ui_icons.c` | Every glyph (card and device) drawn from LVGL primitives — no image assets in flash |
| `ui_dashboard.c` | Header (name, clock, link dot), tab strip, the weather and Wi-Fi cards, footer with the SYS line, RSSI detail chart, the 500 ms refresh timer |
| `ui_sources.c` | The four summary cards — cameras, devices, Mac, AI — one read-and-print per feed, each under that store's own lock |
| `ui_weather.c` | Weather card + 24 h temperature detail |
| `ui_devices.c` | Grid of square device tiles, per-kind colour/glyph, action buttons |
| `lv_mem_psram.c` | `LV_USE_CUSTOM_MALLOC` hooks into PSRAM, with internal-RAM fallback |

`ui_dashboard_create()` is the only entry point. It builds the tree — header, tab strip,
row 0 (weather, Wi-Fi, cameras), row 1 (devices, Mac, AI), the three tab pages, footer —
then registers `on_refresh_timer` (500 ms) — the single place in the firmware that reads
snapshots and writes widgets. Its branch decides *what* is on screen: devices tab →
`ui_devices_refresh()`, cameras → `ui_cameras_refresh()`, AI → `ui_ai_refresh()`, Mac →
`ui_mac_refresh()`, otherwise the dashboard: `update_header()`, `update_cards()` (the Wi-Fi
card), `ui_sources_refresh()` and `ui_weather_refresh()`, plus `update_detail()` while the
detail overlay is up.

Four of the six cards are summaries, not readings: `ui_sources.c` reads the camera, Home
Assistant, Mac and AI stores and prints one line per feed. A tap is navigation only —
`ui_dashboard_set_tab()` with an id from the `ui_tab_t` enum, so a card and the strip it
names cannot drift apart. The four cards add no task, no socket and no internal-RAM buffer:
the cards are LVGL objects in the PSRAM heap, and every number they show is already
published by a module below.

The four numbers they displaced left the grid. SoC temperature, free heap and uptime share
one muted footer line — `SYS 47°C 26K 0D`, amber at 65 °C, formatted in `update_header()`
from the snapshot it is already holding, one field at a time so `--°C` cannot hide the heap
figure. Free PSRAM is API-only: `/api/metrics` still reports it, the panel does not.

Text rules apply to both kinds of card. Sub-lines are `LV_LABEL_LONG_MODE_DOTS` on a fixed
one-line height, so a device list or a reply clips with dots instead of wrapping under the
icon. Every UI string is ASCII, because the Montserrat faces in the image carry 0x20–0x7F:
the Mac card writes two spaces where a middle dot (`U+00B7`) would go, the AI sub-line stops
at the first byte outside printable ASCII, and the footer's degree sign is a `\u00b0`
escape so the C source stays ASCII as well.

### Bsp — `main/bsp/`

| File | Role |
|---|---|
| `board_config.h` | Every pin, timing and geometry constant — the single source of truth (shared with the simulator) |
| `board_geometry.h` | Panel geometry shared verbatim with the host build |
| `ch422g.c` | 16-bit I²C expander at `0x24` with a **shadow latch** (write-only hardware): panel reset, touch reset, backlight, amp, SD CS, panel power |
| `touch_gt911.c` | GT911 at `0x5D`, polling on GPIO4 |
| `bsp_display.c` | Expander → panel power/reset → RGB panel → GT911 → LVGL adapter (`DOUBLE_FULL`, two 750 KiB PSRAM frame buffers) → backlight |
| `i2c_sweep.c` | Bit-banged diagnostic that probes every candidate pin pair to find which GPIOs an I²C bus is really on (gated by `CONFIG_MONITOR_I2C_SWEEP`) |

Ordering is the whole point of this area: the expander must be up before the panel,
because the panel's reset, backlight and power are expander bits, not GPIOs. A display
failure is tolerated — `app_main` runs headless so the console stays reachable instead of
entering a reboot loop.

### Net — `main/net/`

| File | Role |
|---|---|
| `monitor_wifi.c` | Station mode, reconnect, SNTP |
| `weather.c` / `weather_text.c` | Open-Meteo poll (no API key), WMO code → text |
| `ha_client.c` | `<url>/api/states` filtered/ranked into a 32-slot device store; `<url>/api/services/<domain>/<service>` on tap |
| `http_service.c` | `GET /` dashboard page, `GET /api/metrics` JSON, `POST /update` OTA |
| `monitor_remote.c` | Optional poller for any JSON object URL, one numeric key |

`Net` is the most cohesive area (100 %): its modules are independent pollers that
share no state with each other. Everything they have in common is the direction of their
edges — each writes into exactly one store, and each exposes a lock + snapshot accessor
(`ha_lock`/`ha_devices`, `weather_lock`/`weather_get`, `monitor_metrics_lock`/`_snapshot`).

Two behaviours worth knowing: `/api/metrics` is intentionally a valid `MONITOR_REMOTE_URL`
target, so two boards can point at each other; and the `ha` task performs the POST on tap
itself, then re-reads states, so a tile leaves the grid within a second rather than at the
next period.

### Main — `main/`, `metrics*`, `diag`

`app_main()` (`main.c`) is the composition root: NVS, metrics, display, UI, backlight,
Wi-Fi, HTTP, remote, weather, HA, then OTA-image confirmation (`PENDING_VERIFY` →
`mark_app_valid_cancel_rollback`) once the steady state is reached, then a 30 s clock +
heap log forever.

`metrics.c` owns the sampler task and the snapshot; `metrics_view.c` holds the *pure*
ring-buffer readers (`monitor_metrics_store_sample`, history walk) with **no FreeRTOS
dependency**, so the simulator links the panel's own code instead of a copy. `diag.c`
base64-encodes a downscaled framebuffer thumbnail for console verification.

### Sim — `sim/`

Compiles the real `main/ui/*.c` against the same LVGL tree the firmware links, with
`sim/lv_conf.h` matching the panel (16-bit colour, montserrat 12–40, flex/grid). Replaced
pieces: the RGB panel, GT911, adapter lock, clock, network modules and project headers
(`sim/include/*` are ESP-IDF stand-ins). `fake_data.c` implements the three store APIs
(`monitor_metrics_*`, `ha_*`, `weather_*`) deterministically.

| Target | What it proves |
|---|---|
| `make sim` | 800×480 SDL window, mouse is the finger; keys `0`–`3` preset, `w` link, `Space` freeze |
| `make sim-shot` | One deterministic frame → `sim/build/sim-shot.ppm` |
| `make sim-check` | Byte-identical reruns, 4 distinct scenarios, tap opens weather detail, each feed card lands on its tab, device action round-trips |

The rule of thumb in `README.md` is the boundary of this area: a change under `main/ui/`
belongs in the simulator; a change under `main/bsp/` or `main/net/` needs the board (or
QEMU, once `docs/qemu.md` is implemented).

---

## Architecture diagram

Solid edges are verified `IMPORTS`/`CALLS` relations from the graph; the edge label names
the contract that crosses the boundary, not merely the `#include`. Shaded nodes are the
three mutex-guarded snapshot stores; dashed edges are replacement or link-time relations
rather than calls.

```mermaid
flowchart TB
    subgraph Main["Main — composition root"]
        APP["app_main()<br/>main.c"]
        MET["metrics.c<br/>sampler + snapshot"]
        MV["metrics_view.c<br/>pure ring readers"]
        DIAG["diag.c<br/>fb thumbnail"]
    end

    subgraph Bsp["Bsp — hardware"]
        CFG["board_config.h<br/>board_geometry.h"]
        CH4["ch422g.c<br/>shadow latch @0x24"]
        GT["touch_gt911.c<br/>@0x5D, GPIO4 poll"]
        DISP["bsp_display.c<br/>RGB panel + LVGL adapter"]
        SWEEP["i2c_sweep.c<br/>bus discovery scan"]
    end

    subgraph Net["Net — pollers"]
        WIFI["monitor_wifi.c<br/>STA + SNTP"]
        WX["weather.c<br/>Open-Meteo"]
        WXT["weather_text.c<br/>WMO → text"]
        HA["ha_client.c<br/>states + services"]
        HTTP["http_service.c<br/>/ · /api/metrics · /update"]
        REM["monitor_remote.c<br/>JSON poller"]
    end

    subgraph Ui["Ui — LVGL (adapter-locked)"]
        DASH["ui_dashboard.c<br/>header · tabs · cards · detail"]
        DEVI["ui_devices.c<br/>device tiles"]
        UIX["ui_icons.c<br/>glyph vocabulary"]
        UIW["ui_weather.c<br/>weather card + 24 h"]
        THEME["ui_theme.h"]
        MPS["lv_mem_psram.c<br/>LVGL → PSRAM"]
    end

    subgraph Host["Sim — host build"]
        SIM["sim/main.c<br/>args · presets · taps"]
        BE["backend_sdl.c / backend_headless.c"]
        FAKE["fake_data.c<br/>store stubs"]
        SINC["sim/include/*<br/>ESP-IDF stand-ins"]
    end

    APP -->|"init display"| DISP
    APP -->|"start sampler"| MET
    APP -->|"build UI"| DASH
    APP -->|"start pollers"| WIFI
    APP -->|"start pollers"| WX
    APP -->|"start pollers"| HA
    APP -->|"start server"| HTTP
    APP -->|"optional dump"| DIAG

    MET --> MV
    MET --> CFG
    DIAG -->|"read framebuffer"| DISP

    DISP -->|"latch writes"| CH4
    DISP -->|"reset + read"| GT
    DISP --> CFG
    CH4 --> CFG
    CH4 -->|"diagnostic scan only"| SWEEP

    HTTP -->|"reads snapshot"| MET
    REM -->|"set_remote()"| MET

    DASH -->|"snapshot + history"| MET
    DASH -->|"ring walk"| MV
    DASH --> DEVI
    DASH --> UIW
    DASH --> UIX
    DASH --> THEME
    UIW --> UIX
    UIW -->|"weather_get()"| WX
    UIW -->|"condition text"| WXT
    DEVI -->|"ha_devices() / ha_call()"| HA
    DEVI --> THEME
    THEME --> CFG
    MPS -.->|"load-bearing allocator"| DASH

    SIM --> BE
    SIM --> FAKE
    BE -->|"builds the same tree"| DASH
    BE --> CFG
    FAKE -.->|"replaces"| MET
    FAKE -.->|"replaces"| HA
    FAKE -.->|"replaces"| WX
    SINC -.->|"stands in for"| CFG

    classDef store fill:#1f3b4d,stroke:#3d7ea6,color:#eaf6ff
    class MET,HA,WX store
```

### Why the arrows point that way

- `main.c` is the only module that knows about all the others; no lower layer reaches back
  into it.
- `Ui` depends on `Net` **only through store APIs** (`ha_devices`, `weather_get`,
  `monitor_metrics_snapshot`) — never through task handles, sockets or callbacks.
- `Bsp` has no upward edges at all. It exposes bring-up functions and one framebuffer
  accessor; `main` and `diag` call in, nothing calls out.
- The `Sim` area inverts the direction of the replacement: it substitutes the *stores and
  headers*, not the UI, which is why `backend_*.c` can call `ui_dashboard_create()`
  unchanged.

---

## Key execution flows

Graph traces are the call chains GitNexus extracted from the index. Step counts beyond
five do not exist in this repository's C-style, event-driven code: the interesting flows
are short and wide (one timer fanning out to many widgets), not deep.

### 1. Dashboard build — `Ui_dashboard_create → To_upper` (4 steps, intra-community)

```yaml
1: ui_dashboard_create (main/ui/ui_dashboard.c)
2: build_screen         (main/ui/ui_dashboard.c)
3: create_card          (main/ui/ui_dashboard.c)
4: to_upper             (main/ui/ui_dashboard.c)
```

The cold-start path. `app_main` calls `ui_dashboard_create()` once, which takes the
adapter lock and builds header → tab bar → the dashboard grid, row 0 weather / Wi-Fi /
cameras and row 1 devices / Mac / AI (`create_card` for the single metric card, the four
summaries from `ui_sources_create`, label casing normalised by `to_upper`) → the three tab
pages → footer → initial tab, then registers the 500 ms timer. `main.c` waits 150 ms for
one render before enabling the backlight, so the first visible frame is never uninitialised
PSRAM.

### 2. Icon vocabulary — `Ui_icon_create → Strip` (5 steps, cross-community)

```yaml
1: ui_icon_create (main/ui/ui_icons.c)
2: draw_chip      (main/ui/ui_icons.c)
3: outline        (main/ui/ui_icons.c)
4: shape          (main/ui/ui_icons.c)
5: strip          (main/ui/ui_icons.c)
```

The longest traced flow in the repo, and one of the few that crosses the internal `Ui`
communities — the icon sub-cluster (`comm_21`) calling into the drawing primitives
(`comm_19`). Every glyph is a `strip` of LVGL primitives composed by `shape`, so the
firmware ships with no image assets. This is the flow to watch when adding a metric kind:
the vocabulary lives entirely here.

### 3. Home Assistant poll — `Ha_task → Classify` (3 steps, intra-community)

```yaml
1: ha_task     (main/net/ha_client.c)
2: parse_states (main/net/ha_client.c)
3: classify    (main/net/ha_client.c)
```

`ha_task` fetches `/api/states` into a PSRAM body buffer, `parse_states` walks the cJSON
tree, and `classify` maps each entity to an `ha_kind_t` (load / cover / media / climate /
sensor / lock / vacuum). Entities in a housekeeping domain or with a housekeeping id suffix
are dropped; everything else — active, idle or unavailable — enters the 32-slot store
carrying `active` and `available` flags. `sort_devices` + `kind_rank` then order it
active → idle → unavailable, then by kind, then by name. The grid is rebuilt only when the
state signature changes; the age line updates in place.

### 4. Touch / expander reset — `Ch422g_touch_reset → Write_byte` (4 steps, intra-community)

```yaml
1: ch422g_touch_reset  (main/bsp/ch422g.c)
2: ch422g_set_exio     (main/bsp/ch422g.c)
3: ch422g_write_latch  (main/bsp/ch422g.c)
4: write_byte          (main/bsp/ch422g.c)
```

The bring-up sequence that most often goes wrong. `ch422g_touch_reset` drives **only
EXIO1** — the caller reads the shadow latch, flips one bit, and `write_byte` pushes the
whole 16-bit value, because the CH422G has no readback and a raw write would clobber the
backlight (EXIO2) and panel power (EXIO5) bits. `bsp_display.c` then pulses GPIO4 in the
vendor's exact order. EXIO5 is set high once by `panel_power_and_reset()` and never driven
low again: on the native-USB socket a latch glitch there drops the console, which is why
the UART socket is the primary one.

### 5. Metrics endpoint — `Api_metrics_get → Put` (3 steps, intra-community)

```yaml
1: api_metrics_get (main/net/http_service.c)
2: put_metric      (main/net/http_service.c)
3: put             (main/net/http_service.c)
```

The read-only serving path. The handler takes the snapshot lock, seeds the JSON with
version / partition / IP / uptime, and each metric is appended by `put_metric` → `put`
into a static 768-byte buffer. The lock is released before `httpd_resp_send()`, so a slow
client cannot stall the sampler. Because the JSON keys are the ones `monitor_remote.c`
searches for, a peer board can point `MONITOR_REMOTE_URL` at this endpoint. `POST /update`
shares the server but not this flow — it streams the raw body into the inactive OTA slot.

### Also traced, worth knowing

| Flow | Steps | Why it matters |
|---|---:|---|
| `On_refresh_timer → Format_value` | 3 | The whole UI refresh: copy snapshot → `update_cards` → `format_value` |
| `Ui_devices_create → Kind_color` | 4 | Devices tab render: `ui_devices_refresh` → `row_create` → per-kind colour |
| `Weather_task → Number_at` | 3 | Open-Meteo parse path |
| `I2c_sweep_run → Delay_half` | 4 | Bit-banged pin-pair scan used during bring-up to locate the expander |
| `On_card_clicked → Add_trend_chart` | 3 | Card tap → detail overlay with 60-sample chart |
| `Fake_data_init → Set_device` | 3 | Simulator presets seeding the store stubs |
| `Main → Chunk` | 3 | `decode_thumb.py` console thumbnail → PNG (Scripts area) |

### The refresh path, end to end

```mermaid
sequenceDiagram
    autonumber
    participant T as on_refresh_timer, 500 ms
    participant M as metrics store
    participant H as ha store
    participant W as weather store
    participant F as cam · mac · ai stores
    participant L as LVGL widgets

    T->>M: monitor_metrics_lock()
    M-->>T: snapshot (copy)
    T->>L: update_header / update_cards
    Note right of L: the SYS footer line is formatted here,<br/>from this snapshot
    T->>M: unlock()
    alt devices tab
        T->>H: ui_devices_refresh() → ha_lock()
        H-->>T: devices[32] + online flag
        T->>L: rebuild the grid only if the state hash changed
        T->>H: ha_unlock()
    else dashboard tab
        T->>F: ui_sources_refresh() (1 Hz) → one lock per card
        F-->>T: counts, CPU/GPU/mem, AI state
        T->>L: four sub-lines, only where the text changed
        T->>W: ui_weather_refresh() → lock, copy weather_data_t, unlock
        W-->>T: weather_data_t
        T->>L: card update (temp, condition, humidity, wind)
    end
    opt detail overlay open
        T->>L: update_detail() (history ring / 24 h forecast)
    end
```

`ui_sources_refresh()` runs after the metrics lock is released, throttles itself to 1 Hz
off `lv_tick_get()`, and takes the camera, Home Assistant, Mac and AI locks one at a time —
never two at once, never across a paint, and it writes a label only when the string really
changed. That is why a stale feed costs one card rather than a frame: the count it last saw
stays on screen, muted, while the other three cards keep updating.

---

## Cross-area contracts

These are the invariants the graph cannot express, and the ones a change is most likely to
break:

1. **One writer per store, always under its lock.** `sampler_task`, `remote_task`,
   `ha_task`, `weather_task` write; the UI timer reads. Never read a snapshot outside
   lock/unlock.
2. **The UI never calls into `Net` for data.** It calls `ha_devices()` / `weather_get()`;
   the tap-to-action path is the single exception (`ha_call()` posts and re-reads itself).
3. **Locks must tolerate a NULL handle.** The UI timer starts before `weather_start()` and
   `ha_start()`, so `weather_lock()` / `ha_lock()` accept a not-yet-created mutex.
   Without that the first repaint asserts in `xQueueSemaphoreTake` and the board
   reboot-loops.
4. **Never write a raw CH422G latch value.** Read the shadow, flip the bit, write the whole
   word. EXIO5 is panel power: set once at bring-up and never driven low, since a stray
   latch write is exactly how that happens by accident.
5. **LVGL is touched only under the adapter lock**, and only from the UI timer (the
   `diag_dump` task is the one deliberate exception, and it creates its own 12 KiB stack
   because the main task has ~3.5 KiB).
6. **PSRAM by default.** Any new allocation that could be large goes through
   `heap_caps_malloc(…, MALLOC_CAP_SPIRAM)` or the LVGL custom allocator; the internal pool
   is a ~27 KiB reserve for Wi-Fi and LVGL bookkeeping.
7. **`board_config.h` is the single pin source of truth** and is shared with the simulator;
   `board_geometry.h` is shared verbatim.
8. **Lock scope differs per store.** Metrics and weather are copied out and rendered
   lock-free; the device grid is rebuilt while `ha_lock` is held, so anything
   `ui_devices_refresh()` calls must not block, allocate heavily or re-enter `ha_*`.

---

## Index provenance

- Graph index: commit `5d6d150`, branch `feat/host-sim`, built 2026-11-15.
- The graph is **11 commits behind HEAD** (`acda557`), so flows added in the simulator
  commits after `5d6d150` (e.g. the device-action round-trip in `sim/check.sh`) may be
  under-represented in the traces above.
- The analyzer resolved ESP-IDF headers through `sim/include/*`, so `IMPORTS` edges point
  at stand-ins such as `sim/include/esp_log.h`. That is an artefact of the include path
  used at index time, not a firmware dependency.
- `app_main` itself has no traced process — the graph records call chains from leafward
  entry points, and `main.c` calls *initialisers*, not a deep chain. The boot order in
  [Overview](#overview) was read from the source.

Refresh with:

```sh
npx gitnexus analyze            # re-index, then re-read the gitnexus:// resources
npx gitnexus analyze --index-only
```

## See also

- `README.md` — hardware facts, wiring table, build/flash/ports, gotchas, status
- `docs/ota.md`, `docs/qemu.md`, `docs/eim_config.toml`
- `docs/baseline/README.md` — reference frames and how to verify a build headlessly
- `skills/esp32-s3-touch-lcd-7c/SKILL.md` — bring-up recipe, expander register map

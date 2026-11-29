# esp32-s3-monitor

Instrument-panel firmware for the **Waveshare ESP32-S3-Touch-LCD-7** (800×480 RGB565
panel, GT911 capacitive touch, CH422G I²C expander). Built with ESP-IDF 5.5 and
LVGL 9.

> **Module caveat.** Waveshare's BOM for this board says ESP32-S3-WROOM-1-N16R8
> (16 MB quad flash, 8 MB PSRAM). The unit this firmware was developed against
> reports **32 MB of octal flash and 16 MB of 1.8 V octal PSRAM** — see
> [Hardware facts](#hardware-facts) for the boot log. `sdkconfig.defaults` follows
> the measured hardware, not the BOM.

![board](https://docs.waveshare.com/ESP32-S3-Touch-LCD-7)

## What it does

- Five tabs on the 800×480 panel. **Dashboard** is a 2×3 grid: the HOME
  weather and the Wi-Fi signal, then four cards that summarise feeds the panel
  already polls — cameras, home devices, the Mac and the assistant. **Devices**
  is a grid of square tiles, one per Home Assistant device: the active half is
  lit, idle entities are dimmed and offline ones are greyed with `NO DATA`.
  **Cameras** is a 2×2 wall of stills from the cam-dashboard service, refreshed
  every 15 s with a `LIVE`, `REC` or `OFFLINE` badge per tile. **Mac** is a
  btop-style view of the machine next to the board. **AI** is a chat with a local
  oMLX server beside a HUD orb that takes the emotion of the reply — see
  [AI chat](#ai-chat).
- Each tile is a button with the glyph for its kind and the action that flips
  its state: `TURN OFF` / `TURN ON`, `LOCK` / `UNLOCK`, `PAUSE` / `PLAY`, and
  for a cover three square buttons — open, stop, close. A door or motion
  sensor has nothing to actuate and reads `STATUS`.
- Header: the configured dashboard name, and the clock on the right with the
  link dot beside it. Footer: the board's IP on the left, `SYS 47°C 26K 0D`
  centred — SoC temperature, free internal heap in KiB and whole days of uptime,
  amber from 65 °C — and `v1.6.1` plus the commit count on the right.
- Tap the Wi-Fi card for the last 60 samples of RSSI as a line chart with
  min/avg/max, and the weather card for the next 24 hours of temperature. The
  four summary cards open the tab they summarise instead — see
  [Dashboard](#dashboard).
- Works offline: with no Wi-Fi credentials it runs as a local instrument panel,
  and without a Home Assistant token the devices tab says so and stays empty.

## Dashboard

Six cards in two rows of three, with the footer line underneath.

| Row | Cards |
|---|---|
| 0 | weather · Wi-Fi signal · CAMERAS |
| 1 | DEVICES · MAC · AI |

The weather and the Wi-Fi signal are the two readings left on the panel, and
both still open a detail view: the next 24 h of temperature, and the last 60
samples of RSSI with min/avg/max. The other four are summaries, and a tap on one
is a shortcut to the tab it summarises — the hint at the right end of the tab
row reads `TAP TO OPEN`.

![Dashboard tab in the host simulator](docs/baseline/dashboard.png)

- **CAMERAS** — online over total beside `LIVE`, green only while the feed is
  fresh and a camera is online. The sub-line is the poll age (`3S AGO`),
  `OFFLINE` when the feed is stale, and `WAITING` or `NO CAMERAS` while the
  client is configured but has no list yet, or is not configured at all.
- **DEVICES** — how many devices are active, beside `ACTIVE`. The sub-line lists
  up to three active names, comma-separated and clipped with dots; `HA OFFLINE`
  when the states feed is stale, `ALL QUIET` when nothing is active.
- **MAC** — CPU percent beside `% CPU`, with `GPU 22%  MEM 54%` underneath. The
  card label is the Mac's host name uppercased (`HOME-MAC`) while it fits,
  otherwise `MAC`; a poller with no fresh sample gives `--` / `NO MAC FEED`.
- **AI** — one state word at the card's large size: `READY`, `READY?`
  (configured, but no successful turn yet), `THINKING`, `STREAM`, `ERROR` or
  `OFFLINE`. The sub-line is the elapsed `7S` while a turn runs, else the first
  ~30 printable ASCII characters of the last reply, uppercased, else
  `NO TURNS YET`.

Each card copies its own store under that store's lock once a second and writes
a label only when the text changed, so a dead Mac or a stalled camera poll
changes its own card and nothing else.

Four numbers left the grid. Three of them — SoC temperature, free internal heap
in KiB and whole days of uptime — now share one muted footer line, centred
between the IP address and the build string: `SYS 47°C 26K 0D`. It turns amber
at 65 °C, and each field degrades on its own (`--°C`, `--K`, `--D`), so a dead
temperature sensor cannot hide the heap figure. The fourth, free PSRAM, is no
longer on the panel at all; it is still in `/api/metrics`.

## Backend

The firmware does not talk to Home Assistant, the camera dashboard, oMLX or
macmon directly. A hub beside it does that work and serves two JSON documents
over HTTPS on **8097**:

| Endpoint | Document |
|---|---|
| `GET /api/v1/state` | Weather, Home Assistant devices, camera list and stale-source notices. |
| `GET /api/v1/mac` | The Mac performance document for the MAC tab. |
| `GET /api/v1/device` | The board's own health, as the hub last saw it. |

The same process proxies device actions, camera stills and the AI chat stream,
holds the upstream credentials, and forwards firmware images to the board's
`/update`. Both documents are behind one shared bearer token and always answer
`200` so `online`/`age_s` reach the panel; the contract lives in `contract/`.

```sh
make certs                 # local CA, hub leaf, board leaf + firmware copies
make backend-provision     # backend/.env, mode 600; generates the two tokens
make backend-up            # docker compose up -d --build
make backend-state         # container health
make backend-test          # pytest; no board, certs or network needed
curl --cacert backend/certs/ca.crt https://hub.local:8097/healthz
```

- The hub is HTTPS only. Import `backend/certs/ca.crt` into the Mac/browser
  trust store (or pass `--cacert` to `curl`); the firmware bundles its own copy
  from `main/net/certs/ca.crt`.
- The board serves HTTPS on 443 with a leaf signed by that CA. Its URL is
  `https://192.168.1.20` (the certificate's IP SAN), set as `PANEL_BASE_URL`;
  `esp32-panel.local` is for browsers, not the container's resolver.
- `GET /api/metrics` and `POST /update` require the panel token in
  `X-Panel-Token`. The board reads it from NVS (`secret panel-token <value>`);
  the hub sends its matching `PANEL_TOKEN`. `GET /` is an anonymous static
  shell that prompts for the token and keeps it in `sessionStorage` only.
- `backend/.env` is git-ignored and mode 600. `BACKEND_TOKEN` and `PANEL_TOKEN`
  are generated once and reused; `HASS_TOKEN`, the camera credentials and the
  oMLX key are copied from the existing secrets file.
- The CA **key** (`backend/certs/ca.key`) stays on the host and is never
  mounted into the container. Only the hub leaf, its key and the public CA are.
- Full architecture, env table, failure modes, certificate rotation and the
  rollback runbook: [`docs/backend.md`](docs/backend.md). Board authentication,
  credential rotation and opt-in hardware hardening:
  [`docs/security.md`](docs/security.md).

## Hardware facts

### Module (measured, not from the BOM)

```
I (261) esp_psram: Found 16MB PSRAM device
I (258) octal_psram: density      : 0x05 (128 Mbit)
I (259) octal_psram: VCC          : 0x00 (1.8V)
W (314) spi_flash: Octal flash chip is using but qio mode is selected, will automatically switch to Octal mode
W (314) spi_flash: Detected size(32768k) larger than the size in the binary image header(16384k)
```

That is a 32 MB octal (OPI) flash part next to a 16 MB 1.8 V octal PSRAM part — an
N32R16-class module, not the N16R8 in the vendor BOM. Consequences baked into
`sdkconfig.defaults`:

- `CONFIG_ESPTOOLPY_OCT_FLASH=y` + `FLASHMODE_OPI` + `FLASH_SAMPLE_MODE_DTR`, so
  the bootloader stops second-guessing the chip.
- `CONFIG_ESPTOOLPY_FLASHSIZE_32MB=y`. `partitions.csv` now uses the whole chip:
  two 7.5 MiB OTA slots and a 16.9 MiB `storage` tail reserved for a future
  log/asset store (defined, not mounted). `make layout-check` asserts the table
  and the image fit; see [OTA layout](docs/ota.md).
- `CONFIG_SPIRAM_MODE_OCT=y` stays correct for the 1.8 V PSRAM.

esptool still writes the bootloader with `--flash_mode dout`; that is ESP-IDF's
own behaviour for OPI parts (`esptool_py/Kconfig.projbuild`), not a misconfiguration.

### Wiring

| Subsystem | Wiring |
|---|---|
| I²C bus | SDA GPIO47, SCL GPIO48, **100 kHz** — shared by expander, touch and the header |
| Expander | **16-bit IO extension at `0x24`**: `0x02` direction, `0x03` outputs (2 bytes each) |
| Panel reset | expander **EXIO0** (`LCD_RST`, active low) |
| Touch reset | expander **EXIO1** (`CTP_RST`) |
| Backlight | expander **EXIO2** (`DISP`) |
| Speaker amp | expander **EXIO3** (`PA_CTRL`) |
| TF card CS | expander **EXIO4** (`SD_CS`, active low) |
| Panel / VCOM power | expander **EXIO5** (`LCD_VDD_EN`) — high before panel init |
| RGB panel | PCLK 16 MHz, HSYNC 46, VSYNC 3, DE 5, PCLK 7 |
| Data bits | R3–R7 1,2,42,41,40 · G2–G7 39,0,45,**9,8**,21 · B3–B7 14,38,18,17,10 |
| Touch IRQ | GPIO4 (polling; must not be driven as an output) |

This is the **ESP32-S3-Touch-LCD-7C** map, verified on the board: a GT911 returns
product id `"911"` at 0x5D and a 16-bit IO extension answers at 0x24 on GPIO47/48
(its output register `0x03` reads back what is written, while `0x01` does not). The plain Touch-LCD-7 uses GPIO8/9 with a CH422G latch at 0x38, has no
panel reset and no panel power switch — flashing that map here initialises the
panel but produces garbage, because G5/G6 move between GPIO48/47 and GPIO9/8.

The full pin table lives in `main/bsp/board_config.h`.

## Build

Toolchain comes from Espressif's Installation Manager (EIM), which installs
ESP-IDF **outside** `$HOME/esp` at `~/.espressif/v5.5.6/esp-idf`:

```sh
brew tap espressif/eim
brew install eim cmake ninja dfu-util
eim install -t esp32s3 -i v5.5.6 -n true
```

EIM needs Python 3.10–3.13; the macOS system Python (3.9) is rejected. Point it
at Homebrew's 3.12 for the install if `eim install` fails the sanity check:

```sh
export PATH="/opt/homebrew/opt/python@3.12/libexec/bin:$PATH"
```

Then:

```sh
make ports          # which serial port exists, with USB IDs
make build          # or: . ~/.espressif/tools/activate_idf_v5.5.6.sh && idf.py build
make flash          # auto-detects the port
make monitor        # Ctrl+] to quit
```

The Makefile re-sources `~/.espressif/tools/activate_idf_v5.5.6.sh` itself, so
it works from a shell with no environment set up. `make build` first runs
`tools/certs.sh`, which mints `main/net/certs/` from the addresses in
`backend/.env`; CMake bootstraps the same bundle for a bare `idf.py build` and
fails the configure step if the key or certificates are missing, so the board
never falls back to an unauthenticated listener.

### Which USB port to use

The board has two Type-C sockets:

| Socket | Chip | Device node | Console role |
|---|---|---|---|
| **USB TO UART** | CH343 | `/dev/cu.wchusbserial*` | **primary** — logs, panic output, and the only socket that supports an interactive REPL |
| **USB** | native S3 USB (GPIO19/20) | `/dev/cu.usbmodem*` | **secondary** — logs and panic output, output-only (no REPL) |

`panic_print_char()` in ESP-IDF writes to every configured channel, so a crash
appears on *both* sockets. That is deliberate: the native USB link is sensitive to
CH422G **EXIO5** (`LCD_VDD_EN`, panel power), and a latch write that drops that bit
mid-boot takes the port with it. The UART socket has no such dependency, which is
why it is the primary. So the driver never writes a raw latch value: each helper
reads the shadow, flips only its own bit and writes the whole word back, and the
touch-reset sequence drives EXIO1 alone.

If the native port is missing entirely, hold **BOOT**, plug the cable in, then
release — the ROM downloader comes up and the port appears.

The UART socket needs the WCH CH343 driver on macOS; without it nothing appears
under `/dev/cu.*` and `make ports` lists only the USB-JTAG port. Install it
(`brew install --cask wch-ch34x-usb-serial-driver`) and replug. Until then, the
USB-JTAG socket carries the console, which is why the secondary channel is kept.

## Develop without flashing

### Host simulator

```sh
make sim            # 800x480 window, mouse is a finger
make sim-shot       # one deterministic frame -> sim/build/sim-shot.ppm
make sim-check      # determinism, four scenarios, and the tap path
```

`sim/` compiles the real `main/ui/*.c` against the same LVGL 9.6 tree the
firmware links (`managed_components/lvgl__lvgl`), with `sim/lv_conf.h` matching
the panel's 16-bit color, montserrat 12–40 and flex/grid settings. Layout,
styles, fonts, timers and the card → tab and card → detail-chart paths are the
firmware's own code. Replaced: the RGB panel, the GT911, the data sources, the adapter lock,
the clock and the project headers (`board_geometry.h` is shared, the rest are
stand-ins in `sim/include`).

| Window key | Action |
|---|---|
| `q` / `Esc` | quit |
| `0`–`3` | scenario: nominal, hot + starved heap, offline, busy house |
| `w` | drop or restore the link |
| `Space` | freeze the values to hold a frame |

The window keys cover scenarios 0–3; the headless build also accepts
`--preset 4` — the cam dashboard is reachable but every camera is offline.

Headless options, useful in a script or a diff:

```sh
sim/build/sim --shot frame.ppm --frames 400 --preset 2
sim/build/sim --shot chart.ppm --tap 144,185    # opens the weather detail view
sim/build/sim --shot cams.ppm --preset 4        # cameras down, link up
sim/build/sim --shot dev.ppm --tap 230,75 --tap 94,240   # devices tab, then Boiler off
sim/build/sim --shot cam.ppm --tap 350,77 --tap 208,185  # cameras tab, first camera full-screen
sips -s format png frame.ppm --out frame.png
```

What it cannot tell you: RGB panel timing and tearing, PSRAM bandwidth under
bounce-buffer pressure, the CH422G/GT911 bring-up, and anything over Wi-Fi —
`monitor_wifi`, `weather` and `ha_client` are stubbed by `sim/fake_data.c` with
smooth deterministic values (`sim/include` holds the ESP-IDF stand-ins). Those
still need the board, or QEMU.

### When to use it

Rule of thumb: a file under `main/ui/` belongs in the simulator; a file under
`main/bsp/` or `main/net/` needs the board. The simulator is the faster loop
(about 1.2 s per `.c` edit, ~30 s when `lv_conf.h` changes because every LVGL
object reloads its config, against tens of seconds for build + flash), but it is
a UI loop, not a firmware loop.

| You are changing | Use |
|---|---|
| Layout, palette, fonts, text, card or tab structure | `make sim` |
| Card → detail view, tab switching, touch targets | `make sim` — the mouse is the GT911 |
| Wiring another value into a card | `make sim`, then the board once to check the source |
| A frame for a review, a PR or a before/after | `make sim-shot` — deterministic, no window |
| Panel timings, tearing, backlight, CH422G latch, GT911 reset | board |
| Heap or PSRAM pressure, task priority, adapter locking | board (QEMU once it is wired) |
| Wi-Fi, SNTP, weather or Home Assistant polling, OTA | board |
| Boot sequence, panic output, NVS | board (QEMU once it is wired) |

If a change spans both columns, do the UI half in the simulator until the layout
is settled, then flash once with the real data path. Do not use the simulator to
judge memory: it renders on one thread with the C library allocator, so it can
neither starve nor fragment the heap the way the panel does.

### Whole-firmware QEMU

Not wired up yet. Espressif's QEMU fork emulates an ESP32-S3 with octal PSRAM and
a virtual 800x480 RGB565 framebuffer (`espressif/esp_lcd_qemu_rgb`, visible via
`idf.py qemu --graphics monitor`), so the real firmware can run headless in CI.
It has no Wi-Fi, no I2C and no touch input, so it needs a Kconfig-gated
`bsp_display` path and a `MONITOR_QEMU` build; the plan is recorded in
`docs/qemu.md`.

## Weather

Open-Meteo, no API key. Defaults to HOME (0.0000 N, 0.0000 E, UTC0),
polled every 15 minutes; a failed poll retries after 15 s instead of waiting for
the next period, because the first attempt usually runs before Wi-Fi has an
address.

The card draws its own icon from LVGL primitives (sun, cloud, rain, snow, bolt) and
colours it from the WMO code, so there are no image assets to flash. The card
shows the temperature and a single line of condition · humidity · wind; today's
high/low is on the detail view.

| Setting | Default |
|---|---|
| `MONITOR_WEATHER_LAT` / `_LON` | `0.0000` / `0.0000` |
| `MONITOR_WEATHER_LABEL` | `HOME` |
| `MONITOR_WEATHER_TZ` | `UTC0` |
| `MONITOR_WEATHER_PERIOD_S` | `900` |

The weather feed is fetched over plain HTTP: the HTTPS handshake fails against this
build's certificate bundle, and the payload is public with no credentials.

## Home Assistant

The devices tab polls `<url>/api/states` every `MONITOR_HA_PERIOD_S` seconds
(30 by default) with a long-lived token and keeps every entity of a device
domain: switch/light/fan (plus siren, humidifier and input_boolean), cover,
climate/water_heater, media_player, lock, vacuum and binary_sensor. Each one
carries an `active` flag (on, open, playing, unlocked, cleaning, or a sensor
reading `on`); the grid sorts lit devices first, then idle ones, then the ones
that stopped reporting, and inside a band by kind — loads, openings, media,
climate, sensors, locks, vacuum — then by name. The status line reads
`3 OF 7 ACTIVE / 4S AGO`. Taps call
`<url>/api/services/<domain>/<service>` and the states are re-read immediately,
so a tile that was switched off dims at once instead of at the next period.

The `/api/states` body and its cJSON nodes live in PSRAM; the grid is rebuilt
only when the device set changes, and the age line updates in place.
| Setting | Default |
|---|---|
| `MONITOR_HA_URL` | empty — e.g. `http://homeassistant.local:8123` |
| `ha-token` (NVS) | unset — *Profile → Security → Long-lived access tokens*, set with `secret ha-token <value>` |
| `MONITOR_HA_PERIOD_S` | `30` |

`/api/states` does not carry `entity_category`, so housekeeping entities are
dropped by id suffix (`_child_lock`, `_backlight`, `_update`, `_pre_release`,
`_do_not_disturb`) before the rest is ranked. Only the first 32 survive into
PSRAM.

The token is a bearer credential for the whole instance: it lives in NVS, set
with `secret ha-token <value>` on the console or from the board-creds file. It is
never a build setting, so it appears in neither `sdkconfig` nor
`sdkconfig.defaults`.
## AI chat

The **AI** tab talks to a local [oMLX](https://omlx.ai) server and puts an animated orb
next to the answer. Typing goes through an on-screen keyboard (the `ASK SOMETHING...`
field opens a sheet); three chips are shortcuts. The reply streams in, and its leading
`[emotion]` tag recolours the orb — cyan for neutral/curious, green happy, blue sad, red
angry, amber surprised, violet sleepy — while `THINKING 7S` counts the wait of a cold
model load.

- **Transport:** `POST <url>/v1/chat/completions`, `stream: true`,
  `chat_template_kwargs.enable_thinking = false` (without it Qwen spends the whole budget
  on reasoning and `delta.content` stays empty). Plain HTTP with a bearer key, LAN only.
- **Orb:** three segmented `lv_arc` rings plus one sweeping arc, a sphere scaled by the
  audio level and an 18-band equalizer (`lv_chart`). Sixteen objects, no canvas, no image
  assets. The bars are driven by a deterministic spectrum in this version; the 512-point
  FFT in `bsp/audio_spectrum.c` is wired up with the voice work, when there is real PCM to
  feed it.
- **Defaults:** no URL — `make provision` writes `ESP32_AI_URL` into
  `MONITOR_AI_URL` (oMLX listens on 8088, not 8000); the model is
  `Qwen3.6-35B-A3B-OptiQ-4bit`. The bearer key is read from
  `~/.omlx/lan_api_key.txt` into the board-creds payload and stored in NVS as
  `ai-key`; empty URL or key leaves the tab saying `OFFLINE - NO oMLX`.
- Full protocol, memory budget and limits: [`docs/ai-chat.md`](docs/ai-chat.md).

![AI tab](docs/ai-chat.png)
## Cameras

The cameras tab is a wall of four 368×154 tiles, filled from the
cam-dashboard service on the LAN rather than from the cameras directly: that
service already owns the Dahua/Hikvision credentials and the RTSP paths. The
board polls `<url>/api/overview` for names, online state and recording flags,
then pulls one still per online camera from
`<url>/api/frame?cam=<id>&w=368&h=154` and decodes it to RGB565 in PSRAM with
`espressif/esp_new_jpeg`. Each tile gets a `LIVE`, `REC`, `WAIT` or `OFFLINE`
badge over a dark caption strip; a camera that has never delivered a frame
shows a camera glyph and `NO SIGNAL`, and a camera that was live but has gone
away keeps its last frame dimmed.

![Cameras tab in the host simulator](docs/cameras-tab.png)

Tap any tile to open that camera full-screen. The view keeps the wall's poll
cadence and fills the panel from 368x154 to 752x315; `BACK` returns to the wall.

![Full-screen camera view in the host simulator](docs/cameras-fullscreen.png)

Stills are deliberate: four open MJPEG transcodes would cost the dashboard four
ffmpeg processes on the camera feeds, and the panel cannot decode four 10 fps
streams anyway. One request per camera per 15 s is about 110 KiB of PSRAM per
camera (decoded) plus the JPEG body.

| Setting | Default |
|---|---|
| `MONITOR_CAM_URL` | empty — e.g. `http://192.168.1.10:8099` |
| `cam-user` (NVS) | unset — same as the dashboard `DASH_USER` |
| `cam-pass` (NVS) | unset — same as `DASH_PASSWORD` |
| `MONITOR_CAM_PERIOD_S` | `15` |

The dashboard credentials live in NVS like the Home Assistant token. Up to six
cameras are kept; the 2×2 grid shows the first four and scrolls when there are
more.

## Mac metrics (MAC tab)

The board has no host link — the USB socket is the output-only console — so the
Mac publishes a JSON document over the LAN and the board polls it every
`MONITOR_MACMON_PERIOD_S` seconds. The publisher is a small stdlib-only script,
`tools/macmon/macmon.py`, which merges three cheap sources:

| Field group | Source |
|---|---|
| CPU total + per core, GPU, MHz, CPU/GPU temperature, fan, watts | `macmon pipe` (sudo-less IOReport) |
| memory breakdown, swap, uptime | `vm_stat`, `sysctl` |
| network rates, disk use, process table | `netstat -ibn`, `statvfs`, `top` |

Install it as a per-user login item (no sudo, survives reboots):

```sh
brew install macmon          # only needed for CPU/GPU/temperature fields
make macmon-install          # copies the daemon to Application Support + LaunchAgent
make macmon-status           # is it up, and on which URL
make macmon-ip               # the address the board should poll
```

The endpoint is unauthenticated and listens on every interface, because the
panel on the LAN is its only client; run it with `--host 127.0.0.1` if the
network is not trusted. Authenticating it is on the security backlog.

Then point the firmware at it and flash:

```sh
# sdkconfig / make menuconfig
CONFIG_MONITOR_MACMON_URL="http://192.168.1.10:9100/metrics.json"
```

The panel is a cache, not a request: sampling runs on its own tick, so the
board's poll never waits on `top`. When the Mac is asleep, off the network or
the agent is stopped, the panel keeps the last sample greyed and the header dot
turns red; the rest of the dashboard is unaffected, and the tab still opens.

Switching: `DASHBOARD | DEVICES | CAMERAS | MAC | AI`. The MAC view takes the height
that the dashboard's header and footer use, but the tab strip stays on screen:
it moves to the top edge and is lifted above the panels, so any tab — including
the way back — is one tap away. `MONITOR_UI_START_MAC` boots straight into it.

The view draws itself in one `LV_EVENT_DRAW_MAIN` callback — bars, graphs and
table rows are rects and lines. The graphs are btop's dotted fields: 2 px dots
on a 3 px row pitch, merged into runs, with a brighter dotted edge along the
curve; a polyline or a solid fill both read as a hairline or a block on a 7"
panel. A widget per cell would cost 20+ KB of the
~25 KB internal heap this board has free, and LVGL's bundled unscii fonts only
cover ASCII 0x20–0x7F, so braille and box-drawing glyphs are not an option
either.

![MAC tab in the host simulator](docs/baseline/mac-view.png)

## Configure

```sh
make menuconfig     # Monitor dashboard ->
```

Non-secret settings do not have to be typed into `menuconfig` for every build.
They live in a 0600 file outside the repository,
`~/.config/esp32-s3-monitor/secrets.env`, which `~/.zshrc` sources, and
`make provision` carries them into the gitignored `sdkconfig`. Credentials are
never compiled in: the same run writes them to a mode-600 payload for the serial
console (see below).

```sh
make provision                  # write what is set, skip what is not
make provision ARGS=--check     # report only; writes nothing, never prints values
```

Only non-secrets reach `sdkconfig`: `ESP32_WIFI_SSID` → `MONITOR_WIFI_SSID`,
`ESP32_HA_URL` → `MONITOR_HA_URL`, `ESP32_CAM_URL` → `MONITOR_CAM_URL`,
`ESP32_AI_URL` → `MONITOR_AI_URL`, `ESP32_TZ` → `MONITOR_TZ`. There is no build-time
password, token, user or API key. The five credentials (`ha-token`, `cam-user`,
`cam-pass`, `ai-key`, `panel-token`) are written as `name=value` lines to
`--board-creds-file`, defaulting to
`~/.config/esp32-s3-monitor/board-creds.env`; `ai-key` falls back to
`~/.omlx/lan_api_key.txt` and `panel-token` is shared with the hub's
`backend/.env`. `sdkconfig.defaults` is never touched — it is committed.

Wi-Fi credentials live in NVS: flash once, then `wifi <ssid> [pass]` on the
console. `make provision` seeds only the first-boot SSID from `sdkconfig`; there
is no password seed, so an unprovisioned board joins it as an open network or
stays offline. Once a record has been stored, NVS wins and the SSID seed is only
the fallback for a board whose NVS has never held one.

`wifi clear` stores an empty credential rather than deleting it, so a cleared
board stays offline across reboots even when `sdkconfig` still carries a seed.
`factory-reset yes` erases NVS, and the image's seed applies again on the next
boot.

The console is on UART0 by default (`CONFIG_MONITOR_REPL_CHANNEL`), so attach
`idf.py monitor` only when the channel is USB-JTAG. On UART0 use miniterm, which
sends the console's raw bytes without a line discipline of its own:

```sh
python3 -m serial.tools.miniterm /dev/cu.wchusbserial* 115200 --raw
```

| Console command | Effect |
|---|---|
| `wifi <ssid> [pass]` | join and store in NVS; ssid 1–32 chars, pass 0–63 (none = open network). On a board that booted offline, reboot afterwards so the HTTP, weather, Home Assistant, Mac and camera feeds start |
| `wifi clear` | store an empty credential: offline across reboots, and it takes precedence over the `sdkconfig` seed until `factory-reset` |
| `secret list` | list the five credential names; never prints values |
| `secret <name> <value>` | store a credential (1–255 bytes, no CR/LF); the value is **not echoed** as you type |
| `secret <name> clear` | clear a credential; the empty record survives a reboot |
| `status` | firmware, wifi state / ssid / ip / rssi / time, heap, running slot |
| `heap` | internal free, largest internal block, PSRAM free, console stack high-water mark |
| `reboot` | restart the board |
| `factory-reset yes` | erase NVS (Wi-Fi and every other setting) and restart; the image's `sdkconfig` Wi-Fi seed applies again |
| `help` | the command list |

The `secret` command is how credentials are rotated without a rebuild: for
example, `secret panel-token <value>` on the console plus the same value in the
hub's `PANEL_TOKEN` (sent as `X-Panel-Token`). `make provision-board` pushes the
same five names from the mode-600 payload in one pass for unattended setup.

The console echoes ordinary input, including a Wi-Fi passphrase; it goes to the
terminal and is never logged. A `secret <name> <value>` value is the exception:
after the space following `secret`, nothing is echoed until Enter, and neither
the value nor the completed line is logged. Backspace still edits the hidden
value, silently.

For unattended provisioning, `make provision` writes the five values as a
mode-600 `name=value` file; push that payload over the same serial port:

```sh
make provision                          # writes sdkconfig, backend/.env and board-creds.env
make provision-board PORT=/dev/cu.wchusbserial1420
# or: python3 tools/push_creds.py --port /dev/cu.wchusbserial1420 --payload FILE --baud 115200
```

The payload path is `~/.config/esp32-s3-monitor/board-creds.env` by default;
`make provision ARGS="--board-creds-file /path/to/file"` changes it. It is
created with mode 600 and is never committed. `make provision ARGS=--check`
writes none of the three files.

The file uses the hyphenated names from `secret list` (`ha-token`, `cam-user`,
`cam-pass`, `ai-key`, `panel-token`), one `name=value` per line; blank lines and
`#` comments are skipped. Values containing spaces are sent as one quoted
console token; values must be printable ASCII (0x20–0x7E), because the console
drops tabs, control bytes and non-ASCII bytes. The helper prints only
`ok`/`error` and the name — never a value,
including in an exception. It needs `pyserial`; `make ports` uses the same
environment. A name that is unknown or duplicated, an empty or 256-byte value,
and a payload that is not mode 600 are all refused before the port is opened.

- `MONITOR_WIFI_SSID` — the first-boot SSID seed only; there is no password
  seed. Empty means the board boots offline until `wifi <ssid> [pass]` runs.
- `MONITOR_DASHBOARD_NAME` — the name in the panel header and the web page
  title, default `Monitor`.
- `MONITOR_REMOTE_URL` — any URL returning a JSON object, for example
  `http://192.168.1.10:9100/metrics.json`.
- `MONITOR_REMOTE_KEY` — the numeric field to show (searched at the top level
  and one level deep, so `{"host":{"cpu":12.3}}` works with key `cpu`).
- `MONITOR_REMOTE_PERIOD_S` — poll interval, default 5 s.
- `MONITOR_HA_URL` / `MONITOR_HA_PERIOD_S` — the devices tab's URL and poll
  period; the `ha-token` credential is in NVS. Empty URL or token leaves it
  showing "Home Assistant offline".
- `MONITOR_AI_URL` / `MONITOR_AI_MODEL` — the AI tab's oMLX server and model id;
  the bearer key is the NVS credential `ai-key`. Empty URL or key leaves the tab
  offline; no key is stored in `sdkconfig` or `sdkconfig.defaults`.
- `MONITOR_AI_PERSONA` / `MONITOR_AI_MAX_TOKENS` / `MONITOR_AI_TIMEOUT_S` — the
  one-phrase persona, the reply budget (120 tokens) and the socket timeout (60 s,
  because a cold model load takes 13–18 s before the first header).

  tab; an empty URL or token leaves it showing `HOME ASSISTANT OFFLINE`.
- `MONITOR_MACMON_URL` — the `macmon.py` endpoint for the MAC tab, empty means
  the tab stays empty.
- `MONITOR_MACMON_PERIOD_S` — Mac poll interval, default 2 s.
- `MONITOR_CAM_URL` — the cam-dashboard service for the cameras tab; empty URL
  leaves it empty. The login credentials are the NVS entries `cam-user` and
  `cam-pass`.
- `MONITOR_CAM_PERIOD_S` — camera still interval, default 15 s.
- `MONITOR_UI_START_MAC` — boot straight into the Mac view instead of the
  dashboard; the tab strip switches either way.

## Versioning

`PROJECT_VER` in `CMakeLists.txt` is the single source: it is the version in the
panel footer, the boot log, the OTA image and `/api/metrics`. Bump it in the same
commit as the change — PATCH for a fix, MINOR for a feature; `make version`
prints it.

## Layout

```
main/
├── main.c                 app_main: NVS, metrics, display, UI, backlight, Wi-Fi
├── metrics.[ch]           sampler task + mutex-guarded snapshot
├── metrics_view.c         pure readers: names, units, history ring (shared with sim/)
├── mac_stats.[ch]         the Mac snapshot + CPU/rx/tx history rings
├── bsp/
│   ├── board_config.h     every pin and timing, single source of truth
│   ├── board_geometry.h   panel size and history depth, shared with the simulator
│   ├── ch422g.[ch]        expander driver with a shadow latch
│   └── bsp_display.[ch]   RGB panel, GT911, LVGL adapter, backlight
├── net/
│   ├── monitor_wifi.[ch]  station mode + reconnect + SNTP
│   ├── monitor_remote.[ch] optional HTTP JSON poller
│   ├── weather.[ch]       Open-Meteo poller for the weather card
│   ├── weather_text.c     WMO code -> label text, shared with the simulator
│   ├── ha_client.[ch]     Home Assistant states + service calls
│   ├── ai_sse.[ch]        SSE + [emotion] parser (pure C, host-tested)
│   ├── ai_chat.[ch]       oMLX request task, stream, view store
│   ├── cam_client.[ch]    cam-dashboard overview + JPEG stills
│   ├── http_service.[ch]  dashboard page, /api/metrics, OTA upload
│   └── mac_poll.[ch]      JSON poller for the MAC tab
└── ui/
    ├── ui_theme.h         colours, margins and the 800x480 layout
    ├── ui_icons.[ch]      card and device glyphs, drawn from primitives
    ├── ui_dashboard.[ch]  header, tabs, weather + Wi-Fi cards, footer, detail chart
    ├── ui_sources.[ch]    camera, device, Mac and AI summary cards
    ├── ui_weather.[ch]    weather card and its 24 h detail
    ├── ui_devices.[ch]    active-device tiles and their actions
    ├── ui_ai.[ch]         AI tab: transcript, chips, keyboard sheet
    ├── ui_visual.[ch]     the renderer interface the page talks to
    ├── ui_orb.c           HUD orb: rings, sphere, 18-band equalizer
    ├── ui_cameras.[ch]    2x2 camera wall with LIVE/REC/OFFLINE badges
    ├── lv_mem_psram.c     LVGL allocator backed by PSRAM
    └── ui_mac.[ch]        btop-style Mac view, drawn with draw primitives
backend/                   FastAPI hub: HTTPS API, source pollers, chat store
contract/                  v1 JSON schemas and examples (hub and firmware)
sim/                       host build: same UI, SDL window, fake data
tools/                     provision, certificates, macmon agent
docs/                      backend runbook, OTA notes, EIM config, QEMU plan, baseline frames
```

Rendering goes through `espressif/esp_lvgl_adapter` in `DOUBLE_FULL` tear-avoid
mode with two 750 KiB frame buffers in PSRAM (`bsp_display.c`). The network tasks never touch
LVGL: they publish into `metrics.c` under a mutex and the UI copies the
snapshot inside its own timer callback.

## Gotchas worth knowing

- **CH422G is write-only.** There is no readback of the output latch, so the
  driver keeps a shadow copy; writing a raw value clobbers the backlight.
- **Internal RAM is the tight budget, PSRAM is not.** After Wi-Fi+LVGL the board
  has ~30 KiB internal and 13 MB PSRAM. LVGL's allocator is therefore routed to
  PSRAM (`ui/lv_mem_psram.c`, `LV_USE_CUSTOM_MALLOC`): with the default C-library
  allocator a redesigned screen's hundred widgets land in internal RAM and the
  weather poll and the HTTP/OTA task fail to start (`ESP_ERR_HTTPD_TASK`).
  `log_heap()` prints both pools after each bring-up step.
- **Nothing may take a mutex that a module has not created yet.** The UI's 500 ms
  timer starts before `weather_start()` / `ha_start()`, so `weather_lock()` and
  `ha_lock()` tolerate a NULL handle; without that the first repaint asserts in
  `xQueueSemaphoreTake` and reboot-loops the board.
- **The GT911 reset is not a plain GPIO.** It needs EXIO1 plus a GPIO4 pulse in
  a specific order; `bsp_display.c` reproduces the vendor sequence.
- **No LCD reset pin and no DISP GPIO.** Both are on the expander, which is why
  the expander must come up before the panel.
- **The flash is octal, not quad.** Keep `CONFIG_ESPTOOLPY_OCT_FLASH=y` with
  OPI + DTR sample mode and 80 MHz; the panel and PSRAM both want bandwidth, so
  also keep `CONFIG_SPIRAM_XIP_FROM_PSRAM`. Dropping OCT_FLASH brings back the
  "qio mode is selected, will automatically switch" warning and a mode switch at
  every boot.
- **LVGL is pinned to 9.6.0.** It used to ask for `^9`, which resolves to the newest 9.x
  on a fresh worktree; 9.5 dropped the v8 aliases (`lv_obj_set_clickable`,
  `lv_obj_set_scrollable`, `lv_obj_set_hidden`) that `ui_dashboard.c` and friends use, and
  the build died. `idf_component.yml` now pins the version, so a clean checkout does not
  depend on the gitignored `dependencies.lock`.
- **32 MB flash, two 7.5 MiB OTA slots.** `CONFIG_ESPTOOLPY_FLASHSIZE_32MB`
  matches the chip and `partitions.csv` now accounts for all of it: two equal
  app slots, `otadata`, and a 16.9 MiB `storage` tail that is defined but not
  mounted. `make layout-check` asserts the table (alignment, contiguity, slot
  arithmetic, flash end) and that the image fills at most 75 % of a slot. Moving
  a board from the old 4 MiB table needs one USB erase + flash — see
  [OTA layout](docs/ota.md#migrating-from-the-4-mib-table).

## Status

**Working on hardware** (ESP32-S3-Touch-LCD-7C, verified on 2026-11-15):

```
I ch422g: expander at 0x24 ready on SDA47/SCL48, outputs 0xFFF7
I bsp_display: RGB panel up: 800x480, 2 frame buffer(s) in PSRAM
I bsp_display: cleared 2 framebuffer(s) to 0x0882
I gt911: controller at 0x5D, product id "911"
I bsp_display: touch ready (INT=0, addr 0x5D)
I wifi: got ip 192.168.1.20
I wifi: time synchronised: 2026-11-15 10:56:52 (TZ=UTC0)
```

- Panel light, dashboard rendered, weather + Wi-Fi + four feed cards updating.
- Touch taps open the weather and Wi-Fi detail charts; the four summary cards
  open the tab they summarise.
- Wi-Fi joins the configured AP; SNTP sets the header clock.
- Verified headlessly by dumping a framebuffer thumbnail over the console
  (`CONFIG_MONITOR_FB_DUMP`): `docs/baseline/base.v3.redesign.png` is the current
  layout and `base.v2.weather.png` the earlier weather frame. Decode a fresh one
  with `skills/esp32-s3-touch-lcd-7c/scripts/decode_thumb.py` and compare against
  the matching `.sha256`; `docs/baseline/README.md` explains each.
- The Cameras and MAC tabs render in the host simulator:
  `docs/cameras-tab.png` is the four-tab cameras view and
  `docs/baseline/mac-view.png` the MAC capture.

Known limits:

- Only the Wi-Fi SSID seed lives in `sdkconfig` (gitignored) — set it with
  `make menuconfig` under *Monitor dashboard* or `make provision`. The passphrase
  is a console value in NVS, and neither is written to `sdkconfig.defaults`.
- The framebuffer dump holds the console for ~30 s and adds enough memory
  pressure that `DOUBLE_FULL` tear mode can fail to initialise; it is off by
  default and only for bring-up.
- `REMOTE` stays `--` until `CONFIG_MONITOR_REMOTE_URL` points at a JSON endpoint.
- Time is UTC unless `CONFIG_MONITOR_TZ` is set to a POSIX zone such as `KST-9`.
- Internal RAM is tight: **27 KiB free** with Wi-Fi and weather running (PSRAM
  holds 13.4 MB free). Enough for the HTTPS server and OTA client as shipped;
  adding another network task needs the memory budget revisited first.

The bring-up recipe, the expander register map, and the panel-off triage list are
in `skills/esp32-s3-touch-lcd-7c/SKILL.md` (also installed at
`~/.agents/skills/esp32-s3-touch-lcd-7c`).

USB port selection, flashing and recovery are in
`skills/sync-esp32-7c/SKILL.md` (also installed at
`~/.agents/skills/sync-esp32-7c`).

# Panel hub backend

The hub is the single HTTPS endpoint the desk panel polls. It owns the API
tokens, keeps the slow upstream credentials (Home Assistant, cameras, oMLX,
macmon) on the Mac side, normalizes every source into two versioned JSON
documents, and proxies the few writes the panel needs. The firmware never talks
to Home Assistant, the camera dashboard or oMLX directly.

```
ESP32-S3 panel ── HTTPS 8097 (BACKEND_TOKEN) ──┐
                                               │
                                    panel-hub (FastAPI/uvicorn)
                                     │      │      │      │
                     HTTP            │      │      │      └── HTTP(S) ── oMLX :8088
                   ┌─────────────────┘      │      └────────── HTTP ── macmon :9100
                   │                        │
              Home Assistant :8123     Open-Meteo (public HTTPS)
                   │                        │
              cam-dashboard :8099 ──────────┘

panel-hub ── HTTPS 443 (PANEL_TOKEN, local CA) ── board /api/metrics, /update
```

The board half of that diagram arrives with the companion firmware plan. This
branch's firmware still serves plain HTTP on `CONFIG_MONITOR_HTTP_PORT`, has no
`MONITOR_PANEL_TOKEN`, and does not read `main/net/certs/`; until that plan
lands, the hub's board poll and OTA report offline and `PANEL_BASE_URL` /
`CA_CERTFILE` are not usable.

The hub is stateless apart from process caches and one SQLite file
(`/data/ai.sqlite3`, the eight-turn chat transcript). A restart is always safe:
`boot_id` changes, the caches start empty, and each source fills its section on
its next poll.

## Architecture

| Piece | File | Role |
|---|---|---|
| App and lifespan | `backend/app/main.py` | Mounts the routes, starts one task per configured source, closes the HTTP pools on shutdown. |
| Auth | `backend/app/auth.py` | Constant-time bearer check for every `/api/v1` route. |
| Settings | `backend/app/settings.py` | Pydantic settings read once from the environment and `backend/.env`. |
| Document state | `backend/app/state.py` | One process identity, the document revision, one `SectionCache` per source, and the two builders. |
| Cache | `backend/app/cache.py` | Keeps the last section, its age, validity, liveness and revision. |
| Sources | `backend/app/sources/` | HA, weather, macmon, cameras, AI relay and board poller/OTA. |
| Routes | `backend/app/routes/` | The HTTP surface. |
| Sessions | `backend/app/sessions.py` | SQLite transcript: eight turns, seven days, one transaction per turn. |
| Tab hint | `backend/app/tab.py` | Remembers `X-Panel-Tab` so camera stills are prefetched only while that tab is open. |

Each source owns a section and publishes a complete `DevicesSection`,
`WeatherSection`, `CamerasSection` or `MacSection`. The builder stamps
`valid` / `online` / `age_s` / `rev` from the cache, never from the source, so a
dead upstream keeps its last value on screen with the freshness lost.

### Poll cadence

| Source | Upstream | Interval | Cache TTL |
|---|---|---|---|
| Home Assistant | `GET /api/states` | 30 s | 45 s |
| Weather | Open-Meteo forecast | 15 min (15 s after a failure) | 30 min |
| Cameras | `GET /api/overview` | 15 s | 20 s |
| Camera stills | `GET /api/frame?...` | 15 s, cameras tab only | — |
| Mac | `macmon /metrics.json` | 2 s | 3 s |
| Board | `GET /api/metrics` | 5 s | 15 s |
| Board OTA verify | `GET /api/metrics` | 1 s for up to 60 s | — |

A cache TTL is a backstop for a source that stops publishing without saying
so, not the poll cadence. Every poller sleeps *after* its fetch, so one cycle
costs interval + fetch, and every failed fetch calls `invalidate()`; the TTL
therefore sits above one cycle (or, for the board, above three missed polls).
Equal TTL/interval values would mark a healthy source offline for the fetch
duration of every cycle.

Source loops start only when their configuration is complete: HA needs
`HA_URL` and `HASS_TOKEN`; macmon needs `MACMON_URL`; cameras need `CAM_URL`;
the board needs `PANEL_BASE_URL` and `PANEL_TOKEN`; oMLX needs `AI_URL`.
Weather has defaults and runs unless `WEATHER_ENABLED=false`.

### The tab hint

`GET /api/v1/state` and `GET /api/v1/mac` accept `X-Panel-Tab: dashboard |
devices | cameras | mac | ai`. The hint is recorded only after an authenticated
200, and only for those two paths. The camera prefetcher runs only while the
last hint is `cameras` and younger than 60 s (four missed state polls), so a
panel that loses power while on that tab does not leave ffmpeg running on the
dashboard forever.

That prefetch is not a wall-latency cache. It stores each still, which moves
`frame_seq`/`frame_age_s` and keeps the camera metadata warm, but the frame
route refetches the JPEG from the dashboard on every request and only then
returns it: a panel that opens the wall always gets a current still, and a
dashboard that has gone away is a 502 rather than a stale picture.

## HTTP contract

Both documents are defined in `contract/`:

- `panel-state.v1.schema.json` + `panel-state.v1.example.json`
- `panel-mac.v1.schema.json` + `panel-mac.v1.example.json`

The schemas are the authority for the firmware; the pydantic models in
`backend/app/models.py` mirror them field for field. Change both together and
bump `api` only for an incompatible change. `api` is `1` today.

### Routes

| Method and path | Auth | Answer |
|---|---|---|
| `GET /healthz` | none | `{"ok": true, "sources": {}}`; liveness only. |
| `GET /api/v1/state` | bearer | The panel document: `weather`, `devices`, `cameras`, `notices`. Always 200. |
| `GET /api/v1/mac` | bearer | The Mac document: `mac`. Always 200. |
| `POST /api/v1/actions` | bearer | `{"entity_id", "service"}`; 200 `{"ok": true, "item": ...}`, 422 invalid pair, 502 HA failure. |
| `GET /api/v1/cameras/{id}/frame.jpg` | bearer | One JPEG; 404 unknown id, 502 upstream failure. |
| `POST /api/v1/ai/chat` | bearer | SSE: `{"emotion"}`, `{"delta"}`, `[DONE]`; 503 when oMLX is unreachable. |
| `GET /api/v1/ai/session` | bearer | `{"ok": true, "turns": [{"user", "assistant"}]}`; 503 if the store is unusable. |
| `DELETE /api/v1/ai/session` | bearer | Clears the panel transcript; 503 if the store is unusable. |
| `GET /api/v1/device` | bearer | Board status (`online`, `version`, `partition`, `ip`, heap, PSRAM, RSSI, uptime, `age_s`). Always 200. |
| `POST /api/v1/device/ota` | bearer | Raw application image; 200 `{"ok": true, "ota": {...}}`, 413 too large, 400 empty/aborted, 409 already running, 502/504 board failures. |

There is deliberately no OpenAPI page (`docs_url`, `redoc_url` and `openapi_url`
are all `None`) and no endpoint that lists configuration.

### Envelope and freshness

Every document carries:

| Field | Meaning |
|---|---|
| `api` | Contract version, `1`. |
| `boot_id` | UUID of the hub process. A restart always changes it. |
| `rev` | Monotonic document revision: every section publish or invalidation advances it. |
| `<section>.rev` | Revision of that section only. |
| `<section>.valid` | The last value the source published was usable. |
| `<section>.online` | `valid` and the source is live and inside its TTL. |
| `<section>.age_s` | Seconds since that value, rounded; `null` before the first sample. |

A source that fails calls `invalidate()`: the last value stays, `valid` stays
true, `online` goes false, and `age_s` keeps counting. The state document's
`notices` list then says `<Source> data is stale`; a source that never delivered
a usable sample says `<Source> source offline`. At most three notices cross the
wire.

Responses are always `Cache-Control: no-store` and carry no `ETag`. A 304 would
freeze `online`/`age_s` until the content changed, which is exactly the field
the panel needs to see move.

### Caps

The firmware allocates fixed buffers, so the builder trims before sending:

| Value | Cap |
|---|---|
| Devices | 32 items (`total` / `active_total` keep the full count) |
| Cameras | 6 items |
| Weather hours | exactly 24 |
| Notices | 3 |
| Mac cores | 16 |
| Mac processes | 8 (`proc_total` keeps the full count) |
| Names / labels | byte budgets (40-byte name cap, 24-byte labels, 20-byte states) |

Trimming is UTF-8 safe: a multi-byte character is never split, even when the
pydantic character limit would have let it through.

### Errors

All API errors use one envelope:

```json
{"ok": false, "error": {"code": "board_unavailable", "message": "the board is unreachable"}}
```

The `message` is fixed text. No upstream URL, Basic header, bearer token or
board token is put in a response body or a log line. On the OTA route a board
401 becomes `502 board_unauthorized`: the panel's hub token was valid and the
fault is in the hub-to-board configuration. The metrics poll has no response to
carry it, so a 401 there only logs the rejection and leaves the board offline.

## TLS and certificates

The hub and the board use one local CA. Nothing in this path talks to a public
CA, and no certificate is committed.

### What is minted

`tools/certs.sh` (run with `make certs`) writes:

| File | Mode | Purpose |
|---|---|---|
| `backend/certs/ca.crt` | 644 | Public trust anchor; mounted into the hub. The companion firmware plan copies it into the board build. |
| `backend/certs/ca.key` | 600 | CA private key. **Never mounted into the container.** |
| `backend/certs/hub.crt` | 644 | Hub leaf, mounted at `/certs/hub.crt`. |
| `backend/certs/hub.key` | 600 | Hub key, mounted at `/certs/hub.key`. |
| `backend/certs/board.crt` | 644 | Board leaf, copied into the firmware bundle by the companion plan. |
| `backend/certs/board.key` | 600 | Board key, copied into the firmware bundle by the companion plan. |
| `main/net/certs/ca.crt` | 644 | Generated for the companion firmware plan; this branch does not read it. |
| `main/net/certs/board.crt`, `board.key` | 644 / 600 | Board identity for the companion firmware plan. |

Defaults:

| Certificate | Subject / SANs | Validity |
|---|---|---|
| CA | `panel-hub local CA`, `CA:TRUE, pathlen:0` | 3650 days |
| Hub | `CN=ap-mini.local`, DNS `ap-mini.local`, IP `192.168.68.101` | 825 days |
| Board | `CN=esp32-panel.local`, DNS `esp32-panel.local`, IP `192.168.68.123` | 3650 days |

`HUB_HOST`, `HUB_IP`, `BOARD_HOST` and `BOARD_IP` in `backend/.env` (or the
environment) change those SANs. An existing complete set is reused and verified;
changing an address needs `--force` because the old SANs cannot be extended.

### How the container sees it

Compose mounts exactly three files, each read-only:

```
./certs/hub.crt -> /certs/hub.crt
./certs/hub.key -> /certs/hub.key
./certs/ca.crt  -> /certs/ca.crt
```

The container runs as uid 10001, has `read_only: true`, a `tmpfs` at `/tmp`,
`no-new-privileges`, and the named volume `panel-data` at `/data`. Uvicorn is
started with `--ssl-keyfile /certs/hub.key --ssl-certfile /certs/hub.crt`, so
there is no plain-HTTP listener on 8097.

Those bind mounts keep the host's ownership and mode. Docker Desktop on macOS
remaps the owner, so a 0600 `hub.key` is readable; a Linux host does not. There
the key is owned by your user and uid 10001 cannot open it, and uvicorn exits
with a permission error on `/certs/hub.key`. Either hand the key to compose as
a secret (`secrets:` mounts it 0444 and read-only) or set a compose `user:`
override that matches the key's owner. Do not widen the key mode on the host.

`CA_CERTFILE=/certs/ca.crt` is how the hub verifies the board's leaf; the same
CA signs both leaves. The CA **key** stays in `backend/certs/ca.key` on the host
and is never part of the image or a mount.

### Client trust

Browsers and `curl` must trust `backend/certs/ca.crt`, otherwise
`https://ap-mini.local:8097` fails certificate verification even though the hub
is healthy:

```sh
curl --cacert backend/certs/ca.crt https://ap-mini.local:8097/healthz
```

A browser needs the CA imported into the macOS login keychain (or the browser's
own store) and marked trusted for SSL. When the companion firmware plan lands,
the panel bundles `main/net/certs/ca.crt` at build time and pins the local CA;
this branch's firmware does not read that directory.

The hub reaches the board at `PANEL_BASE_URL=https://192.168.68.123`, the IP SAN,
because Docker Desktop's resolver does not reliably answer `esp32-panel.local`,
once the companion firmware plan gives the board an HTTPS server.
`esptool`/mDNS names are for humans; the hub uses the reserved address.

### Rotation

`--force` re-mints the CA and both leaves, so this is an all-at-once rotation,
not a rolling one:

1. Pick a maintenance window; the panel cannot verify the hub or the board while
   the new set is being installed.
2. `make certs ARGS=--force` (or `tools/certs.sh --force`). It rewrites
   `backend/certs/` and `main/net/certs/`.
3. `make backend-up` (rebuild/restart) so uvicorn loads the new hub leaf.
4. Once the companion firmware plan lands, rebuild and reflash the firmware so
   it bundles the new `main/net/certs/` files. A board still serving its old leaf
   is no longer trusted by the hub, and a board still bundling the old CA no
   longer trusts the hub's leaf. (There is no board HTTPS server to rotate on
   this branch.)
5. Import the new `backend/certs/ca.crt` into the browser/macOS trust store and
   remove the old anchor.
6. Verify: `curl --cacert backend/certs/ca.crt https://ap-mini.local:8097/healthz`
   and check `make backend-state` for a healthy container; the panel's board
   status should show `online: true`.

The hub leaf expires in 825 days, the CA and board in ten years; `certs.sh`
warns when a leaf has less than 30 days left. There is no separate leaf-only
rotation command.

`make certs-dev` is different: it mints a 30-day set in `backend/certs-dev/`
and `main/net/certs-dev/`. It refuses to write into the production directories,
and the firmware never trusts it. Use it for throwaway local hub work, never for
a board build.

## Configuration

`backend/.env` is git-ignored and mode 600. `make backend-provision` writes it
from the same sources as the firmware credentials; `backend/.env.example` is the
committed template.

| Key | Default | Meaning |
|---|---|---|
| `BACKEND_TOKEN` | generated | Shared bearer secret the panel presents. Required; the app refuses to start without it. |
| `HA_URL` | `http://host.docker.internal:8123` | Home Assistant base URL. |
| `HASS_TOKEN` | from the secrets file | Home Assistant long-lived token. **Secret.** |
| `CAM_URL` | empty | cam-dashboard base URL; empty disables the cameras loops. |
| `CAM_USER` | empty | cam-dashboard Basic user. |
| `CAM_PASSWORD` | empty | cam-dashboard Basic password. **Secret.** |
| `MACMON_URL` | `http://host.docker.internal:9100/metrics.json` | macmon endpoint; empty disables the Mac poll. |
| `AI_URL` | empty | oMLX base URL; empty disables the AI relay. |
| `AI_KEY` | oMLX key file | oMLX bearer key. **Secret.** |
| `AI_MODEL` | `Qwen3.6-35B-A3B-OptiQ-4bit` | Model id sent to oMLX. Provisioner default, not a value copied from the secrets file. |
| `AI_DB_PATH` | `/data/ai.sqlite3` | Chat transcript inside the `panel-data` volume. Compose-pinned. |
| `AI_PERSONA` | `Pixl, the face on a 7-inch home instrument panel` | One phrase; the hub wraps it in the panel's prompt. |
| `AI_MAX_TOKENS` | `120` | Reply budget. |
| `AI_TEMPERATURE` | `0.7` | Sampling temperature. |
| `PANEL_BASE_URL` | `https://192.168.68.123` | Board HTTPS base URL. Must be `https://`. |
| `PANEL_TOKEN` | generated | Board's shared token, sent as `X-Panel-Token` once the firmware plan lands. **Secret.** |
| `CA_CERTFILE` | `/certs/ca.crt` | CA bundle used to verify the board. Compose-pinned. |
| `HUB_HOST` / `HUB_IP` | `ap-mini.local` / `192.168.68.101` | Hub SANs read by `make certs`. |
| `BOARD_HOST` / `BOARD_IP` | `esp32-panel.local` / `192.168.68.123` | Board SANs read by `make certs`. |
| `WEATHER_ENABLED` | `true` | Set `false` to stop all Open-Meteo egress. |
| `WEATHER_LAT` / `WEATHER_LON` | `32.1663` / `34.8433` | Weather location. |
| `WEATHER_LABEL` | `HERZLIYA` | Label on the weather card. |
| `WEATHER_TZ` | `Asia/Jerusalem` | Timezone for the 24 hourly values. |
| `MONITOR_TZ` | `Asia/Jerusalem` | Clock timezone. |

`AI_DB_PATH` and `CA_CERTFILE` are also set in compose's `environment:` block,
which wins over `.env`; they are container paths, not secrets. `AI_MODEL` comes
from the provisioner default unless `ESP32_AI_MODEL`/`AI_MODEL` is set.

Values may come from the process environment, the 0600 secrets file
`~/.config/esp32-s3-monitor/secrets.env`, the oMLX key file, an existing
`backend/.env`, or the defaults above, in that order. `BACKEND_TOKEN` and
`PANEL_TOKEN` are generated once and then reused from `backend/.env`; deleting
that file rotates both and requires reflashing the panel's token.

`make backend-provision` never prints a value: it prints the key, whether it is
set, and a character count. A value that cannot be represented unambiguously in
a dotenv file — a single quote combined with a double quote, a backslash or a
dollar sign, or any newline — makes provisioning exit 2 without writing; the
message names the character, never the value.

## Failure modes

Until the companion firmware plan lands, the board rows below are expected:
there is no HTTPS server or `PANEL_TOKEN` on the board yet, so the hub reports
it offline and `POST /api/v1/device/ota` cannot reach it.

| Failure | What the panel sees | What to check |
|---|---|---|
| Hub down / port closed | Panel's link dot red; requests time out. | `make backend-state`, `make backend-logs`. |
| `BACKEND_TOKEN` missing or empty | Container exits during settings validation. | `make backend-provision`, then `make backend-up`. |
| Certificate missing | Container fails to start (uvicorn cannot read `/certs`). | `make certs`, then `make backend-up`. |
| `hub.key` unreadable (Linux bind mount) | Container exits; uvicorn reports a permission error on `/certs/hub.key`. | Use compose `secrets:` (0444) or a `user:` override matching the key's owner. |
| Certificate expired or wrong SAN | TLS error on the panel; `curl` reports certificate verification failed. | Re-mint with `make certs ARGS=--force` and rebuild. |
| Home Assistant down | Last devices stay; `Devices data is stale`; taps return 502. | `HA_URL`, `HASS_TOKEN`, HA reachability. |
| HA never configured | Empty devices; `Devices source offline`. | Set `HA_URL` + `HASS_TOKEN`. |
| Open-Meteo down | Last forecast stays; `Weather data is stale`; retry after 15 s. | Hub egress; set `WEATHER_ENABLED=false` to silence. |
| macmon down / Mac asleep | Last Mac sample greyed; `online: false` after 3 s. | `make macmon-status`; `MACMON_URL`. |
| cam-dashboard down | Last camera list and stills stay; `Cameras data is stale`. | `CAM_URL`, `CAM_USER`, `CAM_PASSWORD`; dashboard health. |
| oMLX down | AI tab offline; `POST /ai/chat` returns 503 `ai_unavailable`. | `AI_URL`, `AI_KEY`; oMLX on port 8088. |
| `/data` unwritable | Chat still streams but is not stored; session routes return 503. | Volume permissions; `docker compose logs`. |
| Board unreachable | Device status `online: false`; OTA 502 `board_unavailable`. | `PANEL_BASE_URL`, board power/Wi-Fi, `CA_CERTFILE`. |
| Board token wrong | Board poll logs 401; OTA 502 `board_unauthorized`. | `PANEL_TOKEN` on both sides. |
| Board rejects an image | OTA 502 `ota_rejected` with the board status. | Image size/format, board OTA slot. |
| OTA takes too long | OTA 504 `ota_timeout`; the board may still boot the image. | Check the board version; do not retry blindly. |
| Hub restarted | New `boot_id`; empty documents until the first polls; chat history restored from SQLite. | Normal. |
| Time jumped backwards | Ages clamp at zero; freshness may look newer until the next poll. | Check host clock/SNTP. |

## Runbook

### First deploy

```sh
make certs                 # local CA + hub leaf + board leaf, firmware copies
make backend-provision     # backend/.env, mode 600; generates the two tokens
make backend-test          # the pytest suite; no certs, board or network needed
make backend-up            # build the image, start on 8097
make backend-state         # docker compose ps: wait for healthy
curl --cacert backend/certs/ca.crt \
  --resolve ap-mini.local:8097:127.0.0.1 https://ap-mini.local:8097/healthz
```

Expected: `{"ok":true,"sources":{}}`. The `--resolve` is only for a machine
where `ap-mini.local` does not resolve to the hub; it does not change the
certificate that is checked.

Flash the board with `main/net/certs/` in the build and configure its HTTPS
server with `board.crt`/`board.key` and `PANEL_TOKEN` **once the companion
firmware plan lands**. Until then this branch's firmware is plain HTTP, has no
`MONITOR_PANEL_TOKEN`, and does not read `main/net/certs/`, so the hub's board
poll/OTA report offline and `PANEL_BASE_URL`/`CA_CERTFILE` are not usable.

### Daily checks

```sh
make backend-state                    # container status and health
make backend-logs                     # follow, last 100 lines
make backend-provision ARGS=--check   # report only: key names, never values
```

An authenticated state read (the token is read from the file, not echoed):

```sh
token=$(sed -n 's/^BACKEND_TOKEN=//p' backend/.env)
curl --cacert backend/certs/ca.crt \
  --resolve ap-mini.local:8097:127.0.0.1 \
  -H "Authorization: Bearer $token" \
  https://ap-mini.local:8097/api/v1/state
```

`/healthz` is public and proves only that uvicorn is alive; the state and mac
documents prove that auth and the document builder work.

### Restart / update

```sh
make backend-down
make backend-up            # rebuilds from the current source
```

`docker compose down` keeps the `panel-data` volume. `docker compose down -v`
deletes the SQLite transcript; only do that when the chat history should go.

### Firmware update through the hub

```sh
curl --cacert backend/certs/ca.crt \
  --resolve ap-mini.local:8097:127.0.0.1 \
  -H "Authorization: Bearer $token" \
  -H "Content-Type: application/octet-stream" \
  --data-binary @build/esp32-s3-monitor.bin \
  https://ap-mini.local:8097/api/v1/device/ota
```

The request stays open for the upload plus up to 60 s of boot verification
(about 95 s for the current 1.4 MiB image; the enforced worst case is ~135 s,
and ~270 s at the 4 MiB cap). Set the client timeout above that. A second
upload while one is running gets 409 `ota_in_progress`. The verdict is
`updated`, `rolled_back` (the old version/partition still answering at the
deadline) or `unknown` (the board never came back).

### Certificate rotation

Follow the six steps under [Rotation](#rotation). In short:
`make certs ARGS=--force`, `make backend-up`, reflash the board, re-trust
`backend/certs/ca.crt`, then verify `/healthz` and the board status.

### Rollback

| What | How |
|---|---|
| Hub image | Check out the last good commit and `make backend-up` (compose rebuilds `panel-hub:latest`); there is no registry tag to pull. |
| Configuration | Restore the previous `backend/.env` from a password manager or re-run `make backend-provision`; do not keep it in git. |
| Certificate set | Re-mint from the previous parameters (`HUB_IP=... make certs ARGS=--force`) and reflash; older files are not archived automatically. |
| Chat history | Restore the `panel-data` volume backup, or `docker compose down -v` to start empty. |
| Firmware | Reflash the previous image over USB, or let the board's OTA rollback keep the running slot. |

A rollback that changes any certificate must reflash the board and re-trust the
CA on the browser side; a hub-only rollback with an unchanged certificate set
needs only `make backend-up`.

## Security notes

- Both API tokens are generated with `secrets.token_urlsafe(32)` and written
  only to `backend/.env` (600); the hub never prints them.
- `BACKEND_TOKEN` is compared with `secrets.compare_digest`; the route table is
  behind one dependency, so a new `/api/v1` route cannot accidentally skip auth.
- Possession of `BACKEND_TOKEN` is the entire authorization model in this
  version: any client holding it can read both documents, send actions and
  upload firmware. Panel pairing and per-panel identity are a later plan, so
  treat the token as the panel's password, keep `backend/.env` at 600, and
  rotate it with a fresh provision plus reflash if it may have leaked.
- Upstream credentials travel only in request headers. Error bodies use fixed
  text, and logs contain event names/status codes, not tokens or URLs with
  credentials.
- The container is read-only except `/data` and `/tmp`, runs unprivileged, and
  cannot gain privileges.
- Open-Meteo is the only egress that is not on the LAN; `WEATHER_ENABLED=false`
  removes it.
- `curl`/browser trust is separate from the firmware trust: installing the CA on
  the Mac does not configure the board, and flashing the board does not make a
  browser accept the hub.

## Tests and CI

```sh
make backend-test          # cd backend && uv run pytest -v
```

The suite is hermetic: `backend/tests/conftest.py` sets `BACKEND_TOKEN` to a
test value and blanks every upstream URL/token, so no test opens a socket to a
real service. `backend/tests/test_smoke.py` boots the whole app, fetches both
documents and validates those live response bodies against the contract
schemas. `backend/tests/test_contract.py` validates the committed examples
against the same schemas and parses them into the models.

`.github/workflows/ci.yml` runs the pytest suite with the contract file excluded,
then an explicit contract step, then `docker compose config`, on Ubuntu. It
installs no ESP-IDF, mints no certificates, needs no board and does not run the
simulator. The firmware plan adds its pure-C parser job to the same workflow.

A manual TLS check (needs `make certs`, but no board or upstream):

```sh
cd backend && bash tests/test_tls_smoke.sh
```

It asserts that HTTPS answers with the local CA and that the same port refuses
plain HTTP.

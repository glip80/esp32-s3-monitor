# OTA layout and the on-board HTTP service

The first bring-up used a single 4 MB `factory` partition on a 32 MB flash, which
left 28 MB unusable and meant every firmware change needed the USB cable. A
second layout gave the board two 4 MiB OTA slots; 1.6.0 replaces it with two
7.5 MiB slots and a reserved storage tail, so the whole chip is accounted for.
This document records that layout, how an update is pushed, and how to migrate a
board that still runs the 4 MiB table.

## The 32 MB table (1.6.0)

`partitions.csv`, 32 MB octal flash:

| Name | Type | SubType | Offset | Size | Purpose |
|---|---|---|---|---|---|
| `nvs` | data | nvs | 0x009000 | 24 KiB | Wi-Fi and panel settings (NVS) |
| `otadata` | data | ota | 0x00f000 | 8 KiB | which slot boots next |
| `phy_init` | data | phy | 0x011000 | 4 KiB | RF calibration |
| `ota_0` | app | ota_0 | 0x020000 | 7.5 MiB (0x780000) | slot A |
| `ota_1` | app | ota_1 | 0x7a0000 | 7.5 MiB (0x780000) | slot B |
| `storage` | data | spiffs | 0xf20000 | 16.9 MiB (0x10e0000) | reserved, not mounted |

The two slots are why this table exists: an image carrying fonts, a Hebrew face
and the hub client must not force a third table change. The image is ~1.7 MB, so
a slot is about 22 % full; the rest is deliberate headroom, not spare flash that
needs filling. `ota_1` starts at `ota_0.offset + ota_0.size` (0x7a0000), and
`storage` ends exactly at 0x2000000. The 56 KiB (0xE000) between `phy_init`
(ends 0x12000) and `ota_0` (0x20000) pads the app slot to the next 64 KiB
boundary; it is the only legal gap, because an app partition must be mapped on
a 64 KiB boundary.

There is no `factory` partition. The bootloader falls back to `ota_0` when
`otadata` is blank, and `esp_ota_get_next_update_partition()` then points at
`ota_1`; updates alternate between the two slots.

`make layout-check` is the host-side gate for this file. It needs no ESP-IDF and
no board, reads `partitions.csv` plus `build/esp32_s3_monitor.bin`, and prints
one JSON line:

```json
{"slot_kb":7680,"app_bytes":1745584,"fill_pct":22.2,"end":"0x2000000","flash":"0x2000000","verdict":"pass"}
```

It exits 1 on any error with or without `--assert`, so a script cannot mistake a
`"verdict":"fail"` for success. It fails on a flash size that is not a known
4/8/16/32/64 MB module (or is misaligned, or smaller than the table), a first
partition not at 0x9000 (the 0x1000 partition table sits at 0x8000), a partition
that is not 4 KiB aligned (or an app partition that is not 64 KiB aligned), an
overlap or a stray gap, unequal OTA slots or the wrong `ota_1` offset, a missing
or mistyped `otadata` (must be data/ota and 0x2000), a missing or mistyped
`storage` (must be data/spiffs), a table that does not end exactly at the flash
size, and an image over 75 % of a slot. A stale image (older than
`partitions.csv`) is a warning in the JSON, not a failure. Run
`make layout-self-test` to exercise the committed fixtures in
`tools/layout_fixtures/`; it needs no build.

The old 4 MiB table fails the gate for two reasons: it has no `storage`
partition, and it ends at 0x820000 of 0x2000000. `--flash` only accepts a real
module size, so `--flash 0x820000` cannot wave it through either.

## `storage` is reserved, not mounted

The tail is a `data`/`spiffs` partition so a future task can format and mount it
without moving an app slot, but nothing in the firmware references it today:
there is no `esp_spiffs` in any `REQUIRES` and no `esp_vfs_spiffs_register()`
call. It is reserved for one of three candidate uses, each of which waits for a
reason:

- **Certificate rotation.** A cert store would put long-lived credentials on a
  flash-write path. The sector budget is finite (~100k erase cycles, before NVS
  wear levelling), so a rotation policy has to exist first — with the HTTPS
  work, not before it.
- **Logs.** They already go to the hub over `/api/metrics` and the backend's
  ingest, so a local ring would duplicate them and need its own upload path.
- **Screenshots.** They are generated on demand and never cached on the panel.

Mounting it later is its own task: it needs a format version, a mount/format
policy and a wear story. It must stay a data partition after `ota_1`; growing
either app slot into it would move the other slot and force another erase.

## Migrating from the 4 MiB table

An OTA image cannot perform this migration: a partition table is written by the
flasher, not by an app image. The offsets also moved (`ota_1` from 0x420000 to
0x7a0000), so the running 4 MiB table and the 1.6.0 layout are different
geometries; an OTA would leave the old table in place behind the new image. One
USB flash is mandatory:

```sh
make erase     # idf.py erase-flash: wipes the whole 32 MB chip
make flash     # bootloader + the new table + the app in ota_0
```

`make erase` wipes NVS, and with it the Wi-Fi credential and every panel setting
stored there. The board comes back offline and has to be re-provisioned on the
console:

```sh
wifi <ssid> <pass>    # stores the credential in NVS and joins
reboot                # the HTTP, weather, HA, Mac and camera feeds start online
```

This is why the NVS credential store and the console landed first (Task 1): the
erase is unavoidable, and the alternative was rebuilding with the passphrase in
`sdkconfig` for every reflash. The cost is one erase + one USB flash (minutes,
not an OTA), all NVS state lost, and the Wi-Fi credential entered once. There is
no way to keep NVS across the table change without backing up the flash, and
carrying stale NVS across a layout change is not worth the risk.

After the first boot, `otadata` is blank, so the bootloader boots `ota_0`; the
first OTA targets `ota_1`. `GET /api/metrics` should report `"partition":"ota_0"`
and `"next_partition":"ota_1"` before the first push.

### Rollback to the previous table

The old layout is one commit away, but it also needs a deliberate erase:

```sh
git checkout <prev> -- partitions.csv
make build                     # current sources, old table
make erase && make flash
```

This restores the old table but builds the *current* firmware against it; it does
not produce the 1.5.x image. To restore the 1.5.x firmware as well, build from
the old commit (or a worktree checked out at it) instead of taking only its
table.

Then re-enter Wi-Fi with `wifi <ssid> <pass>`. The erase is part of the
rollback, not optional: it clears `otadata`, which under the new table may point
at `ota_1`, and the old table puts `ota_1` at 0x420000 instead of 0x7a0000, so
without the erase the bootloader can select a slot holding the new layout's
data. The 1.5.x image also predates this table and has no concept of `storage`.

## Update flow

1. The board serves `GET /` — a page with live values and a firmware upload
   field — plus `GET /api/metrics` (JSON) and `POST /update` (raw image body).
2. `POST /update` streams the body straight into the inactive slot with
   `esp_ota_write()`, calls `esp_ota_end()` (which validates the image), then
   `esp_ota_set_boot_partition()` and reboots after the response is flushed.
3. `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is set: a freshly updated image boots
   as `ESP_OTA_IMG_PENDING_VERIFY`. `app_main()` marks it valid only once the
   dashboard is up. An image that crashes or hangs before that is rolled back to
   the previous slot by the bootloader on the next reset.

The body must carry `Content-Length` (a browser `fetch`/XHR and
`curl --data-binary` both do); the handler writes in 1 KiB chunks so a 1.7 MB
image never sits in RAM.

## Pushing an image

```sh
make build
make layout-check
curl --cacert backend/certs/ca.crt \
  -H "X-Panel-Token: <panel-token>" \
  --data-binary @build/esp32_s3_monitor.bin https://<board-ip>/update
```

or open `https://<board-ip>/` — the page is an anonymous static shell with no
values or credentials in it, and prompts for the panel token on first load. The
board logs the slot it booted from, and `GET /api/metrics` reports `version`,
`partition`, the slot that the next update would target, and the slot size.

The board presents a leaf signed by the local CA. `GET /api/metrics` and
`POST /update` require the panel token (generated on the hub), so pass `--cacert`
and the header; the browser page sends it on both requests and keeps it in
`sessionStorage` only. `GET /` itself is ungated so a first-time browser can
load the shell and enter the token.

## Hub compatibility

`/api/metrics` now reports `"slot_kb":7680` and `"next_partition":"ota_1"` (or
`ota_0` after a push), alongside `version` and `partition`.

The hub's `BoardSource.ota` must size its upload timeout and body cap from
`slot_kb`, not from a literal 4 MiB. This is a **change request against
`2026-11-16-panel-hub-backend.md` Task 9** (in re-review); this plan does not
edit that document. Until that change lands, the hub's 4 MiB OTA cap stays as it
is: the ~1.7 MB image is well under it, and the larger slots are firmware
headroom rather than a demand that the hub accept a bigger body today. Raising
the cap is the backend's decision and belongs in that plan.

The hub's success rule — `version` or `partition` changed within 60 s — is
unaffected: the slots still alternate, so `partition` flips on every successful
push.

## Rollback test

Build an image that panics before `esp_ota_mark_app_valid_cancel_rollback()`
(for example a deliberate `abort()` in `app_main`), push it over OTA, and watch
the bootloader revert to the previous slot after the panic. The serial log shows
`Rollback` / `boot partition` lines from the second-stage bootloader.

## Two images: dashboard and Hermes Gadget

The 7C board carries two applications in the same 32 MB table: the dashboard in
`ota_0` (1.6.0 at the time of writing) and the Hermes Gadget firmware in
`ota_1`. Both use the layout recorded above, so switching images needs neither
USB nor a partition-table change. The gadget checkout is
`<hermes-gadget-sdk>`, pinned to release `v0.6.0` on branch
`feat/ws-touch-lcd-7c`; its 7C build uses `partitions-ws-touch-lcd-7c.csv`, a
byte-identical copy of this repo's `partitions.csv` scoped to that board.

From dashboard mode, `POST /update` writes the inactive slot: the gadget image
lands in `ota_1`, becomes the boot partition and reboots into the gadget. The
return trip does not rewrite flash. Each image can point `otadata` at the other
slot and restart.

### Switching slots

- **Dashboard image** — the serial console has a `switch` command. It resolves
  the running `ota_X`, prints `switching to ota_Y`, sets the other slot as boot
  and reboots. `help` lists it.
- **Gadget image** — use the device action `gadget_action name=firmware.switch`
  (through Hermes or the gateway). It returns `{"slot":"ota_0"}` and schedules
  the restart after the result has left over the WebSocket. On the gadget this
  device action is the only switch path; the serial `switch` command belongs to
  the dashboard image alone.

The dashboard's serial `switch` command and the gadget's `firmware.switch`
action each check the candidate before making it bootable: both read the first
byte and require the ESP-IDF app descriptor `0xE9`. The dashboard additionally
resolves the slot by partition subtype and label so it cannot select a non-OTA
slot; the gadget-side check lives in the SDK checkout, not in this repository's
diff. A blank or unwritten slot is reported as an error and the board stays on
the running image. The choice is stored in `otadata`, so a power cycle boots
the last selected slot.

### Pairing-gated rollback

`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` is set in both images. An image
installed over OTA boots as `ESP_OTA_IMG_PENDING_VERIFY` and must call
`esp_ota_mark_app_valid_cancel_rollback()` before the bootloader will keep it
after a reset.

The dashboard marks itself valid once the UI is up. The gadget marks itself
valid only when it is **online and paired**; the check is deliberately
independent of display, expander and codec bring-up. The core's early confirm
from `welcome` is gated off by `EspUpdater::allow_confirm()` until the app task
opens it, so receiving a welcome while still unpaired cannot cancel the
rollback timer too soon. Success logs `OTA image marked valid`. A gadget image
that crashes, hangs, or is reset before pairing stays `PENDING_VERIFY` and the
bootloader returns to the previous slot on the next reset, logging `Rollback`
and `boot partition` lines.

### Only app images go to `/update`

`POST /update` accepts a raw ESP-IDF **application image**. For the gadget that
is `firmware/esp32/build-7c/hermes_gadget.bin` from the SDK checkout; its first
byte is `0xE9`. Never push a merged/full-flash image: one produced by
`idf.py merge-bin` carries the bootloader and partition table and would
overwrite the resident dashboard's slots and layout. The dashboard writes
wherever the flashed table says the inactive slot is, so verify the live
layout (`/api/metrics` `slot_kb`) before pushing.

```sh
source ~/.espressif/tools/activate_idf_v5.5.6.sh
# Absolute path back to this repo: the cd below leaves backend/certs/ca.crt behind.
REPO=/absolute/path/to/bionic-gecko
cd <hermes-gadget-sdk>/firmware/esp32
idf.py -B build-7c build
od -An -tx1 -N1 build-7c/hermes_gadget.bin   # expect: e9
curl --cacert "$REPO/backend/certs/ca.crt" \
  -H "X-Panel-Token: <panel-token>" \
  --data-binary @build-7c/hermes_gadget.bin https://<board-ip>/update
```

To come back, invoke `gadget_action name=firmware.switch` on the gadget, then
check `GET /api/metrics` for `"partition":"ota_0"`. The dashboard's serial
`switch` performs the same step from the other side. A USB flash of the gadget
image writes it at `0x20000` (`ota_0`) and **overwrites the dashboard slot**;
reserve that for recovery, not for the switch test.

## Security

The board serves HTTPS on 443 with a leaf signed by the local CA and keeps its
copy of that CA in `main/net/certs/`. `GET /api/metrics` and `POST /update`
require the panel token in the `X-Panel-Token` header; an unset token fails
closed, so no caller is accepted. `GET /` is an anonymous static shell with no
values or credentials in it: the browser prompts for the token once and keeps
it in `sessionStorage` only. The hub sends its own `PANEL_TOKEN` on every board
request.

No credential is compiled into a firmware image. The panel token lives in NVS
alongside `ha-token`, `cam-user`, `cam-pass` and `ai-key`. Set or rotate one on
the serial console with `secret <name> <value>` — `secret list` names them and
never prints values, `secret <name> clear` removes one — or push the mode-600
payload from `make provision-board PORT=...`. After rotating `panel-token`,
set the hub's `PANEL_TOKEN` to the same value and restart the hub.

Token plus TLS closes the unauthenticated OTA path without hardware changes.
Secure Boot v2, signed OTA, flash encryption, NVS encryption and anti-rollback
are still opt-in because they burn eFuses or need a key partition; see
[Security and opt-in hardware hardening](security.md) before enabling them.

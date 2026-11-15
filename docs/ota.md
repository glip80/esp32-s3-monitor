# OTA layout and the on-board HTTP service

The first bring-up used a single 4 MB `factory` partition on a 32 MB flash, which
left 28 MB unusable and meant every firmware change needed the USB cable. This
document records the layout that replaced it and how an update is pushed.

## Partition table

`partitions.csv`, 32 MB octal flash:

| Name | Type | SubType | Offset | Size | Purpose |
|---|---|---|---|---|---|
| `nvs` | data | nvs | 0x009000 | 24 KiB | Wi-Fi/NVS state |
| `otadata` | data | ota | 0x00f000 | 8 KiB | which slot boots next |
| `phy_init` | data | phy | 0x011000 | 4 KiB | RF calibration |
| `ota_0` | app | ota_0 | 0x020000 | 4 MiB | slot A |
| `ota_1` | app | ota_1 | 0x420000 | 4 MiB | slot B |

The image is ~1.4 MB, so 4 MiB per slot leaves room to grow; the remaining
~24 MB stays contiguous and unallocated on purpose. A data partition (metric
log, assets) is a separate decision and can be appended after `ota_1` without
moving either app slot, so it does not force another reflash.

There is no `factory` partition: the bootloader falls back to `ota_0` when
`otadata` is blank, and `esp_ota_get_next_update_partition()` then points at
`ota_1`. Updates alternate between the two slots.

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
`curl --data-binary` both do); the handler writes in 1 KiB chunks so a 1.4 MB
image never sits in RAM.

## Pushing an image

```sh
make build
curl --data-binary @build/esp32_s3_monitor.bin http://<board-ip>/update
```

or open `http://<board-ip>/` and pick the `.bin`. The board logs the slot it
booted from, and `GET /api/metrics` reports `version`, `partition` and the slot
that the next update would target.

## Rollback test

Build an image that panics before `esp_ota_mark_app_valid_cancel_rollback()`
(for example a deliberate `abort()` in `app_main`), push it over OTA, and watch
the bootloader revert to the previous slot after the panic. The serial log shows
`Rollback` / `boot partition` lines from the second-stage bootloader.

## Security

There is no authentication: anyone on the LAN can read the values and flash the
board. That matches a home instrument panel on a trusted network. Do not expose
port 80 to the internet; if that is ever needed, put the OTA endpoint behind a
reverse proxy with auth and TLS termination.

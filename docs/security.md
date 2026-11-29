# Security and opt-in hardware hardening

This document records the trust model the board and hub ship with, then the
hardware features you can opt into on a device you own.

## What is on today

- **Transport.** The board serves HTTPS on 443 with a leaf signed by the local
  CA. `make certs` mints the CA and both leaves into `backend/certs/` and
  `main/net/certs/`; a build with no certificates fails at configure time, so
  the board never starts an unauthenticated listener.
- **Board auth.** `GET /api/metrics` and `POST /update` require the panel token
  in `X-Panel-Token`, compared in constant time. An unset token fails closed.
  `GET /` is an anonymous static shell with no values and no credentials: the
  browser prompts for the token and keeps it in `sessionStorage` only.
- **Hub auth.** The hub is HTTPS on 8097, checks a bearer token on every
  `/api/v1/*` route, and sends the matching panel token to the board.
- **Credentials.** `panel-token`, `ha-token`, `cam-user`, `cam-pass` and
  `ai-key` live in NVS. None is a `CONFIG_MONITOR_*` value, so no credential is
  in a built image. Rotate one with `secret <name> <value>` on the serial
  console; `secret list` names them without printing values and
  `secret <name> clear` removes one. `make provision-board PORT=...` pushes the
  mode-600 payload for unattended setup. After rotating `panel-token`, set the
  hub's `PANEL_TOKEN` to the same value and restart the hub.
- **OTA recovery.** `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` boots a freshly
  updated image as `ESP_OTA_IMG_PENDING_VERIFY`. `app_main()` marks it valid
  once the dashboard is up; a crash before that reverts to the previous slot.
  This is rollback, not anti-rollback (see below).

Certificates, `sdkconfig` and credential payloads stay git-ignored. Minting,
rotation and the partition-table rollback runbook are in [OTA](ota.md) and the
[backend runbook](backend.md).

## Why the hardware features are not default-on

Each of these burns an eFuse once or writes a key partition to flash. Both
survive a normal erase and a reflash, and neither can be undone in software: a
board with a missing key or a burned security version stops booting. A public
default build therefore cannot enable them safely. They are a per-device
decision, made with a spare board and offline key backups.

The names below are the ESP-IDF 5.5 symbols, as used in `sdkconfig` (or the
values shown in `make menuconfig`).

| Goal | Exact Kconfig names | Irreversible step |
| --- | --- | --- |
| Secure Boot v2 | `CONFIG_SECURE_BOOT=y`, `CONFIG_SECURE_BOOT_V2_ENABLED=y`, `CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME=y` (RSA-3072, the scheme for ESP32-S3; `CONFIG_SECURE_SIGNED_APPS_ECDSA_V2_SCHEME=y` where the SoC supports it), `CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=y`, `CONFIG_SECURE_BOOT_SIGNING_KEY="..."` | Burns the public-key digest eFuse on first boot; JTAG and ROM BASIC are disabled by default. |
| Signed OTA | `CONFIG_SECURE_SIGNED_ON_UPDATE=y` (automatic with Secure Boot). Without hardware Secure Boot: `CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT=y`, `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y`, a signing-scheme choice and `CONFIG_SECURE_BOOT_SIGNING_KEY`. | Signing key must be kept safe; once required, an unsigned image is rejected. |
| Flash encryption | `CONFIG_SECURE_FLASH_ENC_ENABLED=y` and `CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE=y`. | The bootloader encrypts flash on first boot and burns `FLASH_CRYPT_CNT`; later reflashes need encrypted images and the saved key. |
| NVS encryption | `CONFIG_NVS_ENCRYPTION=y` (`default y` when flash encryption is on). Needs an `nvs_keys` partition, or HMAC protection with `CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y`. | The key partition or HMAC eFuse must survive; losing the key loses the panel token and Wi-Fi credential in NVS. |
| Anti-rollback | `CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK=y` (requires the already-set `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`) and `CONFIG_BOOTLOADER_APP_SECURE_VERSION=<n>`, plus `espefuse.py burn_efuse SECURE_VERSION <n>`. | Burning `SECURE_VERSION` is one-way: every later image must carry a version at least as high. |

Signed OTA is distinct from the rollback path above. `POST /update` writes a
raw application image, so with signing enabled the image must be signed at
build time; the hub forwards bytes and cannot sign them. Anti-rollback is also
distinct from rollback: rollback reverts a broken image, anti-rollback refuses
an older security version permanently.

### Order on a device

1. **Keep a recovery path before any eFuse is burned.** Have a spare board, the
   USB cable, a known-good image and offline backups of the signing key, flash
   encryption key and HMAC key. Run the whole sequence on the spare first.
2. Generate and back up the keys outside the repository. Never commit them or
   put a secret value in a `CONFIG_MONITOR_*` assignment.
3. Enable **signed OTA** first (software only, no eFuse) and push a signed image
   over the air to prove the build/sign path works.
4. Enable **Secure Boot v2**. Build and USB-flash a signed bootloader and app,
   confirm the board boots, and only then burn the key-digest eFuse. Use the
   reflashable/development digest mode first if you need one more recovery
   window.
5. Enable **flash encryption** and flash again; the first boot encrypts flash.
   Verify the board still boots and archive the encryption key before moving on.
6. Enable **NVS encryption** with the `nvs_keys` partition or HMAC key, then
   re-enter credentials with `secret` / `make provision-board`.
7. Enable **anti-rollback** and burn `SECURE_VERSION` last. Bump
   `CONFIG_BOOTLOADER_APP_SECURE_VERSION` with every later release; a lower
   version can never boot again.

Each step needs a USB flash. OTA cannot cross an eFuse or key-partition
boundary, so do not try to use `/update` to enable these features.

## Backlog

Deferred from this pass, tracked for a later task:

- Rate limiting on the hub's API and OTA routes and on the board's `/update`.
- Authenticated `macmon`; its endpoint today is unauthenticated, so bind it to
  `127.0.0.1` on an untrusted network.
- Encryption of the hub's SQLite chat store (`AI_DB_PATH`).
- HSTS and CSP response headers on the hub.

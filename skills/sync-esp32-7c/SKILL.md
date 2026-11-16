---
name: sync-esp32-7c
description: Use when flashing or recovering an ESP32 over USB on macOS — idf.py flash cannot find or open the port, esptool reports "Failed to connect ... No serial data received", the board exposes two USB-C sockets (native USB-Serial-JTAG vs a CH343 bridge), the screen stays dark after a clean flash, or a partition-table change left the board booting the wrong slot. Includes the Waveshare ESP32-S3-Touch-LCD-7C / 7C-BOX port map.
---

# Flashing an ESP32 over USB

Core principle: **prefer the chip's native USB-Serial-JTAG port** when the board
exposes one. It needs no driver, the ROM downloader still enumerates when the
application has wedged the USB stack, and it ignores baud rate. Treat a
USB-UART bridge (CH343, CP210x, FTDI) as the console and recovery alternative,
not the default flashing path.

This skill covers the transport. Panel, touch, expander and backlight faults are
not flashing faults — for the Waveshare 7C use `esp32-s3-touch-lcd-7c`.

## 1. Identify which socket you have

| Port type | macOS node | Driver | Notes |
|---|---|---|---|
| Native USB-Serial-JTAG (ESP32-S3/C3/C6/H2, GPIO19/20) | `/dev/cu.usbmodem*` | none | ROM downloader enumerates as `303a:1001`; baud is a no-op |
| USB-UART bridge: CH343 | `/dev/cu.wchusbserial*` | WCH CH34x | honours `-b 921600` |
| USB-UART bridge: CP210x | `/dev/cu.SLAB_USBtoUART*`, `/dev/cu.usbserial-*` | Silicon Labs | |
| USB-UART bridge: FTDI | `/dev/cu.usbserial-*` | built in | |

On the **Waveshare ESP32-S3-Touch-LCD-7C / 7C-BOX** both sockets exist and are
not interchangeable:

| Silk screen | Chip | Node | Role |
|---|---|---|---|
| **USB** | native USB-Serial-JTAG | `/dev/cu.usbmodem*` | flash here; no driver |
| **USB TO UART** | CH343 | `/dev/cu.wchusbserial*` | primary console, REPL, fast UART flash |

The CH343 needs `brew install --cask wch-ch34x-usb-serial-driver` plus a replug;
without it that socket never appears under `/dev/cu.*`.

Use `cu.*`, never `tty.*`: opening a `tty.*` node blocks until carrier detect.

## 2. Find the port

```sh
ls /dev/cu.*
python -m serial.tools.list_ports -v     # node + VID:PID + description, inside the IDF env
```

In a project with a helper Makefile (`esp32-s3-monitor`), `make ports` prints the
same, and `make flash` auto-detects when exactly one port exists. `make provision`
is the third helper there: render Wi-Fi, Home Assistant and oMLX credentials from
the environment into the gitignored `sdkconfig`, so a reflash never needs
`menuconfig` or a hand-copied secret.

The trailing digits of `usbmodem*` change with the hub and socket — copy the
current path, never hardcode one from an earlier session.

## 3. Flash

```sh
source ~/.espressif/tools/activate_idf_v5.5.6.sh
idf.py -p /dev/cu.usbmodem31101 flash monitor   # Ctrl+] leaves the monitor
```

- `idf.py flash` alone is enough; `monitor` only opens the console afterwards.
- `-b 921600` only speeds up a UART bridge. On native USB it changes a termios
  field the USB link ignores.
- With two devices attached, `idf.py` refuses to guess: pin `-p`.

**Layout** for this project's `partitions.csv` (32 MB flash):

| Offset | Image |
|---|---|
| `0x0` | `build/bootloader/bootloader.bin` |
| `0x8000` | `build/partition_table/partition-table.bin` |
| `0xf000` | `build/ota_data_initial.bin` (blank otadata) |
| `0x20000` | `build/esp32_s3_monitor.bin` (ota_0) |

Manual write, for when you are outside an IDF project or need explicit control
over the offsets and flags (esptool v4 syntax, run from the project root after
`idf.py build`):

```sh
python -m esptool --chip esp32s3 -p /dev/cu.usbmodem31101 write_flash \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xf000 build/ota_data_initial.bin \
  0x20000 build/esp32_s3_monitor.bin
```

Keep the blank `ota_data_initial.bin`: without it a stale otadata can send the
bootloader to the other app slot and boot the old firmware.

## 4. When it will not connect — in this order

1. **No `/dev/cu.*` node.** Hold **BOOT**, plug the cable into the native USB
   socket, release. `303a:1001` in `list_ports` means the ROM downloader is up.
2. **`could not open port ... Resource busy`.** A monitor, serial console or IDE
   still owns the node. Quit it (`Ctrl+]` for `idf.py monitor`), then retry.
3. **`Failed to connect ... No serial data received`.** Either the wrong socket
   is plugged in, or the running app has wedged the USB stack. Repeat step 1.
   The same message appears when a UART bridge is set to a baud it cannot carry —
   drop `-b` to the default.
4. **`Wrong boot mode detected (0x...)`.** The chip is not in download mode:
   hold BOOT while plugging or resetting, not after either has happened.
5. **`Detected size(32768k) larger than the size in the binary image header(16384k)`**
   in the boot log: `sdkconfig` lost `CONFIG_ESPTOOLPY_FLASHSIZE_32MB`, so the app
   header claims 16 MB and the bootloader trusts it over the chip.
6. **Port disappears mid-flash.** Cable, hub or power: use a known-good data
   cable, a direct Mac port instead of a hub, or the board's DC input.

## 5. After a successful flash

- Confirm the chip, not the config: `python -m esptool -p <port> flash_id` must
  report `Chip is ESP32-S3` and the real flash size.
- A screen that stays dark after a clean flash is usually **power**, not the
  image: the 7C's 7" backlight can exceed a Mac USB port's budget. Power from
  the DC jack (7–36 V) and keep USB attached for data.
- **Erase after a partition-table or flash-size change**, not after every build:
  `idf.py erase-flash` (or `make erase`) then flash. This wipes NVS, so runtime
  settings — and any credential a project keeps there — are lost. Credentials the
  firmware reads at *compile* time survive: on `esp32-s3-monitor` Wi-Fi comes from
  `CONFIG_MONITOR_WIFI_*` in `sdkconfig` (`make provision`), so an erase does not
  cost a re-provision. Check which kind a project uses before re-entering anything.
- Once the board runs firmware with OTA, a USB cable is not needed for every
  change; OTA is the faster loop after the first USB flash has established the
  partition layout.

### Verify the boot without a TTY

`Hash of data verified` is printed per image and proves nothing about `app_main`.
With no TTY available, reset through the USB serial control lines and capture a
few seconds of console inside the IDF environment:

```sh
source ~/.espressif/tools/activate_idf_v5.5.6.sh
python - <<'PY'
import serial, time
s = serial.Serial('/dev/cu.usbmodem31101', 115200, timeout=0.5)
s.setDTR(False); s.setRTS(True); time.sleep(0.15); s.setRTS(False)   # reset
end = time.time() + 15
while time.time() < end:
    print(s.read(8192).decode('utf-8', 'replace'), end='')
PY
```

A good boot starts at `rst:0x15 (USB_UART_CHIP_RESET)`, logs `App version`, then
reaches whatever the app prints for "running". A panic, a boot loop or a missing
network step appears only here, never in the flash output.

## Common mistakes

| Symptom or habit | Reality |
|---|---|
| Hardcoding `/dev/cu.usbmodem31101` | digits change with hub and socket |
| Using `tty.*` | open blocks on carrier detect |
| `-b 921600` on native USB | ignored; only UART bridges care |
| Flashing while a monitor runs | the port is exclusive |
| Erasing on every build | wipes NVS runtime settings for no gain; a plain flash is enough |
| Trusting `Hash of data verified` | it proves the write, not that the app boots |

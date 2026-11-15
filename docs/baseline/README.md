# Baseline frames

Reference captures of what the panel was actually fed, taken by dumping the
framebuffer over the console (`CONFIG_MONITOR_FB_DUMP`) and decoding it with
`skills/esp32-s3-touch-lcd-7c/scripts/decode_thumb.py`. Compare a new capture
against these to tell "the UI regressed" from "the backlight is off".

| File | What it shows |
|---|---|
| `base.v1.png` | First working frame: six metric cards, clock, footer. Captured before the weather card existed. |
| `base.v2.weather.png` | Adds the Herzliya weather card in the sixth slot: 24°, sun icon, 25°/13°, condition · humidity · wind. |

Both PNGs are 800x480 (160x96 thumbnail, nearest-neighbour upscaled 5x), so text
smaller than ~20 px is soft — read numbers from the large card values, not the
small captions.

**Note:** `base.v1.png` was recaptured on 2026-11-15 after the weather card
landed, so its bytes currently match `base.v2.weather.png`. Use the versioned
name for anything that needs the weather layout; v1 remains only as the name
requested for the first baseline.

Regenerate either one:

```sh
make flash            # with CONFIG_MONITOR_FB_DUMP=y
# capture the console to boot.log, then:
python skills/esp32-s3-touch-lcd-7c/scripts/decode_thumb.py boot.log out.png
```

The dump runs 20 s after boot (weather needs its first poll) and holds the
console for ~30 s.

Two readings in these frames are artifacts of the capture, not the steady state:

- **HEAP** shows only a few KiB because the 12 KB dump task is alive while the
  frame is grabbed; normal operation settles at **27 KiB internal**.
- **UPTIME** shows the capture moment (~20 s), so it is not a fault either.

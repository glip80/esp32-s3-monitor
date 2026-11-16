# Baseline frames

Reference captures of what the panel was actually fed, taken by dumping the
framebuffer over the console (`CONFIG_MONITOR_FB_DUMP`) and decoding it with
`skills/esp32-s3-touch-lcd-7c/scripts/decode_thumb.py`. Compare a new capture
against these to tell "the UI regressed" from "the backlight is off".

| File | What it shows |
|---|---|
| `base.v1.png` | First working frame: six metric cards, clock, footer. Captured before the weather card existed. |
| `base.v2.weather.png` | Adds the Herzliya weather card in the sixth slot: 24°, sun icon, 25°/13°, condition · humidity · wind. |
| `base.v3.redesign.png` | Two-tab redesign: card chrome and glyphs, centred clock, link pill, DASHBOARD/DEVICES strip, weather card with a single condition · humidity · wind line. Predates the Cameras and MAC tabs. |

All captures are 800×480 (160×96 thumbnail, nearest-neighbour upscaled 5×), so
text smaller than ~20 px is soft — read numbers from the large card values, not
the small captions.

`mac-view.png` is a host-simulator capture of the MAC tab, not a framebuffer
dump: the simulator renders all five tabs at 800×480. `docs/cameras-tab.png` is
the matching cameras capture, and `docs/baseline/dashboard.png` the dashboard.

`dashboard.png` is the simulator's view of the dashboard at the nominal preset:
the 2×3 grid (weather, Wi-Fi signal, cameras / devices, Mac, AI), the four
summary cards with their sub-lines, and the centred `SYS 47°C 26K 0D` footer
line between the IP address and the build string. `dashboard-1.5.3.png` is the
same preset on the commit before the change — the six internal metric cards it
replaced, kept as the "before" frame for the pull request. Both are simulator
captures, so they need no `.sha256` companion — determinism is asserted by the
check, not by a hash. Regenerate `dashboard.png` with
`./sim/build/sim --shot out.ppm --frames 400`, then
`sips -s format png out.ppm --out dashboard.png`; `make -C sim check` re-runs the
determinism and tap assertions on the same build (two runs must match, and a
summary card must land byte-identical on its tab). The check's hot preset peaks
at 66–71 °C, so the footer's amber state is exercised even though this frame is
the nominal one.

**Note:** `base.v1.png` was recaptured on 2026-11-15 after the weather card
landed, so its bytes currently match `base.v2.weather.png`. Use the versioned
name for anything that needs the weather layout; v1 remains only as the name
requested for the first baseline.

`base.v3.redesign.png` is the newest panel baseline. The dump waits 30 s so the
weather retry at 20 s has landed; the devices tab is not captured (it needs a
Home Assistant token, otherwise it only shows "offline"). The Cameras and MAC
tabs are newer than this frame and are covered by the simulator captures above.

It was captured just before the weather icon was reworked (the sun is now
centred with a small cloud in front, instead of being pushed out of its box),
and at this sampling that 52 px icon is a 10 px blob, so treat the icon area as
out of scope for this baseline. The rest of the two-tab frame still matches.

Regenerate a baseline:

```sh
make flash            # with CONFIG_MONITOR_FB_DUMP=y
# capture the console to boot.log, then:
python skills/esp32-s3-touch-lcd-7c/scripts/decode_thumb.py boot.log out.png
```

The dump runs 30 s after boot (the first weather poll at 5 s usually runs
before the link is up; the retry at 20 s is what fills the card) and holds the
console for ~30 s.

Two readings in the panel frames are artifacts of the capture, not the steady state:

- **HEAP** shows only a few KiB because the 12 KB dump task is alive while the
  frame is grabbed; normal operation settles at **27 KiB internal**.
- **UPTIME** shows the capture moment (~20 s), so it is not a fault either.

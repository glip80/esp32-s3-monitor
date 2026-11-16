# Camera full-screen view — design

Status: awaiting approval. Branch `feat/cameras-fullscreen`, based on
`feat/cameras-tab`.

## Intent

On the Cameras tab, a tap on a camera tile opens that camera large, filling
the panel, with one obvious way back to the wall. The wall is for glancing at
four cameras; the full-screen view is for actually looking at one.

## Goals

- Tap any tile → that camera fills the 800x480 screen.
- The picture keeps updating while open, at the feed's existing cadence.
- A `BACK` control returns to the wall, leaving its scroll position alone.
- Offline, connecting and recording states stay legible at full size.
- No extra network polling, no extra internal RAM, no new frame buffers.

## Non-goals

- Pan, tilt, zoom, playback or motion controls.
- A sharper image than the wall feed (separate follow-up, see Approaches).
- Moving between cameras without going back to the wall first.

## Constraints

- ESP32-S3 panel, 800x480 RGB565, LVGL 9, one 500 ms UI timer; only that timer
  touches LVGL.
- The client fetches stills at exactly 368x154 (`CAM_FRAME_W/H`), sized to the
  wall; a full-width fit scales ~2.04x to 752x315.
- Frames live in PSRAM, one UI-owned buffer per tile in `ui_cameras.c`. A
  rebuild frees and reallocates those buffers.
- Internal RAM is the scarce pool; PSRAM is not. The change must not grow
  internal allocations.
- A change under `main/ui/` is verified in the host simulator.

## Approaches

1. **Overlay that upscales the wall's still** (chosen). One module
   (`ui_cameras.c`), no client or network change, uses the frame already in
   PSRAM. The 2x upscale is visible but acceptable on a 7-inch panel; the
   frame refresh stays at one still per camera per 15 s.
2. **Fetch a dedicated full-width still while focused.** Native 752x315 pixels
   would be sharper, but it needs a focus API and a second ~500 KiB PSRAM
   buffer in `cam_client.c`, changes the dashboard load, and the cam-dashboard's
   maximum frame size is unverified from this repo. Better as a later
   enhancement if the upscale looks soft on the real panel.
3. **Reuse the metric-card detail overlay.** Not a fit: it is built in
   `ui_dashboard.c` around a chart and its close path belongs to that module;
   a camera view needs its own frame, badge and refresh wiring.

## Design

- `ui_cameras.c` gains a focused-tile index and a full-screen overlay created
  as a child of `lv_screen_active()`, 800x480, opaque `UI_BG`, raised above the
  header, tabs and footer.
- Each tile becomes one hit target: `LV_EVENT_CLICKED` on the tile opens the
  overlay for its index; image, scrim and labels are made non-clickable so a
  tap anywhere on the tile counts.
- Overlay layout, matching existing type and the metric-card detail:
  - camera name, Montserrat 28, at (24, 24);
  - state badge (LIVE / REC / WAIT / OFFLINE) beside or under the name in the
    tile's colours;
  - `BACK` button 104x40 at the top right, same card fill, 1 px border, radius
    12 and 14 px label as the metric detail's `CLOSE`;
  - the frame centred, `lv_image_set_scale(img, 523)` (752/368), using the
    tile's own `lv_image_dsc_t` and pixel buffer, with antialiasing on;
  - the header carries the camera name and state; no caption strip or corner
    badge is drawn over the picture, because the 315 px still below the (24, 24)
    title would only repeat what the header already says, and the metric detail
    reads the same way.
- Refresh: after the existing frame copy, if the focused tile's `seq` changed
  the overlay image is invalidated. The badge follows `online`,
  `recording` and `has_frame` with the same rules as the tile. With no frame
  the glyph and `NO SIGNAL` / `CONNECTING` are shown, and an offline frame is
  dimmed to 30 %.
- Rebuild: `rebuild()` closes the overlay before freeing the tile buffers, so
  the descriptor can never point at freed PSRAM. The wall returns unchanged.
- Back: delete the overlay; the wall is already where it was.

## Verification

- `make sim`: tap a tile, confirm the full-screen view, tap `BACK`, confirm the
  wall is back.
- `make sim-check`: add a headless assertion — a tap at a tile centre produces
  a frame different from the wall, and tile-then-`BACK` reproduces the wall
  frame byte for byte.
- Capture a screenshot for the README.
- Firmware build on the board is left to the person with the panel attached;
  the simulator compiles the same `main/ui/*.c` against the same LVGL tree.

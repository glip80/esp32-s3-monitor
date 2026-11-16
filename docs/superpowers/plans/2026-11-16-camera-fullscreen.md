# Camera Full-Screen View Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Tapping a camera tile opens that camera full-screen, keeps it updating, and offers a BACK control that returns to the wall.

**Architecture:** A runtime overlay in `main/ui/ui_cameras.c`, created as a child of the active screen above the header, tabs and footer. It reuses the wall tile's `lv_image_dsc_t` and pixel buffer, stretched to 752x315 with `LV_IMAGE_ALIGN_STRETCH`; the existing 500 ms refresh keeps it current. No client, network or PSRAM-buffer change. The host simulator gains a third tap point and headless assertions for open, caption-strip tap, offline state and BACK.

**Tech Stack:** C, ESP-IDF 5.5, LVGL 9.6, the host simulator (`sim/`), POSIX shell checks.

**Spec:** `docs/superpowers/specs/2026-11-16-camera-fullscreen-design.md`

## Global Constraints

- Panel is 800x480 RGB565; camera frames are exactly 368x154 (`CAM_FRAME_W/H`); the detail is 752x315 (`DETAIL_W/H`) stretched to the content width.
- No new network polling, no new frame buffers, no extra internal RAM.
- Only the 500 ms UI timer touches LVGL; the camera task publishes under `cam_lock`.
- Tile state rules stay LIVE / REC / WAIT / OFFLINE, with REC only while the dashboard is online.
- `rebuild()` must close the overlay before freeing tile pixel buffers.
- Host verification builds against `/Users/alex/projects/esp32-s3-monitor/managed_components/lvgl__lvgl` with `make -C sim check LVGL_DIR=...` in this worktree.

## Review Focus

- A tap on the caption strip or the empty-state glyph must open the view; those children are clickable today and would swallow it. Pinned by the strip-tap assertion.
- A camera-list change while the view is open must close it before `rebuild()` frees tile buffers, or the image descriptor points at freed PSRAM. No sim hook exists for list changes; the `rebuild()` ordering is reviewed, not rendered.
- Losing the dashboard or a camera while open must show OFFLINE and dim the picture rather than leave LIVE on screen. Pinned by the preset-4 render assertion and manual check.
- The first still after opening must replace `CONNECTING`/the glyph, and later stills must repaint. Manual in `make sim`.
- BACK after a dwell must return to the current wall, not a stale snapshot; the wall keeps refreshing while covered. Pinned by the chrome-band comparison; manual timing check.

---

### Task 1: Full-screen camera view

**Files:**
- Modify: `main/ui/ui_cameras.c`
- Modify: `sim/sim.h`
- Modify: `sim/main.c`
- Modify: `sim/check.sh`

**Interfaces:**
- Consumes: `cam_info_t`, `cam_infos()`, `cam_count()`, `cam_online()`, `cam_lock()`, `cam_unlock()`, `cam_tile_t`, `ui_icon_create()`, `UI_*` layout constants.
- Produces: no public API change. File-local `static void open_detail(int index)`, `static void close_detail(void)`, `static void detail_sync(void)`, `static void state_badge(bool online, bool recording, bool has_frame, const char **text, lv_color_t *color)`.

- [ ] **Step 1: Let the simulator carry three taps**

In `sim/sim.h`, change the arrays to three entries and the comment to "up to three taps, evenly spaced".

In `sim/main.c`:
- raise the limit from `>= 2` to `>= 3` in `parse_tap`, extend the initializer to `.tap_x = {-1, -1, -1}` and `.tap_y = {-1, -1, -1}`, and update `usage()` to say `--tap X,Y (up to three, repeatable)`;
- replace the two-tap timing block with one formula:

```c
const int at = (t + 1) * opts->frames / (opts->tap_count + 1);
if (i == at) {
    s_touch.x = opts->tap_x[t];
    s_touch.y = opts->tap_y[t];
    s_touch.pressed = true;
}
```

Two taps stay at 1/3 and 2/3 of the run, so existing checks keep the same timing.

- [ ] **Step 2: Write the failing headless checks**

Append to `sim/check.sh` before the final `echo`, and update that echo to mention the camera view:

```sh
# A camera tile opens that camera full-screen; the caption strip is part of the
# tile; BACK restores the wall. The chrome band (rows 0-99) is compared for
# BACK because stills advance between taps, while the header and tabs do not.
"$bin" --shot "$tmp/wall.ppm" --frames "$frames" --preset 0 --tap 350,77 >/dev/null
"$bin" --shot "$tmp/camopen.ppm" --frames "$frames" --preset 0 \
    --tap 350,77 --tap 208,185 >/dev/null
if cmp -s "$tmp/wall.ppm" "$tmp/camopen.ppm"; then
    echo "check: FAIL - tapping a camera tile did not open a full-screen view" >&2
    exit 1
fi

"$bin" --shot "$tmp/strip.ppm" --frames "$frames" --preset 0 \
    --tap 350,77 --tap 208,249 >/dev/null
if cmp -s "$tmp/wall.ppm" "$tmp/strip.ppm"; then
    echo "check: FAIL - tapping the caption strip did not open the view" >&2
    exit 1
fi

"$bin" --shot "$tmp/camback.ppm" --frames "$frames" --preset 0 \
    --tap 350,77 --tap 208,185 --tap 724,44 >/dev/null
chrome() { tail -c +16 "$1" | head -c $((100 * 800 * 3)) | md5 -q; }
if [ "$(chrome "$tmp/wall.ppm")" != "$(chrome "$tmp/camback.ppm")" ]; then
    echo "check: FAIL - BACK did not return to the camera wall" >&2
    exit 1
fi

"$bin" --shot "$tmp/cam4wall.ppm" --frames "$frames" --preset 4 --tap 350,77 >/dev/null
"$bin" --shot "$tmp/cam4open.ppm" --frames "$frames" --preset 4 \
    --tap 350,77 --tap 208,185 >/dev/null
if cmp -s "$tmp/cam4wall.ppm" "$tmp/cam4open.ppm"; then
    echo "check: FAIL - an offline camera tile did not open its view" >&2
    exit 1
fi
```

- [ ] **Step 3: Run the checks to confirm they fail**

Run: `make -C sim check LVGL_DIR=/Users/alex/projects/esp32-s3-monitor/managed_components/lvgl__lvgl`
Expected: `check: FAIL - tapping a camera tile did not open a full-screen view`.

- [ ] **Step 4: Add the overlay to `main/ui/ui_cameras.c`**

Add these file-local values and state:

```c
#define DETAIL_W UI_BODY_W
#define DETAIL_H ((CAM_FRAME_H * DETAIL_W + CAM_FRAME_W / 2) / CAM_FRAME_W)
_Static_assert(DETAIL_W == 752 && DETAIL_H == 315, "detail image must fill the body width");

static int s_detail_index = -1;
static lv_obj_t *s_detail;
static lv_obj_t *s_detail_img;
static lv_obj_t *s_detail_glyph;
static lv_obj_t *s_detail_note;
static lv_obj_t *s_detail_state;
static uint32_t s_detail_seq;
```

Add `state_badge()` and use it in the tile loop instead of the inline LIVE/REC/WAIT/OFFLINE branch. It takes the already-combined `online`, the camera's `recording`, and `has_frame`, and returns `OFFLINE`/`UI_MUTED`, `REC`/`UI_ERR`, `WAIT`/`UI_WARN`, or `LIVE`/`UI_OK` in that precedence.

Add the overlay functions:

- `static void close_detail(void)`: if `s_detail` exists, `lv_obj_delete()` it; null `s_detail`, `s_detail_img`, `s_detail_glyph`, `s_detail_note`, `s_detail_state`; set `s_detail_index = -1` and `s_detail_seq = 0`.
- `static void on_back_clicked(lv_event_t *e)`: `(void)e; close_detail();`
- `static void on_tile_clicked(lv_event_t *e)`: `open_detail((int)(intptr_t)lv_event_get_user_data(e));`
- `static void open_detail(int index)`:
  - return unless `0 <= index < s_count` and the tile and pixels exist;
  - `close_detail()`, then set `s_detail_index = index`;
  - create `s_detail = lv_obj_create(lv_screen_active())`; remove its style, size `BSP_LCD_H_RES` x `BSP_LCD_V_RES` at (0, 0), background `UI_BG` with a vertical gradient to `UI_BG_TOP`, `LV_OPA_COVER`, not scrollable;
  - camera name label: Montserrat 28, `UI_TEXT`, width `BSP_LCD_H_RES - 2 * UI_MARGIN - 128`, `LV_LABEL_LONG_DOT`, at `(UI_MARGIN, UI_MARGIN)`;
  - `s_detail_state` label: Montserrat 14, letter space 1, at `(UI_MARGIN, UI_MARGIN + 34)`;
  - BACK button: `lv_button_create`, 104x40, `LV_ALIGN_TOP_RIGHT` at `(-UI_MARGIN, UI_MARGIN)`, card fill, 1 px `UI_LINE` border, radius 12, shadow 0; a centred Montserrat 14 label `BACK`; event `on_back_clicked`;
  - `s_detail_frame = lv_obj_create(s_detail)`: `DETAIL_W` x `DETAIL_H`, `LV_ALIGN_CENTER`, radius 16 (the wall tiles' radius), `clip_corner` on, 1 px `UI_LINE` border, pad 0, not scrollable;
  - `s_detail_img` as a child of the frame: source `&s_tiles[index].dsc`, size `DETAIL_W - 2` x `DETAIL_H - 2` (inside the 1 px border), `lv_image_set_inner_align(s_detail_img, LV_IMAGE_ALIGN_STRETCH)`, `lv_obj_center()`, antialias on; no radius, clip or border on the image itself;
  - `s_detail_glyph = ui_icon_create(s_detail, UI_ICON_CAMERA, 64, UI_MUTED)` centred with a -10 px Y offset;
  - `s_detail_note` label: Montserrat 16, `UI_MUTED`, centred with a +48 px Y offset;
  - call `detail_sync()` once so the first painted frame has the right state.
- `static void detail_sync(void)`: no-op when the overlay is closed; copy one `cam_info_t` and `cam_online()` under `cam_lock()`/`cam_unlock()`; close the overlay if the index is out of range; otherwise compute `online`, `live`, call `state_badge()`, set the state text/colour, set image opacity to `LV_OPA_30` when offline, toggle the glyph and note on `live`, set the note to `CONNECTING` or `NO SIGNAL`, and invalidate the image when `s_tiles[s_detail_index].seq != s_detail_seq` before storing the new seq.

Wire it in:

- at the end of `ui_cameras_refresh()`, call `detail_sync()` when `s_detail != NULL`;
- in `rebuild()`, call `close_detail()` before the loop that frees `s_tiles[i].pixels`;
- in `tile_create()`, make the tile explicitly clickable and attach `on_tile_clicked` with `(void *)(intptr_t)index`; call `lv_obj_set_clickable(obj, false)` on `t->img`, `t->glyph`, `t->note`, `t->name`, `t->badge` and the scrim so a tap anywhere on the tile reaches it.

- [ ] **Step 5: Run the checks to confirm they pass**

Run: `make -C sim check LVGL_DIR=/Users/alex/projects/esp32-s3-monitor/managed_components/lvgl__lvgl`
Expected: `check: ok - ...` including the camera-view cases, with no compiler warnings from `ui_cameras.c`.

- [ ] **Step 6: Check the interaction in the window**

Run: `make -C sim run LVGL_DIR=/Users/alex/projects/esp32-s3-monitor/managed_components/lvgl__lvgl`
Then: open CAMERAS, tap a tile, confirm the large view fills the panel and updates within 15 s; tap BACK and confirm the wall is unchanged. `q` quits.

- [ ] **Step 7: Commit**

```bash
git add main/ui/ui_cameras.c sim/sim.h sim/main.c sim/check.sh
git commit -m "cameras: open a full-screen view on tile tap"
```

---

### Task 2: README and capture

**Files:**
- Create: `docs/cameras-fullscreen.png`
- Modify: `README.md`

**Interfaces:**
- Consumes: the working simulator from Task 1, including `--tap 350,77 --tap 208,185`.

- [ ] **Step 1: Capture the view**

```sh
sim/build/sim --shot /private/var/folders/y0/7hd4_kx508g6dhf35npbgt340000gn/T/opencode/camera-full.ppm \
    --frames 400 --tap 350,77 --tap 208,185
sips -s format png /private/var/folders/y0/7hd4_kx508g6dhf35npbgt340000gn/T/opencode/camera-full.ppm \
    --out docs/cameras-fullscreen.png
```

Open `docs/cameras-fullscreen.png` and confirm: name top-left, BACK top-right, a large still centred with rounded corners, no header/tabs/footer visible.

- [ ] **Step 2: Update `README.md`**

In the Cameras section, after `docs/cameras-tab.png`, add:

```markdown
Tap any tile to open that camera full-screen. The view keeps the wall's poll
cadence and fills the panel from 368x154 to 752x315; `BACK` returns to the wall.

![Full-screen camera view in the host simulator](docs/cameras-fullscreen.png)
```

In the headless-options block, add:

```sh
sim/build/sim --shot cam.ppm --tap 350,77 --tap 208,185  # cameras tab, first camera full-screen
```

- [ ] **Step 3: Commit**

```bash
git add README.md docs/cameras-fullscreen.png
git commit -m "docs: capture the full-screen camera view"
```

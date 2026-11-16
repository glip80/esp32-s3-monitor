#!/bin/sh
#
# Headless assertions for the host simulator. No baseline images: a frame is
# trusted when the same command reproduces it byte for byte, when the four
# dashboard scenarios differ, when the three camera-wall states differ, and when
# a tap changes the pixels. The binary itself refuses
# to write a frame that is one flat colour (see frame_looks_drawn()).
#
set -eu

bin=./build/sim
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sim-check.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM

frames=400

"$bin" --shot "$tmp/a.ppm" --frames "$frames" >/dev/null
"$bin" --shot "$tmp/b.ppm" --frames "$frames" >/dev/null
if ! cmp -s "$tmp/a.ppm" "$tmp/b.ppm"; then
    echo "check: FAIL - two identical runs differ; the frame is not deterministic" >&2
    exit 1
fi

for preset in 0 1 2 3; do
    "$bin" --shot "$tmp/p$preset.ppm" --frames "$frames" --preset "$preset" >/dev/null
done

distinct=$(md5 -q "$tmp"/p?.ppm | sort -u | wc -l | tr -d ' ')
if [ "$distinct" -ne 4 ]; then
    echo "check: FAIL - the four scenarios rendered $distinct distinct frames, want 4" >&2
    exit 1
fi

# The cameras tab: online, cameras down with the link up, dashboard down.
for preset in 0 2 4; do
    "$bin" --shot "$tmp/c$preset.ppm" --frames "$frames" --preset "$preset" --tap 350,77 >/dev/null
done

distinct=$(md5 -q "$tmp"/c?.ppm | sort -u | wc -l | tr -d ' ')
if [ "$distinct" -ne 3 ]; then
    echo "check: FAIL - the three camera-wall states rendered $distinct distinct frames, want 3" >&2
    exit 1
fi

"$bin" --shot "$tmp/tap.ppm" --frames "$frames" --tap 675,330 >/dev/null
if cmp -s "$tmp/p0.ppm" "$tmp/tap.ppm"; then
    echo "check: FAIL - --tap 675,330 changed nothing; the weather card did not open" >&2
    exit 1
fi

"$bin" --shot "$tmp/tab.ppm" --frames 600 --tap 230,75 >/dev/null
"$bin" --shot "$tmp/action.ppm" --frames 600 --tap 230,75 --tap 94,240 >/dev/null
if cmp -s "$tmp/tab.ppm" "$tmp/action.ppm"; then
    echo "check: FAIL - tapping a device action changed nothing" >&2
    exit 1
fi

# A camera tile opens that camera full-screen; the caption strip is part of the
# tile; BACK restores the wall.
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

# Stills are time-driven and the clock is frozen, so two runs of the same length
# end on the same frame and the wall comes back byte for byte.
"$bin" --shot "$tmp/camback.ppm" --frames "$frames" --preset 0 \
    --tap 350,77 --tap 208,185 --tap 724,44 >/dev/null
if ! cmp -s "$tmp/wall.ppm" "$tmp/camback.ppm"; then
    echo "check: FAIL - BACK did not return to the camera wall" >&2
    exit 1
fi

# The header carries the camera name, so the chrome band (rows 0-99) tells which
# camera a view shows. A tap that misses the picture must be absorbed by the
# overlay: (600,420) is over the wall's fourth tile but below the frame, so a
# leaking tap would switch the view to Main Garden.
chrome() { tail -c +16 "$1" | head -c $((100 * 800 * 3)) | md5 -q; }
"$bin" --shot "$tmp/camabsorb.ppm" --frames "$frames" --preset 0 \
    --tap 350,77 --tap 208,185 --tap 600,420 >/dev/null
if [ "$(chrome "$tmp/camopen.ppm")" != "$(chrome "$tmp/camabsorb.ppm")" ]; then
    echo "check: FAIL - a tap outside the picture fell through the camera view" >&2
    exit 1
fi

# The right-hand tile opens its own camera; its header names Back Garden, not
# CAM-01, which pins the index handed to the click handler.
"$bin" --shot "$tmp/camsecond.ppm" --frames "$frames" --preset 0 \
    --tap 350,77 --tap 600,185 >/dev/null
if [ "$(chrome "$tmp/camopen.ppm")" = "$(chrome "$tmp/camsecond.ppm")" ]; then
    echo "check: FAIL - the second tile opened the first camera's view" >&2
    exit 1
fi

"$bin" --shot "$tmp/cam4wall.ppm" --frames "$frames" --preset 4 --tap 350,77 >/dev/null
"$bin" --shot "$tmp/cam4open.ppm" --frames "$frames" --preset 4 \
    --tap 350,77 --tap 208,185 >/dev/null
if cmp -s "$tmp/cam4wall.ppm" "$tmp/cam4open.ppm"; then
    echo "check: FAIL - an offline camera tile did not open its view" >&2
    exit 1
fi

echo "check: ok - deterministic frame, 4 dashboard scenarios, 3 camera-wall states, weather tap, a device action round-trips, a camera view opens and closes"

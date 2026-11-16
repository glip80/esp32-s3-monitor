#!/bin/sh
#
# Headless assertions for the host simulator. No baseline images: a frame is
# trusted when the same command reproduces it byte for byte, when the four
# dashboard scenarios differ, when the three camera-wall states differ, when a
# tap changes the pixels, and when a feed card on the dashboard lands on the tab
# it names. The binary itself refuses
# to write a frame that is one flat colour (see frame_looks_drawn()).
#
# The AI assertions are the interesting ones: the sheet frame and the typed
# frame can only differ if a key press actually reached the textarea, because an
# empty draft sends nothing. The AI tab is index 4, so its shots say --tab 4.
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
    "$bin" --shot "$tmp/c$preset.ppm" --frames "$frames" --preset "$preset" --tap 305,77 >/dev/null
done

distinct=$(md5 -q "$tmp"/c?.ppm | sort -u | wc -l | tr -d ' ')
if [ "$distinct" -ne 3 ]; then
    echo "check: FAIL - the three camera-wall states rendered $distinct distinct frames, want 3" >&2
    exit 1
fi

# Dashboard grid: 240x154 cells from (24,108), 16 px gaps. The weather card
# moved to row 0 col 0 when the four feed cards took the rest, so its centre is
# 144,185 -- 675,330 is the AI card now, and tapping it would have kept this
# assertion passing for the wrong reason.
"$bin" --shot "$tmp/tap.ppm" --frames "$frames" --tap 144,185 >/dev/null
if cmp -s "$tmp/p0.ppm" "$tmp/tap.ppm"; then
    echo "check: FAIL - --tap 144,185 changed nothing; the weather card did not open" >&2
    exit 1
fi

# A feed card is a shortcut to its tab, so its tap frame must be byte-identical
# to a run that starts on that tab. Cameras/devices/Mac only: the AI page
# animates its orb from the moment it becomes visible, so its phase depends on
# when the tap landed and the two frames can never match byte for byte.
for pair in 656,185:2 144,355:1 400,355:3; do
    tap=${pair%:*}
    tab=${pair#*:}
    "$bin" --shot "$tmp/card$tab.ppm" --frames "$frames" --tap "$tap" >/dev/null
    "$bin" --shot "$tmp/tab$tab.ppm" --frames "$frames" --tab "$tab" >/dev/null
    # Without this guard the assertion passes vacuously if --tab ever renders
    # the dashboard: both sides would then be the same p0 frame.
    if cmp -s "$tmp/tab$tab.ppm" "$tmp/p0.ppm"; then
        echo "check: FAIL - --tab $tab rendered the dashboard" >&2
        exit 1
    fi
    if ! cmp -s "$tmp/card$tab.ppm" "$tmp/tab$tab.ppm"; then
        echo "check: FAIL - --tap $tap did not land on tab $tab" >&2
        exit 1
    fi
done

# The AI page animates its orb from the moment it becomes visible, so a whole
# frame depends on when the tap landed and can never match a run that starts on
# the tab. Crop to the transcript column, which does not animate: that region
# alone proves the tap arrived.
"$bin" --shot "$tmp/card4.ppm" --frames "$frames" --tap 656,355 --crop 272,108,504,224 >/dev/null
"$bin" --shot "$tmp/tab4.ppm" --frames "$frames" --tab 4 --crop 272,108,504,224 >/dev/null
if ! cmp -s "$tmp/card4.ppm" "$tmp/tab4.ppm"; then
    echo "check: FAIL - --tap 656,355 did not open the AI tab (transcript region differs)" >&2
    exit 1
fi

# --- AI tab -----------------------------------------------------------------
# 3rd tab, empty state.
"$bin" --shot "$tmp/ai.ppm" --tab 4 --frames "$frames" >/dev/null
if cmp -s "$tmp/p0.ppm" "$tmp/ai.ppm"; then
    echo "check: FAIL - --tab 4 rendered the dashboard" >&2
    exit 1
fi

# Tap the ASK SOMETHING field. Geometry: the page starts at x=24, the chat column
# at +248, so the field spans screen x 272..648 and SEND sits at 656..776. 460 is
# the middle of the field, not the button beside it.
"$bin" --shot "$tmp/ai_sheet.ppm" --tab 4 --tap 460,402 --frames "$frames" >/dev/null
if cmp -s "$tmp/ai.ppm" "$tmp/ai_sheet.ppm"; then
    echo "check: FAIL - tapping the field did not open the keyboard sheet" >&2
    exit 1
fi

# Sheet -> "q" -> SEND. A missed key leaves the draft empty and the frame stays
# identical to ai_sheet.ppm, so this only passes if the key press landed in the
# textarea and the message went through.
"$bin" --shot "$tmp/ai_typed.ppm" --tab 4 \
    --tap 460,402 --tap 137,200 --tap 628,138 --frames "$frames" >/dev/null
if cmp -s "$tmp/ai_sheet.ppm" "$tmp/ai_typed.ppm"; then
    echo "check: FAIL - keyboard path produced no message ('q' did not reach the textarea)" >&2
    exit 1
fi

# A quick prompt must produce a reply (the fake streams one over ~2.2 s).
"$bin" --shot "$tmp/ai_chip.ppm" --tab 4 --tap 352,356 --frames "$frames" >/dev/null
if cmp -s "$tmp/ai.ppm" "$tmp/ai_chip.ppm"; then
    echo "check: FAIL - tapping a quick prompt produced no reply" >&2
    exit 1
fi

# Ring saturation: the transcript keeps 8 messages, so `count` stops changing
# after four exchanges. A frame after five turns must still differ from one
# after four -- that only holds if the page tracks a monotonic sequence.
# Same frame count on purpose: the rings and the equalizer advance with the
# clock, so a different --frames would make the frames differ for reasons that
# have nothing to do with the transcript.
# Cropped to the transcript (page x 248..752, y 108..332): the orb outside the
# crop animates, and the last emotion differs between four and five turns, so a
# whole-frame comparison would differ for reasons unrelated to the transcript.
"$bin" --shot "$tmp/c4.ppm" --tab 4 --chats 4 --frames 200 --crop 272,108,504,224 >/dev/null
"$bin" --shot "$tmp/c5.ppm" --tab 4 --chats 5 --frames 200 --crop 272,108,504,224 >/dev/null
if cmp -s "$tmp/c4.ppm" "$tmp/c5.ppm"; then
    echo "check: FAIL - the fifth reply did not reach the transcript (ring saturation)" >&2
    exit 1
fi

# --- orb state mapping ------------------------------------------------------
# The orb carries the emotion in its hue, so every emotion has to produce its
# own frame. Cropped to the card (page x 24..256, y 108..432) and at one fixed
# frame count, so the rings and the equalizer sit at the same phase in all of
# them: the only difference left is colour. A refactor that collapsed the
# palette onto one hue would make these frames identical and fail here.
for face in 0 1 3 4 5 6; do
    "$bin" --shot "$tmp/o$face.ppm" --tab 4 --face "$face" --frames "$frames" \
        --crop 24,108,232,324 >/dev/null
done
# Face 2 (curious) is not in the set: it shares the idle accent on purpose, so
# six emotions are six frames rather than seven.
hues=$(md5 -q "$tmp"/o0.ppm "$tmp"/o1.ppm "$tmp"/o3.ppm \
                 "$tmp"/o4.ppm "$tmp"/o5.ppm "$tmp"/o6.ppm | sort -u | wc -l | tr -d ' ')
if [ "$hues" -ne 6 ]; then
    echo "check: FAIL - six emotions rendered $hues distinct orb frames, want 6" >&2
    exit 1
fi

# A reply tagged [happy] must paint the orb exactly as --face 1 does, which puts
# the whole emotion path (stream tag -> view -> renderer) in one comparison.
"$bin" --shot "$tmp/o_reply.ppm" --tab 4 --chats 1 --frames "$frames" \
    --crop 24,108,232,324 >/dev/null
if ! cmp -s "$tmp/o1.ppm" "$tmp/o_reply.ppm"; then
    echo "check: FAIL - a [happy] reply did not paint the orb like --face 1" >&2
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


echo "check: ok - deterministic frame, 4 dashboard scenarios, 3 camera-wall states,"
echo "           weather tap, a device action round-trips, a camera view opens and closes,
           AI tab, keyboard sheet,"
echo "           typed message, quick-prompt reply, transcript past the ring,"
echo "           six orb hues, reply tag on the orb"

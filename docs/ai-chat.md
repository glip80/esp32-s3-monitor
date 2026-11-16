# AI chat tab

A third tab on the panel: a chat with a local LLM served by **oMLX**, beside an animated
HUD orb that takes the emotion of the reply. Nothing leaves the LAN.

![AI tab](ai-chat.png)

## What the tab does

- **Transcript** — user bubbles right, assistant bubbles left, the reply streams in as it
  arrives. The transcript keeps the last 8 messages and sends the last 6 to the model as
  history.
- **Quick prompts** — three chips that send a fixed prompt. They are shortcuts, not the
  input method.
- **Keyboard** — tapping `ASK SOMETHING...` opens a sheet with a real `lv_keyboard`
  (lower/upper/digits/symbols). `✓`, `Enter` and `SEND` all send; the keyboard icon, `X`
  and `CANCEL` close. An empty draft sends nothing, and sending again while a
  reply streams stops it (the partial answer is kept).
- **Orb** — three segmented rings plus a sweeping arc, a sphere and an 18-band equalizer.
  The reply's `[emotion]` tag picks the hue (cyan neutral/curious, green happy, blue sad,
  red angry, amber surprised, violet sleepy); `THINKING 7S` counts the wait of a cold model
  load and the label reads `[ THINKING ]` / `[ SPEAKING ]` / `[ OFFLINE ]`.

## The protocol

`POST <url>/v1/chat/completions` with `stream: true`:

```json
{"model": "Qwen3.6-35B-A3B-OptiQ-4bit",
 "messages": [{"role": "system", "content": "You are Pixl... Start every reply with exactly one emotion tag ..."}],
 "max_tokens": 120, "temperature": 0.7, "stream": true,
 "chat_template_kwargs": {"enable_thinking": false}}
```

The reply is OpenAI-shaped SSE; `main/net/ai_sse.c` keeps `choices[0].delta.content`,
drops `delta.reasoning_content`, and strips the leading `[tag]` into an emotion. The tag
is parsed from the **accumulated** text, so a tag split across chunks still resolves, and
the UI holds text back until the tag is settled (otherwise a partial `[sur` would flash on
screen).

`enable_thinking: false` is not optional: without it Qwen3.6 streams reasoning tokens and
`delta.content` stays empty for the whole budget.

### Timeouts

| Value | Why |
|---|---|
| socket 60 s | oMLX sends no headers until the model is resident; a cold load measured 13–18 s |
| turn 90 s | covers the load plus a long reply |
| hint `THINKING 7S` | the tab counts seconds after 2 s, so a cold load reads as progress |

## Configuration

| Setting | Default |
|---|---|
| `MONITOR_AI_URL` | empty — `make provision` sets it from `ESP32_AI_URL`; oMLX listens on **8088**, not its documented 8000 |
| `MONITOR_AI_KEY` | empty — the LAN key from `~/.omlx/lan_api_key.txt`; oMLX rejects requests beyond loopback without it |
| `MONITOR_AI_MODEL` | `Qwen3.6-35B-A3B-OptiQ-4bit` — any id from `GET /v1/models` |
| `MONITOR_AI_PERSONA` | `Pixl, the face on a 7-inch home instrument panel` |
| `MONITOR_AI_MAX_TOKENS` | `120` |
| `MONITOR_AI_TIMEOUT_S` | `60` |

Empty URL or key is a valid configuration: the tab renders and the hint reads
`OFFLINE - NO oMLX`. The key is a bearer credential for the whole server — it belongs in
`sdkconfig` (gitignored), never in `sdkconfig.defaults` or a shared copy.

## Memory

| Item | Where | Size |
|---|---|---|
| request task stack (8 KiB) | PSRAM (`xTaskCreateWithCaps`) | 8 KiB |
| view + 8-message ring | PSRAM | ~3 KiB |
| FFT scratch (512 complex floats) + window | PSRAM, **not instantiated yet** | ~10 KiB when voice lands |
| internal RAM | — | 1–2 KiB transient |

`log_heap("after ai")` prints both pools at boot. The orb is a dozen LVGL objects and no
canvas, so it costs far less than a bitmap face would.

## Develop without flashing

The AI tab is index 4 (dashboard, devices, cameras, Mac, AI), so every shot says
`--tab 4`:

```sh
make sim                                                # window, mouse is a finger
sim/build/sim --shot ai.ppm --tab 4 --frames 400        # the AI tab, headless
sim/build/sim --shot reply.ppm --tab 4 --tap 352,356    # a quick prompt, then the reply
sim/build/sim --shot kb.ppm --tab 4 --tap 460,402       # the keyboard sheet
sim/build/sim --shot sad.ppm --tab 4 --face 3           # force an emotion (0..6)
make sim-check                                          # determinism + 10 assertions
```

`sim/fake_ai.c` replays a scripted reply against the virtual clock, so a frame is
reproducible and the keyboard path can be asserted: the sheet frame and the typed frame
can only differ if a key press reached the textarea, because an empty draft sends nothing.

## Tests

```sh
make -C sim ai-test      # SSE + emotion parser over two streams captured from oMLX
make -C sim audio-test   # 512-point FFT -> 18 log bands, peaks at 3 / 10 / 16
```

Both are pure C and link nothing — no LVGL, no IDF.

## Headless bring-up

`MONITOR_AI_SELFTEST` sends one prompt 6 s after boot, so a board with no finger on the
panel can prove the whole path:

```
W (8023)  ai: selftest: sending one prompt
I (20796) ai: first token 12770 ms
I (20802) ai: reply 66 chars, emotion neutral
```

12.8 s is the cold model load; the 60 s socket timeout exists for exactly that. Leave the
option off in a normal image.

## Limits

- **Plain HTTP with a bearer key** on the LAN. Same trust model as the Home Assistant
  token; do not expose the oMLX port beyond the LAN.
- **Emotion is a tag the model chooses**, not sentiment analysis. A missing or unknown tag
  falls back to `neutral` and the text is kept.
- **Voice is phase 2.** The board has an ES7210 microphone and an ES8389 codec with the
  amp on EXIO3, and oMLX already exposes `/v1/audio/transcriptions` and
  `/v1/audio/speech`; no audio model is installed yet.
- The equalizer is fed by `audio_spectrum_fake()` in v1; phase 2 replaces that one call
  with the real I2S blocks (`audio_spectrum_feed`), and the sphere follows the real RMS.

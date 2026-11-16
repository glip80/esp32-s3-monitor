/*
 * SSE + emotion-tag parser for the oMLX chat stream.
 *
 * Pure C: no IDF, no FreeRTOS, no allocation. It exists so the risky half of the
 * chat feature -- OpenAI-shaped streaming JSON and the in-band [emotion] tag --
 * can be unit-tested on the host against a captured stream, exactly like
 * metrics_view.c is shared with the simulator.
 *
 * The stream looks like:
 *
 *   data: {"choices":[{"delta":{"content":"The ocean"}}]}
 *   data: {"choices":[{"delta":{"content":" covers 70%"}}]}
 *   data: [DONE]
 *
 * A reasoning model may instead send delta.reasoning_content first; that is
 * counted and discarded so chain-of-thought can never reach the panel.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Longest reply we keep. The panel shows ~240 characters; this is slack. */
#define AI_TEXT_MAX 320

/* Longest SSE line we accept (a full chunk JSON is ~300 bytes). */
#define AI_SSE_LINE_MAX 768

typedef enum {
    AI_EMOTION_NONE = -1, /* not resolved yet                  */
    AI_EMOTION_NEUTRAL = 0,
    AI_EMOTION_HAPPY,
    AI_EMOTION_CURIOUS,
    AI_EMOTION_SAD,
    AI_EMOTION_ANGRY,
    AI_EMOTION_SURPRISED,
    AI_EMOTION_SLEEPY,
} ai_emotion_t;

typedef struct {
    char text[AI_TEXT_MAX];
    size_t len;
    ai_emotion_t emotion;  /* NONE until the tag is resolved            */
    bool emotion_done;     /* tag resolved, or the reply has no tag     */
    bool done;             /* [DONE] or finish_reason seen              */
    bool saw_reasoning;    /* model ignored enable_thinking             */
    unsigned chunks;       /* content chunks appended                   */
} ai_sse_t;

/** @brief Clear the accumulator for a new turn. */
void ai_sse_reset(ai_sse_t *s);

/**
 * @brief Feed one complete SSE line (no trailing CR/LF).
 *
 * @return 1 when the line carried content, 0 for framing/keepalive/[DONE],
 *         -1 when the payload is not a chat-completion chunk.
 */
int ai_sse_line(ai_sse_t *s, const char *line, size_t len);

/**
 * @brief Reply text safe to render: empty until the emotion tag is settled.
 *
 * Before the tag is resolved the buffer may hold a partial "[sur", so the UI
 * must not paint it.
 */
const char *ai_sse_visible_text(const ai_sse_t *s);

/**
 * @brief Settle the emotion when the stream ends.
 *
 * A reply that starts with "[" and never closes it (or a tag cut off by the
 * connection) would otherwise leave emotion_done false forever, which hides the
 * whole turn from the UI. Ending the stream means the tag is not coming.
 */
void ai_sse_finish(ai_sse_t *s);

/** @brief Map a tag body ("happy") to an emotion; NONE when unknown. */
ai_emotion_t ai_emotion_from_tag(const char *tag, size_t len);

/** @brief Lower-case name of an emotion, for logs and captions. */
const char *ai_emotion_name(ai_emotion_t e);

#ifdef __cplusplus
}
#endif

/*
 * Chat with the local oMLX server.
 *
 * One task owns the HTTP request; the UI never blocks on the network and the
 * task never touches LVGL. Everything it knows is published into an ai_view_t
 * guarded by a mutex, and the UI copies that on its own timer -- the same
 * contract metrics.c and ha_client.c already use.
 *
 * The task stack, the request body and the view itself live in PSRAM: internal
 * RAM is the scarce pool on this board (~27 KiB free with Wi-Fi and LVGL up).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ai_sse.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AI_MSG_MAX  AI_TEXT_MAX /* one message, same cap as the reply     */
#define AI_RING     8           /* messages kept for the transcript        */
#define AI_QUEUE    2           /* pending prompts                         */

typedef enum {
    AI_STATE_IDLE = 0,
    AI_STATE_WAITING,   /* request sent, no token yet            */
    AI_STATE_STREAMING, /* tokens arriving                       */
    AI_STATE_ERROR,     /* last turn failed, see ai_view_t.error */
    AI_STATE_LISTENING, /* phase 2: microphone open              */
    AI_STATE_SPEAKING   /* phase 2: TTS playing                  */
} ai_state_t;

typedef struct {
    bool from_user;
    char text[AI_MSG_MAX];
} ai_message_t;

typedef struct {
    uint32_t revision;             /* bumps on any change, for the UI   */
    uint32_t transcript_seq;       /* bumps when a message is added: the
                                      ring keeps `count` pinned at AI_RING,
                                      so the UI cannot use it to notice  */
    ai_state_t state;
    ai_emotion_t emotion;          /* last resolved emotion             */
    char streaming[AI_TEXT_MAX];   /* partial reply while streaming     */
    int count;                     /* messages in the ring              */
    ai_message_t messages[AI_RING];
    char error[64];                /* empty unless state == ERROR       */
    bool online;                   /* last request reached the server   */
    bool configured;               /* URL and key were both present     */
    uint32_t started_ms;           /* turn start, for "THINKING 7S"     */
} ai_view_t;

/**
 * @brief Start the request task.
 *
 * An empty URL or key is a valid configuration: the tab renders and says it is
 * offline. That returns ESP_ERR_INVALID_STATE, which is not an error to log as
 * a failure (same contract as ha_start()).
 */
esp_err_t ai_chat_start(void);

/** @brief Queue a prompt. Returns ESP_ERR_INVALID_STATE while a turn runs. */
esp_err_t ai_chat_send(const char *text);

/** @brief Ask the in-flight request to stop; the partial text is kept. */
void ai_chat_cancel(void);

/** @brief Lock the view for reading with ai_chat_view(). */
void ai_chat_lock(void);
void ai_chat_unlock(void);
const ai_view_t *ai_chat_view(void);

#ifdef __cplusplus
}
#endif

#include "ai_sse.h"

#include <ctype.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */
static int tag_matches(const char *tag, size_t len, const char *word)
{
    const size_t wlen = strlen(word);
    if (len != wlen) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        if (tolower((unsigned char)tag[i]) != word[i]) {
            return 0;
        }
    }
    return 1;
}

ai_emotion_t ai_emotion_from_tag(const char *tag, size_t len)
{
    if (tag == NULL) {
        return AI_EMOTION_NONE;
    }
    if (tag_matches(tag, len, "neutral"))   return AI_EMOTION_NEUTRAL;
    if (tag_matches(tag, len, "happy"))     return AI_EMOTION_HAPPY;
    if (tag_matches(tag, len, "curious"))   return AI_EMOTION_CURIOUS;
    if (tag_matches(tag, len, "sad"))       return AI_EMOTION_SAD;
    if (tag_matches(tag, len, "angry"))     return AI_EMOTION_ANGRY;
    if (tag_matches(tag, len, "surprised")) return AI_EMOTION_SURPRISED;
    if (tag_matches(tag, len, "sleepy"))    return AI_EMOTION_SLEEPY;
    return AI_EMOTION_NONE;
}

const char *ai_emotion_name(ai_emotion_t e)
{
    switch (e) {
    case AI_EMOTION_NEUTRAL:   return "neutral";
    case AI_EMOTION_HAPPY:     return "happy";
    case AI_EMOTION_CURIOUS:   return "curious";
    case AI_EMOTION_SAD:       return "sad";
    case AI_EMOTION_ANGRY:     return "angry";
    case AI_EMOTION_SURPRISED: return "surprised";
    case AI_EMOTION_SLEEPY:    return "sleepy";
    default:                   return "none";
    }
}

/* ------------------------------------------------------------------------- */
/* JSON string extraction                                                     */
/* ------------------------------------------------------------------------- */
/*
 * Not a JSON parser: the payload shape is fixed and one level deep, so we find
 * "content":" and copy the string, undoing the escapes an LLM actually emits.
 * \uXXXX becomes '?' above ASCII -- the panel's font has no CJK glyphs anyway.
 */
static size_t copy_json_string(const char *p, const char *end, char *out, size_t room)
{
    size_t n = 0;
    while (p < end && *p != '"') {
        char c = *p++;
        if (c == '\\' && p < end) {
            const char esc = *p++;
            switch (esc) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'u': {
                unsigned code = 0;
                for (int i = 0; i < 4 && p < end; i++) {
                    const char h = *p++;
                    code <<= 4;
                    if (h >= '0' && h <= '9')      code |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') code |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') code |= (unsigned)(h - 'A' + 10);
                }
                c = (code < 0x80) ? (char)code : '?';
                break;
            }
            default: c = esc; break;
            }
        }
        if (n + 1 < room) {
            out[n++] = c;
        }
    }
    out[n] = '\0';
    return n;
}

/* ------------------------------------------------------------------------- */
/* Emotion tag                                                                */
/* ------------------------------------------------------------------------- */
/*
 * Scans the ACCUMULATED text, not each chunk: a tag can be split across chunks
 * ("[sur" + "prised]"), and only the buffer knows the whole story.
 */
static void resolve_emotion(ai_sse_t *s)
{
    if (s->emotion_done) {
        return;
    }

    size_t i = 0;
    while (i < s->len && (s->text[i] == ' ' || s->text[i] == '\n' || s->text[i] == '\t')) {
        i++;
    }
    if (i == s->len) {
        return; /* nothing to judge yet */
    }

    if (s->text[i] != '[') {
        s->emotion = AI_EMOTION_NEUTRAL;
        s->emotion_done = true;
        return;
    }

    size_t close = i + 1;
    while (close < s->len && (close - i) <= 16 && s->text[close] != ']') {
        close++;
    }
    if (close >= s->len) {
        /* Still could be a tag arriving in pieces; give up only once it cannot
           be one any more (the panel never shows a 16-character bracket word). */
        if (s->len - i > 16) {
            s->emotion = AI_EMOTION_NEUTRAL;
            s->emotion_done = true;
        }
        return;
    }

    const ai_emotion_t e = ai_emotion_from_tag(&s->text[i + 1], close - i - 1);
    s->emotion = (e == AI_EMOTION_NONE) ? AI_EMOTION_NEUTRAL : e;
    s->emotion_done = true;

    if (e != AI_EMOTION_NONE) {
        size_t start = close + 1;
        while (start < s->len && s->text[start] == ' ') {
            start++;
        }
        const size_t rest = s->len - start;
        memmove(s->text, s->text + start, rest);
        s->len = rest;
        s->text[s->len] = '\0';
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */
void ai_sse_reset(ai_sse_t *s)
{
    memset(s, 0, sizeof(*s));
    s->emotion = AI_EMOTION_NONE;
}

const char *ai_sse_visible_text(const ai_sse_t *s)
{
    return s->emotion_done ? s->text : "";
}

void ai_sse_finish(ai_sse_t *s)
{
    if (s == NULL || s->emotion_done) {
        return;
    }
    /* The tag is not coming. Settle neutral and keep the text: dropping an
       unclosed bracket run would turn a truncated reply into "empty reply",
       which reads as a network failure rather than a cut-off answer. */
    s->emotion = AI_EMOTION_NEUTRAL;
    s->emotion_done = true;
}

int ai_sse_line(ai_sse_t *s, const char *line, size_t len)
{
    if (s == NULL || line == NULL) {
        return -1;
    }

    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
        len--;
    }
    if (len == 0 || line[0] == ':') {
        return 0; /* keepalive / blank separator */
    }

    /* Accept both "data: {...}" and "data:{...}". */
    if (len < 5 || strncmp(line, "data:", 5) != 0) {
        return 0; /* event:, id:, retry: -- not ours */
    }

    const char *payload = line + 5;
    size_t plen = len - 5;
    while (plen > 0 && *payload == ' ') {
        payload++;
        plen--;
    }
    if (plen == 0) {
        return 0;
    }

    if (plen == 6 && strncmp(payload, "[DONE]", 6) == 0) {
        s->done = true;
        return 0;
    }

    if (plen >= AI_SSE_LINE_MAX) {
        return -1;
    }

    /* strstr() needs a terminator; the line is not one. */
    char buf[AI_SSE_LINE_MAX];
    memcpy(buf, payload, plen);
    buf[plen] = '\0';

    if (strstr(buf, "\"choices\"") == NULL) {
        return -1; /* an OpenAI-compatible chunk always has choices[] */
    }

    if (strstr(buf, "\"reasoning_content\"") != NULL) {
        s->saw_reasoning = true;
        /* Some servers put both fields in the delta at the reasoning->answer
           transition; only skip the line when there is no content to keep. */
        if (strstr(buf, "\"content\":\"") == NULL) {
            return 0;
        }
    }

    const char *finish = strstr(buf, "\"finish_reason\":");
    if (finish != NULL && strncmp(finish + 16, "null", 4) != 0) {
        s->done = true;
    }

    const char *key = strstr(buf, "\"content\":\"");
    if (key == NULL) {
        return 0; /* role-only chunk, or a delta with no text */
    }

    char piece[AI_TEXT_MAX];
    const size_t n = copy_json_string(key + 11, buf + plen, piece, sizeof(piece));
    if (n == 0) {
        return 0;
    }

    const size_t room = (s->len + n < AI_TEXT_MAX) ? n : (AI_TEXT_MAX - 1 - s->len);
    memcpy(s->text + s->len, piece, room);
    s->len += room;
    s->text[s->len] = '\0';
    s->chunks++;

    resolve_emotion(s);
    return 1;
}

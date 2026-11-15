/*
 * Host test for main/net/ai_sse.c -- no LVGL, no ESP-IDF, no network.
 *
 *   ./build/ai_sse_test testdata/ocean.sse
 *
 * The first case replays a stream captured from the real oMLX server, so the
 * parser is proven against the wire format rather than against a guess. The
 * rest pin down the edges: a tag split across chunks, reasoning_content,
 * a reply with no tag, an unknown tag, malformed JSON and [DONE].
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ai_sse.h"

static int s_failures;

static void check(const char *name, int ok, const char *detail)
{
    if (ok) {
        printf("ok   %-18s %s\n", name, detail != NULL ? detail : "");
    } else {
        printf("FAIL %-18s %s\n", name, detail != NULL ? detail : "");
        s_failures++;
    }
}

/* Build a content chunk the way the server does, with JSON escaping. */
static int feed_content(ai_sse_t *s, const char *text)
{
    char esc[512];
    size_t j = 0;
    for (size_t i = 0; text[i] != '\0' && j + 3 < sizeof(esc); i++) {
        if (text[i] == '"' || text[i] == '\\') {
            esc[j++] = '\\';
        }
        esc[j++] = text[i];
    }
    esc[j] = '\0';

    char line[768];
    snprintf(line, sizeof(line),
             "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"%s\"}}]}", esc);
    return ai_sse_line(s, line, strlen(line));
}

static void case_fixture(const char *tag, const char *path, ai_emotion_t want, const char *prefix)
{
    char name[40];
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        check(tag, 0, path);
        return;
    }

    ai_sse_t s;
    ai_sse_reset(&s);

    char line[1024];
    unsigned lines = 0;
    while (fgets(line, sizeof(line), f) != NULL) {
        ai_sse_line(&s, line, strlen(line));
        lines++;
    }
    fclose(f);

    char detail[128];
    snprintf(detail, sizeof(detail), "%u lines, %u chunks, %u chars, emotion=%s",
             lines, s.chunks, (unsigned)s.len, ai_emotion_name(s.emotion));

    snprintf(name, sizeof(name), "%s emotion", tag);
    check(name, s.emotion == want, detail);
    snprintf(name, sizeof(name), "%s text", tag);
    check(name, strncmp(s.text, prefix, strlen(prefix)) == 0, s.text);
    snprintf(name, sizeof(name), "%s done", tag);
    check(name, s.done, "");
    snprintf(name, sizeof(name), "%s no reasoning", tag);
    check(name, !s.saw_reasoning, "");
    snprintf(name, sizeof(name), "%s visible", tag);
    check(name, strcmp(ai_sse_visible_text(&s), s.text) == 0, "");
}

static void case_split_tag(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    feed_content(&s, "[sur");
    check("split: held back", ai_sse_visible_text(&s)[0] == '\0' && !s.emotion_done, "");

    feed_content(&s, "prised] hi");
    check("split: emotion", s.emotion == AI_EMOTION_SURPRISED, ai_emotion_name(s.emotion));
    check("split: text", strcmp(s.text, "hi") == 0, s.text);
}

static void case_reasoning(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    const char *line = "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"let me think\"}}]}";
    const int rc = ai_sse_line(&s, line, strlen(line));
    check("reasoning: ignored", rc == 0 && s.saw_reasoning && s.len == 0, "");
}

static void case_no_tag(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    feed_content(&s, "Hello there.");
    check("no tag: neutral", s.emotion == AI_EMOTION_NEUTRAL, ai_emotion_name(s.emotion));
    check("no tag: text kept", strcmp(s.text, "Hello there.") == 0, s.text);
}

static void case_unknown_tag(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    feed_content(&s, "[1] hi");
    check("unknown tag: neutral", s.emotion == AI_EMOTION_NEUTRAL, ai_emotion_name(s.emotion));
    check("unknown tag: kept", strcmp(s.text, "[1] hi") == 0, s.text);
}

static void case_malformed(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    const char *line = "data: {oops";
    check("malformed: -1", ai_sse_line(&s, line, strlen(line)) == -1, "");
    check("malformed: empty", s.len == 0, "");
}

static void case_done_and_framing(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    const char *done = "data: [DONE]";
    check("done: flag", ai_sse_line(&s, done, strlen(done)) == 0 && s.done, "");

    check("framing: blank", ai_sse_line(&s, "", 0) == 0, "");
    check("framing: comment", ai_sse_line(&s, ": keepalive", 11) == 0, "");
    check("framing: event", ai_sse_line(&s, "event: message", 14) == 0, "");
}

static void case_empty_chunk(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    check("empty chunk", feed_content(&s, "") == 0 && s.len == 0, "");
}

static void case_cap(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    for (int i = 0; i < 20; i++) {
        feed_content(&s, "0123456789");
    }
    for (int i = 0; i < 20; i++) {
        feed_content(&s, "abcdefghij");
    }
    check("cap: length", s.len == AI_TEXT_MAX - 1, "");
    check("cap: terminated", s.text[s.len] == '\0', "");
}

static void case_long_line(void)
{
    static char line[1200];
    memset(line, 'x', sizeof(line));
    memcpy(line, "data: ", 6);

    ai_sse_t s;
    ai_sse_reset(&s);
    check("long line: -1", ai_sse_line(&s, line, sizeof(line)) == -1, "");
}

static void case_escapes(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    const char *line = "data: {\"choices\":[{\"delta\":{\"content\":\"a\\\"b\\nc\"}}]}";
    ai_sse_line(&s, line, strlen(line));
    check("escapes: quote", strstr(s.text, "a\"b") != NULL, s.text);
    check("escapes: newline", strchr(s.text, '\n') != NULL, "");
}

static void case_tag_whitespace(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    feed_content(&s, "   [happy] hi");
    check("tag after spaces", s.emotion == AI_EMOTION_HAPPY, ai_emotion_name(s.emotion));
    check("tag after spaces: text", strcmp(s.text, "hi") == 0, s.text);
}

static void case_long_bracket(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    feed_content(&s, "[abcdefghijklmnopqrst] hi");
    check("long bracket: neutral", s.emotion == AI_EMOTION_NEUTRAL, ai_emotion_name(s.emotion));
    check("long bracket: kept", strncmp(s.text, "[abcdefghij", 11) == 0, s.text);
}

static void case_unsettled_tag(void)
{
    ai_sse_t s;
    ai_sse_reset(&s);

    feed_content(&s, "[happy");
    check("unsettled: held back", ai_sse_visible_text(&s)[0] == '\0', "");

    ai_sse_finish(&s);
    check("unsettled: settles", s.emotion_done && s.emotion == AI_EMOTION_NEUTRAL,
          ai_emotion_name(s.emotion));
    check("unsettled: text kept", strcmp(ai_sse_visible_text(&s), "[happy") == 0, s.text);
}

int main(int argc, char **argv)
{
    /* Two streams captured from the real server: one chose [neutral] and one
       chose [happy], and both split the tag across chunks. */
    const char *ocean = (argc > 1) ? argv[1] : "testdata/ocean.sse";
    const char *puppy = (argc > 2) ? argv[2] : "testdata/puppy.sse";

    case_fixture("ocean", ocean, AI_EMOTION_NEUTRAL, "The ocean");
    case_fixture("puppy", puppy, AI_EMOTION_HAPPY, "That is wonderful");
    case_split_tag();
    case_reasoning();
    case_no_tag();
    case_unknown_tag();
    case_malformed();
    case_done_and_framing();
    case_empty_chunk();
    case_cap();
    case_long_line();
    case_escapes();
    case_tag_whitespace();
    case_long_bracket();
    case_unsettled_tag();

    if (s_failures != 0) {
        printf("ai-test: FAILED (%d)\n", s_failures);
        return 1;
    }
    printf("ai-test: ok\n");
    return 0;
}

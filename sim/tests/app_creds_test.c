/*
 * Host test for the pure credential policy in main/net/app_creds_common.h.
 *
 * No NVS, no ESP-IDF, no board: the name mapping and the value rule are what a
 * serial command or a host helper will rely on, so they are proven here rather
 * than after a provisioned board reboots. NVS storage itself is exercised on the
 * device; this test pins everything that can be checked without a flash.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "app_creds_common.h"

static int s_failures;
static int s_cases;

static void report(const char *case_name, bool match)
{
    s_cases++;
    printf("%s %s\n", match ? "ok  " : "FAIL", case_name);
    if (!match) {
        s_failures++;
    }
}

static void check_name(const char *name, app_cred_id_t want)
{
    app_cred_id_t got = APP_CRED_COUNT;
    const bool ok = app_creds_from_name(name, &got);
    const bool match = ok && got == want &&
                       app_creds_name(want) != NULL &&
                       strcmp(app_creds_name(want), name) == 0;

    char label[96];
    snprintf(label, sizeof(label), "\"%s\" -> id %d -> \"%s\"", name, (int)want,
             app_creds_name(want) != NULL ? app_creds_name(want) : "(null)");
    report(label, match);
}

static void check_bad_name(const char *name)
{
    app_cred_id_t got = APP_CRED_COUNT;
    const bool ok = app_creds_from_name(name, &got);

    char label[80];
    snprintf(label, sizeof(label), "unknown name \"%s\" rejected -> id %d", name, (int)got);
    report(label, !ok && got == APP_CRED_COUNT);
}

static void check_null_name(void)
{
    app_cred_id_t got = APP_CRED_COUNT;
    const bool ok = app_creds_from_name(NULL, &got);

    /* No %s on name: it is NULL on purpose and passing it to %s is undefined. */
    char label[80];
    snprintf(label, sizeof(label), "NULL name rejected -> id %d", (int)got);
    report(label, !ok && got == APP_CRED_COUNT);
}

static void check_value(const char *label, const char *value, bool want)
{
    const bool got = app_creds_value_valid(value);

    char line[80];
    snprintf(line, sizeof(line), "%s: valid=%d", label, got);
    report(line, got == want);
}

int main(void)
{
    check_name("ha-token", APP_CRED_HA_TOKEN);
    check_name("cam-user", APP_CRED_CAM_USER);
    check_name("cam-pass", APP_CRED_CAM_PASS);
    check_name("ai-key", APP_CRED_AI_KEY);
    check_name("panel-token", APP_CRED_PANEL_TOKEN);
    check_bad_name("not-a-credential");
    /* The console spellings above are the only public names: the underscored
       NVS keys are an implementation detail and must not be accepted. */
    check_bad_name("panel_token");
    check_bad_name("cam_pass");
    check_null_name();

    char valid_255[APP_CRED_MAX_LEN + 2];
    memset(valid_255, 'x', APP_CRED_MAX_LEN);
    valid_255[APP_CRED_MAX_LEN] = '\0';

    char too_long[APP_CRED_MAX_LEN + 2];
    memset(too_long, 'x', APP_CRED_MAX_LEN + 1);
    too_long[APP_CRED_MAX_LEN + 1] = '\0';

    check_value("one character", "x", true);
    check_value("255 characters", valid_255, true);
    check_value("empty value", "", false);
    check_value("256 characters", too_long, false);
    check_value("value containing LF", "abc\ndef", false);
    check_value("value containing CR", "abc\rdef", false);
    check_value("NULL value", NULL, false);

    if (s_failures != 0) {
        printf("%d app_creds case(s) failed\n", s_failures);
        return 1;
    }
    printf("app_creds: all %d cases pass\n", s_cases);
    return 0;
}

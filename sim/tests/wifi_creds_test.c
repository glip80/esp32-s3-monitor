/*
 * Host test for the credential rule in main/net/wifi_creds.h -- no NVS, no
 * ESP-IDF, no board. The resolver is pure, so the decision that matters for a
 * cleared board (an empty stored SSID is offline, even when sdkconfig still
 * carries a seed) is proven here rather than discovered after a power cycle.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "wifi_creds.h"

static int s_failures;
static int s_cases;

static void check(const char *name, bool have_ssid, const char *stored_ssid,
                  bool have_pass, const char *stored_pass,
                  const char *seed_ssid, const char *seed_pass,
                  bool want_ok, const char *want_ssid, const char *want_pass)
{
    char ssid[WIFI_CREDS_SSID_BUF];
    char pass[WIFI_CREDS_PASS_BUF];

    const bool ok = wifi_creds_resolve(have_ssid, stored_ssid, have_pass, stored_pass,
                                       seed_ssid, seed_pass, ssid, pass);
    const bool match = (ok == want_ok) && strcmp(ssid, want_ssid) == 0 &&
                       strcmp(pass, want_pass) == 0;

    s_cases++;
    printf("%s %-40s ok=%d ssid=\"%s\" pass=<%u chars>\n", match ? "ok  " : "FAIL",
           name, ok, ssid, (unsigned)strlen(pass));
    if (!match) {
        printf("     want ok=%d ssid=\"%s\" pass=<%u chars>\n",
               want_ok, want_ssid, (unsigned)strlen(want_pass));
        s_failures++;
    }
}

int main(void)
{
    /* A board that has never been provisioned uses the build-time seed. */
    check("fresh board uses the seed", false, NULL, false, NULL,
          "Home Net", "seedpass", true, "Home Net", "seedpass");

    /* ...and runs offline when the seed is empty too. */
    check("no record, no seed is offline", false, NULL, false, NULL,
          "", "", false, "", "");

    /* A stored record beats the seed. */
    check("stored record beats the seed", true, "Cafe Net", true, "hunter2",
          "Home Net", "seedpass", true, "Cafe Net", "hunter2");

    /* The review's case: `wifi clear` writes empty strings, so the record
       exists but names no network. The seed must NOT come back. */
    check("wifi clear tombstone stays offline", true, "", true, "",
          "Home Net", "seedpass", false, "", "");

    /* Same tombstone, sdkconfig seed present for both keys. */
    check("tombstone ignores the seed passphrase", true, "", true, "",
          "", "seedpass", false, "", "");

    /* A stored SSID with no pass key is an open network, not a mixed pair:
       the seed passphrase must not be paired with an NVS SSID. */
    check("stored ssid, missing pass is open", true, "OpenNet", false, NULL,
          "Home Net", "seedpass", true, "OpenNet", "");

    /* A stray pass without an SSID is not a record: the seed wins for both. */
    check("stray pass without ssid is ignored", false, NULL, true, "stray",
          "Home Net", "seedpass", true, "Home Net", "seedpass");

    /* Seed SSID without a seed passphrase is an open network. */
    check("seed ssid without passphrase", false, NULL, false, NULL,
          "Home Net", "", true, "Home Net", "");

    /* Seed passphrase without an SSID still means offline. */
    check("seed pass without ssid is offline", false, NULL, false, NULL,
          "", "seedpass", false, "", "");

    if (s_failures != 0) {
        printf("%d wifi_creds case(s) failed\n", s_failures);
        return 1;
    }
    printf("wifi_creds: all %d cases pass\n", s_cases);
    return 0;
}

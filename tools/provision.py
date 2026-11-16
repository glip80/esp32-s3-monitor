#!/usr/bin/env python3
"""provision -- render the board's private credentials into sdkconfig.

`sdkconfig` is gitignored and is where this firmware reads Home Assistant, camera
dashboard and oMLX credentials from (see `main/Kconfig.projbuild`). Wi-Fi is the
exception: `MONITOR_WIFI_SSID` / `MONITOR_WIFI_PASSWORD` are only the seed for the
first boot, because the runtime credential lives in NVS and is set from the serial
console (`wifi <ssid> [pass]`). NVS wins once written; this file is the fallback
for a board whose NVS holds none, so `make provision` is still the one-shot way to
get a freshly flashed board onto the network without typing the passphrase twice.

Retyping the other values into menuconfig for every reflash is the error-prone
part, so this maps environment variables -- normally sourced from
`~/.config/esp32-s3-monitor/secrets.env` by `~/.zshrc` -- onto the matching
`CONFIG_MONITOR_*` symbols:

  make provision                  write what is set, skip what is not
  make provision ARGS=--check     report only, change nothing

Sources, in order: the process environment, the secrets file, and for the oMLX
key the 0600 file oMLX already writes (`~/.omlx/lan_api_key.txt`).  Whitespace
is trimmed and one pair of surrounding quotes removed; nothing is interpreted.

Values are never printed, only the symbol and its character count, so the output
is safe to paste into an issue or a commit message.

Kconfig keeps a value already present in `sdkconfig` over any defaults file, so
this rewrites `sdkconfig` in place.  `sdkconfig.defaults` is never touched: it is
committed, and credentials must not be.
"""

import argparse
import os
import pathlib
import re
import sys

REPO = pathlib.Path(__file__).resolve().parent.parent
SDKCONFIG = REPO / "sdkconfig"
DEFAULT_ENV_FILE = pathlib.Path.home() / ".config" / "esp32-s3-monitor" / "secrets.env"
OMLX_KEY = pathlib.Path.home() / ".omlx" / "lan_api_key.txt"

# (env name, Kconfig symbol, label, fallback file)
MAPPING = (
    ("ESP32_WIFI_SSID", "CONFIG_MONITOR_WIFI_SSID", "Wi-Fi SSID", None),
    ("ESP32_WIFI_PASSWORD", "CONFIG_MONITOR_WIFI_PASSWORD", "Wi-Fi password", None),
    ("ESP32_HA_URL", "CONFIG_MONITOR_HA_URL", "Home Assistant URL", None),
    ("HASS_TOKEN", "CONFIG_MONITOR_HA_TOKEN", "Home Assistant token", None),
    ("ESP32_CAM_URL", "CONFIG_MONITOR_CAM_URL", "camera dashboard URL", None),
    ("ESP32_CAM_USER", "CONFIG_MONITOR_CAM_USER", "camera dashboard user", None),
    ("ESP32_CAM_PASSWORD", "CONFIG_MONITOR_CAM_PASSWORD", "camera dashboard password", None),
    ("ESP32_AI_URL", "CONFIG_MONITOR_AI_URL", "oMLX URL", None),
    ("ESP32_AI_KEY", "CONFIG_MONITOR_AI_KEY", "oMLX key", OMLX_KEY),
    ("ESP32_TZ", "CONFIG_MONITOR_TZ", "POSIX timezone", None),
)

LINE = re.compile(r"^(CONFIG_%s)=(.*)$")


def parse_env_file(path):
    """Read KEY=VALUE lines, ignoring blanks and comments. Not a shell parser."""
    values = {}
    try:
        text = path.read_text(encoding="utf-8")
    except OSError:
        return values
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, _, value = line.partition("=")
        key = key.strip()
        if key.startswith("export "):
            key = key[len("export "):].strip()
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
            value = value[1:-1]
        values[key] = value
    return values


def resolve(env_name, fallback, environ, file_env):
    """First non-empty of: environment, secrets file, fallback file."""
    value = environ.get(env_name, "").strip()
    if value:
        return "environment", value
    value = (file_env.get(env_name) or "").strip()
    if value:
        return str(DEFAULT_ENV_FILE).replace(str(pathlib.Path.home()), "~"), value
    if fallback is not None:
        try:
            value = fallback.read_text(encoding="utf-8").strip()
        except OSError:
            value = ""
        if value:
            return str(fallback).replace(str(pathlib.Path.home()), "~"), value
    return None, ""


def kconfig_string(value):
    """Escape for a quoted Kconfig string (backslash before quote)."""
    return value.replace("\\", "\\\\").replace('"', '\\"')


def set_symbol(text, symbol, value):
    """Replace CONFIG_symbol=... in place, appending it when absent."""
    replacement = '%s="%s"' % (symbol, kconfig_string(value))
    pattern = re.compile(r"^%s=.*$" % re.escape(symbol), re.MULTILINE)
    if pattern.search(text):
        return pattern.sub(lambda _m: replacement, text, count=1)
    return text.rstrip("\n") + "\n" + replacement + "\n"


def current_value(text, symbol):
    match = re.search(r'^%s="(.*)"$' % re.escape(symbol), text, re.MULTILINE)
    return match.group(1) if match else None


def main():
    parser = argparse.ArgumentParser(
        description="Write Home Assistant, camera dashboard and oMLX credentials, "
                    "and the first-boot Wi-Fi seed, into sdkconfig.",
    )
    parser.add_argument("--check", action="store_true",
                        help="report what would change and write nothing")
    parser.add_argument("--env-file", default=str(DEFAULT_ENV_FILE),
                        help="secrets file to read (default: %(default)s)")
    parser.add_argument("--no-env-file", action="store_true",
                        help="ignore the secrets file, use only the environment")
    args = parser.parse_args()

    try:
        text = SDKCONFIG.read_text(encoding="utf-8")
    except OSError as err:
        print("cannot read %s: %s" % (SDKCONFIG, err.strerror))
        print("configure the project first: make build")
        return 2

    file_env = {} if args.no_env_file else parse_env_file(pathlib.Path(args.env_file))

    original = text
    written = skipped = 0
    rows = []
    for env_name, symbol, label, fallback in MAPPING:
        source, value = resolve(env_name, fallback, os.environ, file_env)
        if not value:
            skipped += 1
            have = current_value(text, symbol)
            rows.append((symbol, label, "empty" if have == "" else "unset",
                         "not in %s" % env_name))
            continue
        if "\n" in value or "\r" in value:
            print("%s: value for %s contains a newline, refusing" % (env_name, label))
            return 2
        if args.check:
            have = current_value(text, symbol)
            same = have == value
            if not same:
                written += 1
            rows.append((symbol, label, "set" if same else "differs",
                         "%d chars, %s" % (len(value), source)))
        else:
            have = current_value(text, symbol)
            if have != value:
                written += 1
            text = set_symbol(text, symbol, value)
            rows.append((symbol, label, "set", "%d chars, %s" % (len(value), source)))

    width = max(len(row[0]) for row in rows)
    print("sdkconfig: %s" % SDKCONFIG)
    for symbol, label, state, detail in rows:
        print("  %-*s  %-8s %s" % (width, symbol, state, detail))

    if args.check:
        print("check only: %d would be written, %d left alone" % (written, skipped))
        return 0

    if text != original:
        SDKCONFIG.write_text(text, encoding="utf-8")
        print("wrote %d symbol(s) into sdkconfig; %d left alone" % (written, skipped))
    else:
        print("sdkconfig unchanged (0 of %d symbol(s) needed writing)" % len(MAPPING))

    if not current_value(text, "CONFIG_MONITOR_WIFI_SSID"):
        print("note: no SSID seed, so the board boots offline until "
              "`wifi <ssid> [pass]` on the serial console")
    return 0


if __name__ == "__main__":
    sys.exit(main())

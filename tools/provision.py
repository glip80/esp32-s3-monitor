#!/usr/bin/env python3
"""provision -- render settings into sdkconfig and credentials into private files.

`sdkconfig` is gitignored but holds only non-secret build settings: the Wi-Fi SSID
seed, the Home Assistant / camera / oMLX URLs and the timezone. No credential is
compiled into the image. The firmware reads each one from NVS when it builds a
request (see `main/net/app_creds.h`); the values are set with `secret <name>
<value>` on the serial console or by `tools/push_creds.py`. The Wi-Fi passphrase
is likewise a console value (`wifi <ssid> [pass]`), never a build setting.

Retyping the non-secret values into menuconfig for every reflash is the
error-prone part, so this maps environment variables -- normally sourced from
`~/.config/esp32-s3-monitor/secrets.env` by `~/.zshrc` -- onto the matching
`CONFIG_MONITOR_*` symbols. The five application credentials go instead to
`--board-creds-file`, a mode-600 file of `name=value` lines using the firmware's
hyphenated console names (ha-token, cam-user, cam-pass, ai-key, panel-token).
`panel-token` is the one the hub's `backend/.env` uses.

The same run also renders the hub's `backend/.env`, which the compose stack
reads.  It is rewritten on every run, reusing any token it generated before.
It reuses `HASS_TOKEN`, the camera and oMLX settings; `BACKEND_TOKEN` and
`PANEL_TOKEN` are generated when no source supplies one.  `make
backend-provision` writes only that file and does not need a configured
firmware build.

Sources, in order: the process environment, the secrets file, the 0600 oMLX key
file (`~/.omlx/lan_api_key.txt`) for `AI_KEY`, an existing `backend/.env`, and
finally the documented defaults.  Whitespace is trimmed and one pair of
surrounding quotes removed; nothing is interpreted.

Values are never printed, only the key, its state and its character count, so
the output is safe to paste into an issue or a commit message. `backend/.env`
and the board-creds file are written atomically with mode 600.

Kconfig keeps a value already present in `sdkconfig` over any defaults file, so
this rewrites `sdkconfig` in place.  `sdkconfig.defaults` is never touched: it is
committed, and credentials must not be.
"""

import argparse
import os
import pathlib
import re
import secrets
import stat
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parent.parent
SDKCONFIG = REPO / "sdkconfig"
BACKEND_ENV = REPO / "backend" / ".env"
DEFAULT_ENV_FILE = pathlib.Path.home() / ".config" / "esp32-s3-monitor" / "secrets.env"
BOARD_CREDS_FILE = (
    pathlib.Path.home() / ".config" / "esp32-s3-monitor" / "board-creds.env"
)
OMLX_KEY = pathlib.Path.home() / ".omlx" / "lan_api_key.txt"

DEFAULT_AI_MODEL = "Qwen3.6-35B-A3B-OptiQ-4bit"
DEFAULT_AI_PERSONA = "Pixl, the face on a 7-inch home instrument panel"

# (env name, Kconfig symbol, label, fallback file). Credentials are deliberately
# absent: the firmware reads them from NVS at request time, never from flash.
MAPPING = (
    ("ESP32_WIFI_SSID", "CONFIG_MONITOR_WIFI_SSID", "Wi-Fi SSID", None),
    ("ESP32_HA_URL", "CONFIG_MONITOR_HA_URL", "Home Assistant URL", None),
    ("ESP32_CAM_URL", "CONFIG_MONITOR_CAM_URL", "camera dashboard URL", None),
    ("ESP32_AI_URL", "CONFIG_MONITOR_AI_URL", "oMLX URL", None),
    ("ESP32_TZ", "CONFIG_MONITOR_TZ", "POSIX timezone", None),
)

# Board credential name -> backend/.env key supplying its value. The names are
# app_creds_name()'s hyphenated console names, which push_creds.py sends as-is;
# the underscored NVS keys stay private to the firmware.
BOARD_CREDS = (
    ("ha-token", "HASS_TOKEN"),
    ("cam-user", "CAM_USER"),
    ("cam-pass", "CAM_PASSWORD"),
    ("ai-key", "AI_KEY"),
    ("panel-token", "PANEL_TOKEN"),
)

LINE = re.compile(r"^(CONFIG_%s)=(.*)$")

# backend/.env keys: (output key, label, source names, default, generator,
# fallback).  The only fallback is the "omlx" key-file sentinel.
# The output key is also the last source name, so a backend setting already in
# the environment behaves exactly as pydantic-settings would read it.
BACKEND_MAPPING = (
    ("BACKEND_TOKEN", "hub bearer token", ("BACKEND_TOKEN",), None, "token", None),
    ("HA_URL", "Home Assistant URL",
     ("ESP32_HA_URL", "HA_URL"), "http://host.docker.internal:8123", None, None),
    ("HASS_TOKEN", "Home Assistant token", ("HASS_TOKEN",), "", None, None),
    ("CAM_URL", "camera dashboard URL", ("ESP32_CAM_URL", "CAM_URL"), "", None, None),
    ("CAM_USER", "camera dashboard user",
     ("ESP32_CAM_USER", "CAM_USER"), "", None, None),
    ("CAM_PASSWORD", "camera dashboard password",
     ("ESP32_CAM_PASSWORD", "CAM_PASSWORD"), "", None, None),
    ("MACMON_URL", "Mac metrics endpoint",
     ("MACMON_URL",), "http://host.docker.internal:9100/metrics.json", None, None),
    ("AI_URL", "oMLX URL", ("ESP32_AI_URL", "AI_URL"), "", None, None),
    ("AI_KEY", "oMLX key", ("ESP32_AI_KEY", "AI_KEY"), "", None, "omlx"),
    ("AI_MODEL", "oMLX model", ("ESP32_AI_MODEL", "AI_MODEL"),
     DEFAULT_AI_MODEL, None, None),
    ("AI_DB_PATH", "chat store path", (), "/data/ai.sqlite3", None, None),
    ("AI_PERSONA", "oMLX persona", (), DEFAULT_AI_PERSONA, None, None),
    ("AI_MAX_TOKENS", "reply budget", (), "120", None, None),
    ("AI_TEMPERATURE", "sampling temperature", (), "0.7", None, None),
    ("PANEL_BASE_URL", "board URL",
     ("PANEL_BASE_URL",), "https://192.168.1.20", None, None),
    ("PANEL_TOKEN", "board token", ("PANEL_TOKEN",), None, "token", None),
    ("CA_CERTFILE", "CA bundle in the container",
     ("CA_CERTFILE",), "/certs/ca.crt", None, None),
    ("HUB_HOST", "hub hostname", ("HUB_HOST",), "hub.local", None, None),
    ("HUB_IP", "hub address", ("HUB_IP",), "192.168.1.10", None, None),
    ("BOARD_HOST", "board hostname", ("BOARD_HOST",), "esp32-panel.local", None, None),
    ("BOARD_IP", "board address", ("BOARD_IP",), "192.168.1.20", None, None),
    ("WEATHER_ENABLED", "weather poll", ("WEATHER_ENABLED",), "true", None, None),
    ("WEATHER_LAT", "weather latitude", ("WEATHER_LAT",), "0.0000", None, None),
    ("WEATHER_LON", "weather longitude", ("WEATHER_LON",), "0.0000", None, None),
    ("WEATHER_LABEL", "weather label", ("WEATHER_LABEL",), "HOME", None, None),
    ("WEATHER_TZ", "weather time zone", ("WEATHER_TZ",), "UTC0", None, None),
    ("MONITOR_TZ", "clock time zone", ("MONITOR_TZ",), "UTC0", None, None),
)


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


def resolve(env_name, fallback, environ, file_env, env_file_label):
    """First non-empty of: environment, secrets file, fallback file."""
    value = environ.get(env_name, "").strip()
    if value:
        return "environment", value
    value = (file_env.get(env_name) or "").strip()
    if value:
        return env_file_label, value
    if fallback is not None:
        try:
            value = fallback.read_text(encoding="utf-8").strip()
        except OSError:
            value = ""
        if value:
            return str(fallback).replace(str(pathlib.Path.home()), "~"), value
    return None, ""


def resolve_backend(
    key, names, fallback, environ, file_env, existing, env_file_label, omlx_key
):
    """First non-empty of: environment, secrets file, key file, backend/.env.

    Every alias is checked in the environment before any alias is read from the
    secrets file, so a shell value always wins over the file regardless of the
    alias spelling.
    """
    for name in names:
        value = environ.get(name, "").strip()
        if value:
            return "environment", value
    for name in names:
        value = (file_env.get(name) or "").strip()
        if value:
            return env_file_label, value
    if fallback == "omlx":
        try:
            value = omlx_key.read_text(encoding="utf-8").strip()
        except OSError:
            value = ""
        if value:
            return str(omlx_key).replace(str(pathlib.Path.home()), "~"), value
    value = (existing.get(key) or "").strip()
    if value:
        return "backend/.env", value
    return None, ""


def backend_rows(environ, file_env, existing, env_file_label, omlx_key=None):
    """Build the backend/.env rows, generating the two tokens when absent."""
    if omlx_key is None:
        omlx_key = OMLX_KEY
    rows = []
    for key, label, names, default, generator, fallback in BACKEND_MAPPING:
        source, value = resolve_backend(
            key, names, fallback, environ, file_env, existing, env_file_label,
            omlx_key,
        )
        if not value:
            if generator == "token":
                value = secrets.token_urlsafe(32)
                source = "generated"
            else:
                value = default or ""
                source = "default" if value else "unset"
        rows.append((key, label, value, source))
    return rows


class DotenvValueError(ValueError):
    """A value cannot be represented safely in a dotenv file."""


def dotenv_value(value):
    r"""Render one dotenv value, choosing a quote style that parses back.

    A lone single quote uses double quotes.  Without a single quote, ``#``,
    ``"``, ``$`` or ``\`` use single quotes, which are literal in both compose
    and python-dotenv.  A single quote combined with ``"``, ``\`` or ``$``, or
    any value ending in ``\``, has no unambiguous spelling in both parsers, so
    it is refused.  The error names the character, never the value.
    """
    if not value:
        return ""
    if "\n" in value or "\r" in value:
        raise DotenvValueError("contains a newline")
    if value.endswith("\\"):
        raise DotenvValueError("ends with a backslash")
    if "'" in value:
        if '"' in value:
            raise DotenvValueError(
                "contains both a single and a double quote"
            )
        if "\\" in value:
            raise DotenvValueError("contains a single quote and a backslash")
        if "$" in value:
            raise DotenvValueError("contains a single quote and a dollar sign")
        return '"%s"' % value
    if any(character in value for character in '#"$\\'):
        # Single quotes keep compose from interpolating $ and stop a # starting
        # a comment; they also make a backslash literal.  Spaces need no
        # quoting in either dotenv dialect.
        return "'%s'" % value
    return value


def render_backend_env(rows):
    lines = [
        "# Generated by tools/provision.py; mode 600. Do not commit.",
        "# Rewritten on every run; edits are overwritten.",
        "# Sources: the environment, ~/.config/esp32-s3-monitor/secrets.env,",
        "# ~/.omlx/lan_api_key.txt and the previous backend/.env.",
        "",
    ]
    lines.extend("%s=%s" % (key, dotenv_value(value)) for key, _l, value, _s in rows)
    return "\n".join(lines) + "\n"


def render_board_creds(rows):
    """Render NVS credentials as name=value lines for tools/push_creds.py.

    Values come from the already resolved backend rows, so the same aliases and
    the oMLX key file apply, and PANEL_TOKEN is generated once with the hub's.
    A credential with no value is omitted: push_creds refuses an empty value and
    would reject the whole payload. Names are the firmware's hyphenated console
    names, never the underscored NVS keys.
    """
    values = {key: value for key, _label, value, _source in rows}
    lines = [
        "# Generated by tools/provision.py; mode 600. Do not commit.",
        "# Consumed by tools/push_creds.py over the silent serial console.",
        "# The firmware reads these from NVS at request time, never from flash.",
        "",
    ]
    lines.extend(
        "%s=%s" % (name, values[key])
        for name, key in BOARD_CREDS
        if values.get(key)
    )
    return "\n".join(lines) + "\n"


def write_private(path, text):
    """Atomically write a mode-600 file, creating its parent directory."""
    path.parent.mkdir(parents=True, exist_ok=True)
    handle, temporary = tempfile.mkstemp(prefix=".env.", dir=str(path.parent))
    try:
        os.fchmod(handle, 0o600)
        with os.fdopen(handle, "w", encoding="utf-8") as stream:
            handle = -1  # fdopen owns the descriptor now
            stream.write(text)
        os.replace(temporary, path)
        os.chmod(path, stat.S_IRUSR | stat.S_IWUSR)
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise
    finally:
        if handle >= 0:
            os.close(handle)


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
        description="Write non-secret settings into sdkconfig (including the "
                    "first-boot Wi-Fi SSID), credentials into a private "
                    "board-creds file, and backend/.env.",
    )
    parser.add_argument("--check", action="store_true",
                        help="report what would change and write nothing")
    parser.add_argument("--env-file", default=str(DEFAULT_ENV_FILE),
                        help="secrets file to read (default: %(default)s)")
    parser.add_argument("--no-env-file", action="store_true",
                        help="ignore the secrets file, use only the environment")
    parser.add_argument("--backend-only", action="store_true",
                        help="write backend/.env only; sdkconfig is not needed")
    parser.add_argument("--backend-env", default=str(BACKEND_ENV),
                        help="backend dotenv path (default: %(default)s)")
    parser.add_argument("--board-creds-file", default=str(BOARD_CREDS_FILE),
                        help="mode-600 name=value file for tools/push_creds.py "
                             "(default: %(default)s)")
    args = parser.parse_args()

    env_file = pathlib.Path(args.env_file)
    file_env = {} if args.no_env_file else parse_env_file(env_file)
    env_file_label = str(env_file).replace(str(pathlib.Path.home()), "~")
    backend_path = pathlib.Path(args.backend_env)
    existing = parse_env_file(backend_path)
    backend = backend_rows(os.environ, file_env, existing, env_file_label)

    for key, label, value, _source in backend:
        if "\n" in value or "\r" in value:
            print("%s: value for %s contains a newline, refusing" % (key, label))
            return 2
        try:
            dotenv_value(value)
        except DotenvValueError as exc:
            print("%s: value for %s cannot be written: %s" % (key, label, exc))
            return 2

    def unchanged(key, value):
        return (existing.get(key) or "").strip() == value

    changed = sum(1 for key, _l, value, _s in backend if not unchanged(key, value))
    width = max(len(row[0]) for row in backend)
    print("backend/.env: %s%s" % (backend_path, " (check only)" if args.check else ""))
    for key, _label, value, source in backend:
        if unchanged(key, value):
            state = "same"
        else:
            state = "would set" if args.check else "set"
        detail = "%d chars, %s" % (len(value), source) if value else source
        print("  %-*s  %-9s %s" % (width, key, state, detail))

    if args.check:
        print("backend check only: %d key(s) would change, %d unchanged"
              % (changed, len(backend) - changed))
    else:
        write_private(backend_path, render_backend_env(backend))
        print("wrote %d key(s) into backend/.env, mode 600; %d unchanged"
              % (changed, len(backend) - changed))

    if args.backend_only:
        # Token rotation reuses the resolved backend rows, including the current
        # PANEL_TOKEN, so refresh the push payload too; only sdkconfig is skipped.
        write_private(pathlib.Path(args.board_creds_file), render_board_creds(backend))
        backend_values = {key: value for key, _label, value, _source in backend}
        creds_written = sum(1 for _name, key in BOARD_CREDS if backend_values.get(key))
        print("board credentials payload refreshed: %s (mode 600; %d credential(s), "
              "values not printed); sdkconfig not written"
              % (args.board_creds_file, creds_written))
        return 0

    try:
        text = SDKCONFIG.read_text(encoding="utf-8")
    except OSError as err:
        print("cannot read %s: %s" % (SDKCONFIG, err.strerror))
        print("configure the project first: make build")
        return 2

    original = text
    written = skipped = 0
    rows = []
    for env_name, symbol, label, fallback in MAPPING:
        source, value = resolve(
            env_name, fallback, os.environ, file_env, env_file_label
        )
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
        print("check only: %d would be written, %d left alone; no files written"
              % (written, skipped))
        return 0

    if text != original:
        SDKCONFIG.write_text(text, encoding="utf-8")
        print("wrote %d symbol(s) into sdkconfig; %d left alone" % (written, skipped))
    else:
        print("sdkconfig unchanged (0 of %d symbol(s) needed writing)" % len(MAPPING))

    # Last: a failure to render sdkconfig must not leave a private payload behind
    # that looks current. --check has returned above; --backend-only wrote its
    # payload and returned too.
    write_private(pathlib.Path(args.board_creds_file), render_board_creds(backend))
    backend_values = {key: value for key, _label, value, _source in backend}
    creds_written = sum(1 for _name, key in BOARD_CREDS if backend_values.get(key))
    print("board credentials: %s (mode 600; %d credential(s), values not printed)"
          % (args.board_creds_file, creds_written))

    if not current_value(text, "CONFIG_MONITOR_WIFI_SSID"):
        print("note: no SSID seed, so the board boots offline until "
              "`wifi <ssid> [pass]` on the serial console")
    return 0


if __name__ == "__main__":
    sys.exit(main())

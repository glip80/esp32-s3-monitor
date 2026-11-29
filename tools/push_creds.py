#!/usr/bin/env python3
"""push_creds -- send board credentials over the silent serial console.

The firmware accepts `secret <name> <value>` and hides the value while it is
typed. This helper reads a private payload file of `name=value` lines and sends
one command per line, then reports only `ok` or `error` plus the name. Values
are never written to stdout, stderr or an exception message.

The payload must be mode 600. Names are the firmware's hyphenated console names
(`ha-token`, `cam-user`, `cam-pass`, `ai-key`, `panel-token`); the underscored
NVS keys are an internal detail and are refused. Blank lines and `#` comments
are skipped. A value with spaces is sent as one quoted console token. Values
must be printable ASCII (0x20..0x7E): the console drops tabs, control bytes and
high bytes, so accepting them would store a mangled secret and still report
success. A double quote cannot be represented and is refused.

`--help` needs no port and does not import pyserial. pyserial is imported only
when the port is actually opened, so the offline host tests need no dependency.
"""

import argparse
import pathlib
import sys
import time

DEFAULT_PAYLOAD = (
    pathlib.Path.home() / ".config" / "esp32-s3-monitor" / "board-creds.env"
)
CRED_NAMES = ("ha-token", "cam-user", "cam-pass", "ai-key", "panel-token")
MAX_VALUE_BYTES = 255
REPLY_TIMEOUT_S = 2.0
INTER_LINE_DELAY_S = 0.05


class PayloadError(ValueError):
    """A payload line cannot be sent safely; the message names no value."""


def console_safe(value):
    """True when the console byte loop carries every byte of value unchanged."""
    return all(0x20 <= ord(character) <= 0x7e for character in value)


def parse_payload(text):
    """Return [(name, value)] from payload text, rejecting unsafe lines."""
    rows = []
    seen = set()
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            raise PayloadError("line %d: expected name=value" % lineno)
        name, _, value = line.partition("=")
        name = name.strip()
        if name not in CRED_NAMES:
            raise PayloadError("line %d: unknown credential name" % lineno)
        if name in seen:
            raise PayloadError("line %d: duplicate credential name" % lineno)
        seen.add(name)
        value = value.strip()
        # The device counts bytes, not Python characters: 128 two-byte letters
        # are 256 bytes and would be rejected by app_creds_value_valid().
        if not value or len(value.encode("utf-8")) > MAX_VALUE_BYTES:
            raise PayloadError("line %d: value length out of range" % lineno)
        if "\r" in value or "\n" in value:
            raise PayloadError("line %d: value contains a line break" % lineno)
        if not console_safe(value):
            raise PayloadError(
                "line %d: value must be printable ASCII (no tab, control or "
                "non-ASCII byte)" % lineno
            )
        # Validate the exact command we will send, so a value the console
        # cannot split as one token is refused before the port is opened.
        build_command(name, value)
        rows.append((name, value))
    return rows


def build_command(name, value):
    """Render one console command. The caller must have validated both."""
    if not console_safe(value) or '"' in value:
        raise PayloadError("value must be printable ASCII without a double quote")
    token = '"%s"' % value if " " in value else value
    return "secret %s %s\r" % (name, token)


def classify_reply(text):
    """Return 'ok', 'error' or None for one reply line from the console."""
    stripped = text.strip()
    if not stripped:
        return None
    word = stripped.split(" ", 1)[0]
    if word == "ok:":
        return "ok"
    if word == "error:":
        return "error"
    return None


def read_reply(port):
    """Read past interleaved IDF logs until a console reply or a timeout."""
    deadline = time.monotonic() + REPLY_TIMEOUT_S
    while time.monotonic() < deadline:
        try:
            raw = port.readline()
        except Exception:
            return None
        if not raw:
            continue
        # Decode for classification only; the text is never printed.
        status = classify_reply(raw.decode("utf-8", "replace"))
        if status is not None:
            return status
    return None


def _open_port(port_name, baud):
    """Import pyserial late: --help and the host tests stay dependency-free."""
    import serial

    return serial.Serial(
        port=port_name,
        baudrate=baud,
        timeout=REPLY_TIMEOUT_S,
        write_timeout=REPLY_TIMEOUT_S,
    )


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Provision board credentials over a silent serial console; "
                    "prints only ok/error and the credential name.",
    )
    parser.add_argument("--payload", default=str(DEFAULT_PAYLOAD),
                        help="mode-600 file of name=value lines (default: %(default)s)")
    parser.add_argument("--port", required=True,
                        help="serial port, e.g. /dev/cu.wchusbserial1420")
    parser.add_argument("--baud", type=int, default=115200,
                        help="serial speed (default: %(default)s)")
    args = parser.parse_args(argv)

    if args.baud <= 0:
        print("error: --baud must be positive")
        return 2

    path = pathlib.Path(args.payload).expanduser()
    try:
        mode = path.stat().st_mode & 0o777
        if mode & 0o077:
            raise PayloadError("payload must be mode 600 (is %04o)" % mode)
        rows = parse_payload(path.read_text(encoding="utf-8"))
    except PayloadError as exc:
        print("error: %s" % exc)
        return 2
    except UnicodeError:
        print("error: payload is not UTF-8 text")
        return 2
    except OSError as exc:
        # strerror names the path, never a value from the file.
        print("error: cannot read payload: %s" % exc.strerror)
        return 2

    try:
        port = _open_port(args.port, args.baud)
    except ImportError:
        print("error: pyserial is required (pip install pyserial)")
        return 2
    except Exception as exc:
        # Exception text is deliberately dropped: a driver may echo bytes.
        print("error: cannot open serial port (%s)" % type(exc).__name__)
        return 2

    ok = failed = 0
    with port:
        for name, value in rows:
            command = build_command(name, value)
            try:
                port.write(command.encode("utf-8"))
                port.flush()
            except Exception as exc:
                print("error %s (write failed: %s)" % (name, type(exc).__name__))
                failed += 1
                continue
            time.sleep(INTER_LINE_DELAY_S)
            status = read_reply(port)
            if status == "ok":
                print("ok   %s" % name)
                ok += 1
            elif status == "error":
                print("error %s" % name)
                failed += 1
            else:
                print("error %s (no reply)" % name)
                failed += 1

    print("%d ok, %d error" % (ok, failed))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())

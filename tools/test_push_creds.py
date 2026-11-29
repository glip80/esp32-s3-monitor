#!/usr/bin/env python3
"""Host tests for tools/push_creds.py -- no board, no serial port, no secrets.

These pin the two properties that matter for provisioning: only the five
hyphenated names are accepted, and no value can reach stdout or stderr.
"""

import contextlib
import importlib.util
import io
import pathlib
import sys
import tempfile
import unittest

MODULE_PATH = pathlib.Path(__file__).with_name("push_creds.py")
SPEC = importlib.util.spec_from_file_location("push_creds", MODULE_PATH)
push_creds = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(push_creds)

SECRET = "hunter2-do-not-print"


class FakePort:
    """Just enough of pyserial for one write/read exchange."""

    def __init__(self, replies):
        self.replies = list(replies)
        self.written = []

    def write(self, data):
        self.written.append(data)
        return len(data)

    def readline(self):
        return self.replies.pop(0).encode("utf-8") if self.replies else b""

    def flush(self):
        pass

    def close(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *_args):
        self.close()


class ParsePayloadTest(unittest.TestCase):
    def test_accepts_all_five_console_names(self):
        text = "\n".join(
            "%s=%s" % (name, SECRET) for name in push_creds.CRED_NAMES
        ) + "\n"
        self.assertEqual(push_creds.parse_payload(text),
                         [(name, SECRET) for name in push_creds.CRED_NAMES])

    def test_skips_blank_lines_and_comments(self):
        text = "# board credentials\n\n  \nha-token=%s\n" % SECRET
        self.assertEqual(push_creds.parse_payload(text), [("ha-token", SECRET)])

    def test_rejects_underscored_nvs_key_without_echoing_value(self):
        with self.assertRaises(push_creds.PayloadError) as caught:
            push_creds.parse_payload("ha_token=%s\n" % SECRET)
        self.assertNotIn(SECRET, str(caught.exception))

    def test_rejects_unknown_name_without_echoing_value(self):
        with self.assertRaises(push_creds.PayloadError) as caught:
            push_creds.parse_payload("not-a-credential=%s\n" % SECRET)
        self.assertNotIn(SECRET, str(caught.exception))

    def test_rejects_empty_value(self):
        with self.assertRaises(push_creds.PayloadError):
            push_creds.parse_payload("ha-token=\n")

    def test_rejects_value_over_255_bytes(self):
        with self.assertRaises(push_creds.PayloadError) as caught:
            push_creds.parse_payload("ha-token=%s\n" % ("x" * 256))
        self.assertNotIn("x" * 256, str(caught.exception))

    def test_rejects_tab_in_value(self):
        # console_task drops 0x09, so a tab would silently change the value.
        with self.assertRaises(push_creds.PayloadError) as caught:
            push_creds.parse_payload("ha-token=abc\tdef\n")
        self.assertNotIn("abc", str(caught.exception))

    def test_rejects_non_ascii_value(self):
        # console_task drops every byte outside 0x20..0x7e.
        with self.assertRaises(push_creds.PayloadError) as caught:
            push_creds.parse_payload("ha-token=café\n")
        self.assertNotIn("café", str(caught.exception))

    def test_rejects_control_byte_in_value(self):
        with self.assertRaises(push_creds.PayloadError) as caught:
            push_creds.parse_payload("ha-token=abc\x7fdef\n")
        self.assertNotIn("abc", str(caught.exception))

    def test_rejects_unprintable_value_directly(self):
        with self.assertRaises(push_creds.PayloadError):
            push_creds.build_command("ha-token", "abc\tdef")

    def test_rejects_line_without_equals(self):
        with self.assertRaises(push_creds.PayloadError):
            push_creds.parse_payload("ha-token\n")

    def test_rejects_duplicate_name(self):
        text = "ha-token=%s\nha-token=%s\n" % (SECRET, SECRET)
        with self.assertRaises(push_creds.PayloadError):
            push_creds.parse_payload(text)

    def test_rejects_value_with_double_quote(self):
        with self.assertRaises(push_creds.PayloadError) as caught:
            push_creds.parse_payload('ha-token="%s\n' % SECRET)
        self.assertNotIn(SECRET, str(caught.exception))


class CommandTest(unittest.TestCase):
    def test_command_spelling(self):
        self.assertEqual(push_creds.build_command("panel-token", SECRET),
                         "secret panel-token %s\r" % SECRET)

    def test_value_with_spaces_is_one_quoted_token(self):
        self.assertEqual(push_creds.build_command("cam-pass", "two words"),
                         'secret cam-pass "two words"\r')

    def test_reply_classification(self):
        self.assertEqual(push_creds.classify_reply("ok: panel-token stored (4 bytes)\r\n"), "ok")
        self.assertEqual(push_creds.classify_reply("error: unknown credential name\r\n"), "error")
        self.assertIsNone(push_creds.classify_reply("I (211) app: running\r\n"))
        self.assertIsNone(push_creds.classify_reply(""))


class MainTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.payload = pathlib.Path(self.tmp.name) / "board-creds.env"
        self.payload.write_text("panel-token=%s\n" % SECRET, encoding="utf-8")
        self.payload.chmod(0o600)

    def tearDown(self):
        self.tmp.cleanup()

    def test_help_needs_no_port_and_lists_arguments(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            with self.assertRaises(SystemExit) as caught:
                push_creds.main(["--help"])
        self.assertEqual(caught.exception.code, 0)
        for flag in ("--payload", "--port", "--baud"):
            self.assertIn(flag, out.getvalue())

    def test_refuses_world_readable_payload(self):
        self.payload.chmod(0o644)
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = push_creds.main(["--payload", str(self.payload), "--port", "fake"])
        self.assertEqual(code, 2)
        self.assertNotIn(SECRET, out.getvalue() + err.getvalue())

    def test_prints_only_status_and_name(self):
        port = FakePort(["ok: panel-token stored (%d bytes)\r\n" % len(SECRET)])
        out, err = io.StringIO(), io.StringIO()
        original = (push_creds._open_port, push_creds.time.sleep)
        push_creds._open_port = lambda _port, _baud: port
        push_creds.time.sleep = lambda _seconds: None
        try:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = push_creds.main(["--payload", str(self.payload), "--port", "fake"])
        finally:
            push_creds._open_port, push_creds.time.sleep = original
        text = out.getvalue() + err.getvalue()
        self.assertEqual(code, 0)
        self.assertNotIn(SECRET, text)
        self.assertIn("ok", text)
        self.assertIn("panel-token", text)
        self.assertEqual(port.written, [("secret panel-token %s\r" % SECRET).encode()])

    def test_port_exception_cannot_leak_a_value(self):
        def explode(_port, _baud):
            raise RuntimeError("serial write of %s failed" % SECRET)

        out, err = io.StringIO(), io.StringIO()
        original = push_creds._open_port
        push_creds._open_port = explode
        try:
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = push_creds.main(["--payload", str(self.payload), "--port", "fake"])
        finally:
            push_creds._open_port = original
        self.assertEqual(code, 2)
        self.assertNotIn(SECRET, out.getvalue() + err.getvalue())


if __name__ == "__main__":
    unittest.main()

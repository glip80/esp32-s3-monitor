"""Provisioner tests: dummy secrets in a temp directory, never the real ones."""

import importlib.util
import pathlib
import stat
import sys

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "panel_provision", ROOT / "tools" / "provision.py"
)
provision = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(provision)

DUMMY = {
    "HASS_TOKEN": "dummy-ha-token",
    "CAM_URL": "http://cam.example:8099",
    "CAM_USER": "dummy-camera-user",
    "CAM_PASSWORD": "dummy-camera-password",
    "AI_URL": "http://ai.example:8088",
    "AI_KEY": "dummy-ai-key",
}


def _clear_environment(monkeypatch):
    """Drop every backend alias so a real shell value cannot reach a test."""

    names = set()
    for key, _label, aliases, *_rest in provision.BACKEND_MAPPING:
        names.add(key)
        names.update(aliases)
    for name in names:
        monkeypatch.delenv(name, raising=False)


def _write_secrets(tmp_path) -> pathlib.Path:
    path = tmp_path / "secrets.env"
    path.write_text(
        "\n".join(
            [
                "ESP32_HA_URL=http://ha.example:8123",
                "HASS_TOKEN=%s" % DUMMY["HASS_TOKEN"],
                "ESP32_CAM_URL=%s" % DUMMY["CAM_URL"],
                "ESP32_CAM_USER=%s" % DUMMY["CAM_USER"],
                "ESP32_CAM_PASSWORD=%s" % DUMMY["CAM_PASSWORD"],
                "ESP32_AI_URL=%s" % DUMMY["AI_URL"],
                "ESP32_AI_KEY=%s" % DUMMY["AI_KEY"],
                "",
            ]
        ),
        encoding="utf-8",
    )
    return path


def _run(secrets, monkeypatch, out):
    argv = [
        "provision.py",
        "--backend-only",
        "--env-file",
        str(secrets),
        "--backend-env",
        str(out),
    ]
    monkeypatch.setattr(sys, "argv", argv)
    return provision.main()


def test_env_is_600_tokens_survive_and_no_value_is_printed(
    tmp_path, monkeypatch, capsys
):
    _clear_environment(monkeypatch)
    secrets = _write_secrets(tmp_path)
    out = tmp_path / ".env"

    assert _run(secrets, monkeypatch, out) == 0
    assert "Rewritten on every run; edits are overwritten." in out.read_text(
        encoding="utf-8"
    )
    first = provision.parse_env_file(out)
    mode = stat.S_IMODE(out.stat().st_mode)
    assert mode == 0o600, oct(mode)
    for key, value in DUMMY.items():
        assert first[key] == value
    assert first["PANEL_BASE_URL"] == "https://192.168.68.123"
    assert first["CA_CERTFILE"] == "/certs/ca.crt"
    assert first["AI_DB_PATH"] == "/data/ai.sqlite3"
    assert first["WEATHER_ENABLED"] == "true"

    printed = capsys.readouterr().out
    for value in list(DUMMY.values()) + [
        first["BACKEND_TOKEN"],
        first["PANEL_TOKEN"],
    ]:
        assert value not in printed

    assert _run(secrets, monkeypatch, out) == 0
    second = provision.parse_env_file(out)
    assert second["BACKEND_TOKEN"] == first["BACKEND_TOKEN"]
    assert second["PANEL_TOKEN"] == first["PANEL_TOKEN"]
    printed = capsys.readouterr().out
    for value in list(DUMMY.values()) + [
        second["BACKEND_TOKEN"],
        second["PANEL_TOKEN"],
    ]:
        assert value not in printed


# parse_env_file strips quotes but does not emulate compose/python-dotenv
# interpolation, so the refusal cases below are the guard for those semantics.
@pytest.mark.parametrize(
    "value",
    ["a'b", "a#b", "a$b", 'a"b', "plain", "", "a\\b", 'a"b$c'],
)
def test_dotenv_value_round_trips(tmp_path, value):
    path = tmp_path / "round-trip.env"
    path.write_text("KEY=%s\n" % provision.dotenv_value(value), encoding="utf-8")
    assert provision.parse_env_file(path)["KEY"] == value


@pytest.mark.parametrize(
    "value, reason",
    [
        ('a\'"b', "both a single and a double quote"),
        ("a'b\\c", "single quote and a backslash"),
        ("a'b$c", "single quote and a dollar sign"),
        ("a\\", "ends with a backslash"),
    ],
)
def test_dotenv_value_refuses_and_names_the_character(value, reason):
    with pytest.raises(provision.DotenvValueError) as caught:
        provision.dotenv_value(value)
    assert reason in str(caught.value)
    assert value not in str(caught.value)


def test_main_refuses_an_ambiguous_value_without_printing_it(
    tmp_path, monkeypatch, capsys
):
    _clear_environment(monkeypatch)
    value = "a'\"b"
    secrets = tmp_path / "secrets.env"
    secrets.write_text("ESP32_CAM_PASSWORD=%s\n" % value, encoding="utf-8")
    out = tmp_path / ".env"

    assert _run(secrets, monkeypatch, out) == 2
    assert not out.exists()
    assert value not in capsys.readouterr().out


def test_environment_alias_beats_every_secrets_file_alias(tmp_path):
    rows = provision.backend_rows(
        {"CAM_URL": "http://from-environment"},
        {"ESP32_CAM_URL": "http://from-file"},
        {},
        "~/.config/esp32-s3-monitor/secrets.env",
        omlx_key=tmp_path / "missing-key",
    )
    by_key = {row[0]: row for row in rows}
    assert by_key["CAM_URL"][2] == "http://from-environment"

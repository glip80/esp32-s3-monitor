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

# The five NVS credentials use the hyphenated console names from
# app_creds_name(); the underscored spellings are private to app_creds.c.
BOARD_CRED_NAMES = ("ha-token", "cam-user", "cam-pass", "ai-key", "panel-token")
BOARD_SECRETS = {
    "HASS_TOKEN": "dummy-ha-token",
    "CAM_USER": "dummy-board-user",
    "CAM_PASSWORD": "dummy-board-password",
    "AI_KEY": "dummy-board-key",
    "WIFI_PASSWORD": "dummy-wifi-password",
}
SECRET_SYMBOLS = ("HA_TOKEN", "CAM_USER", "CAM_PASSWORD", "AI_KEY", "WIFI_PASSWORD")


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


def _write_board_secrets(tmp_path) -> pathlib.Path:
    """Secrets for the full provisioning path, including the Wi-Fi password."""
    path = tmp_path / "board-secrets.env"
    path.write_text(
        "\n".join(
            [
                "ESP32_WIFI_SSID=dummy-ssid",
                "ESP32_WIFI_PASSWORD=%s" % BOARD_SECRETS["WIFI_PASSWORD"],
                "HASS_TOKEN=%s" % BOARD_SECRETS["HASS_TOKEN"],
                "CAM_USER=%s" % BOARD_SECRETS["CAM_USER"],
                "CAM_PASSWORD=%s" % BOARD_SECRETS["CAM_PASSWORD"],
                "ESP32_AI_KEY=%s" % BOARD_SECRETS["AI_KEY"],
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
    assert first["PANEL_BASE_URL"] == "https://192.168.1.20"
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


def test_provision_keeps_secrets_out_of_sdkconfig_and_writes_private_board_creds(
    tmp_path, monkeypatch, capsys
):
    """Only non-secrets reach sdkconfig; the five credentials go to a mode-600 file."""
    _clear_environment(monkeypatch)
    secrets = _write_board_secrets(tmp_path)
    monkeypatch.setattr(provision, "OMLX_KEY", tmp_path / "missing-key")
    sdkconfig = tmp_path / "sdkconfig"
    sdkconfig.write_text('CONFIG_MONITOR_DASHBOARD_NAME="Monitor"\n', encoding="utf-8")
    monkeypatch.setattr(provision, "SDKCONFIG", sdkconfig)
    backend_env = tmp_path / ".env"
    creds = tmp_path / "board-creds.env"
    monkeypatch.setattr(
        sys, "argv", [
            "provision.py",
            "--env-file", str(secrets),
            "--backend-env", str(backend_env),
            "--board-creds-file", str(creds),
        ]
    )

    assert provision.main() == 0

    rendered = sdkconfig.read_text(encoding="utf-8")
    for suffix in SECRET_SYMBOLS:
        assert "CONFIG_MONITOR_%s" % suffix not in rendered
    for value in BOARD_SECRETS.values():
        assert value not in rendered

    payload = creds.read_text(encoding="utf-8")
    assert stat.S_IMODE(creds.stat().st_mode) == 0o600
    for name in BOARD_CRED_NAMES:
        assert "\n%s=" % name in "\n" + payload
    assert "ha-token=%s" % BOARD_SECRETS["HASS_TOKEN"] in payload
    assert "cam-user=%s" % BOARD_SECRETS["CAM_USER"] in payload
    assert "cam-pass=%s" % BOARD_SECRETS["CAM_PASSWORD"] in payload
    assert "ai-key=%s" % BOARD_SECRETS["AI_KEY"] in payload
    # The underscored NVS keys are an internal detail, never payload names.
    for underscored in ("ha_token=", "cam_user=", "cam_pass=", "ai_key="):
        assert underscored not in payload
    # Wi-Fi's password is set on the console, not pushed with the app credentials.
    assert BOARD_SECRETS["WIFI_PASSWORD"] not in payload

    printed = capsys.readouterr().out
    for value in BOARD_SECRETS.values():
        assert value not in printed


def test_check_writes_no_sdkconfig_no_backend_env_and_no_board_creds(
    tmp_path, monkeypatch
):
    """--check only reports: none of the three private files may be written."""
    _clear_environment(monkeypatch)
    secrets = _write_board_secrets(tmp_path)
    monkeypatch.setattr(provision, "OMLX_KEY", tmp_path / "missing-key")
    original = 'CONFIG_MONITOR_DASHBOARD_NAME="Monitor"\n'
    sdkconfig = tmp_path / "sdkconfig"
    sdkconfig.write_text(original, encoding="utf-8")
    monkeypatch.setattr(provision, "SDKCONFIG", sdkconfig)
    backend_env = tmp_path / ".env"
    creds = tmp_path / "board-creds.env"
    monkeypatch.setattr(
        sys, "argv", [
            "provision.py",
            "--env-file", str(secrets),
            "--backend-env", str(backend_env),
            "--board-creds-file", str(creds),
            "--check",
        ]
    )

    assert provision.main() == 0
    assert sdkconfig.read_text(encoding="utf-8") == original
    assert not backend_env.exists()
    assert not creds.exists()


def test_backend_only_refreshes_board_creds_without_writing_sdkconfig(
    tmp_path, monkeypatch, capsys
):
    """Token rotation updates the push payload with the new PANEL_TOKEN only."""
    _clear_environment(monkeypatch)
    secrets = _write_board_secrets(tmp_path)
    secrets.write_text(
        secrets.read_text(encoding="utf-8") + "PANEL_TOKEN=rotated-panel-token\n",
        encoding="utf-8",
    )
    monkeypatch.setattr(provision, "OMLX_KEY", tmp_path / "missing-key")
    original = 'CONFIG_MONITOR_DASHBOARD_NAME="Monitor"\n'
    sdkconfig = tmp_path / "sdkconfig"
    sdkconfig.write_text(original, encoding="utf-8")
    monkeypatch.setattr(provision, "SDKCONFIG", sdkconfig)
    backend_env = tmp_path / ".env"
    creds = tmp_path / "board-creds.env"
    creds.write_text("panel-token=stale-token\n", encoding="utf-8")
    monkeypatch.setattr(
        sys, "argv", [
            "provision.py",
            "--backend-only",
            "--env-file", str(secrets),
            "--backend-env", str(backend_env),
            "--board-creds-file", str(creds),
        ]
    )

    assert provision.main() == 0

    assert provision.parse_env_file(backend_env)["PANEL_TOKEN"] == "rotated-panel-token"
    payload = provision.parse_env_file(creds)
    assert payload["panel-token"] == "rotated-panel-token"
    assert stat.S_IMODE(creds.stat().st_mode) == 0o600
    assert sdkconfig.read_text(encoding="utf-8") == original
    printed = capsys.readouterr().out
    assert "refreshed" in printed
    assert "stale-token" not in payload.values()
    assert "rotated-panel-token" not in printed

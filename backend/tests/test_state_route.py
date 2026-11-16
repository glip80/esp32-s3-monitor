import json
import pathlib

import jsonschema
import pytest
from fastapi.testclient import TestClient
from pydantic import ValidationError

from app.main import app
from app.models import Camera, CamerasSection, Device, DevicesSection
from app.state import (
    CAMERAS_TTL_S,
    DEVICES_TTL_S,
    MAC_TTL_S,
    WEATHER_TTL_S,
    app_state,
)

client = TestClient(app)
HEADERS = {"Authorization": "Bearer test-token"}

ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"


def _state_schema() -> dict:
    return json.loads((ROOT / "panel-state.v1.schema.json").read_text())


def test_state_is_always_fresh_without_conditional_requests():
    app_state.devices.publish(DevicesSection(items=[], total=0, active_total=0))
    first = client.get("/api/v1/state", headers=HEADERS)
    assert first.status_code == 200
    assert first.json()["devices"]["online"] is True
    assert "etag" not in first.headers

    # Advance the app clock beyond the devices TTL; the second response must
    # still be 200 and carry the current online/age, never a 304.
    app_state.advance_for_tests(60)
    second = client.get(
        "/api/v1/state",
        headers={**HEADERS, "If-None-Match": '"stale-validator"'},
    )
    assert second.status_code == 200
    devices = second.json()["devices"]
    assert devices["online"] is False
    assert devices["age_s"] >= 60


def test_boot_id_changes_on_rotate_but_never_304():
    first = client.get("/api/v1/state", headers=HEADERS)
    assert first.status_code == 200
    app_state.rotate_boot_id()
    second = client.get("/api/v1/state", headers=HEADERS)
    assert second.status_code == 200
    assert second.json()["boot_id"] != first.json()["boot_id"]


def test_invalid_section_keeps_last_value():
    app_state.devices.publish(DevicesSection(items=[], total=0, active_total=0), valid=True)
    before = client.get("/api/v1/state", headers=HEADERS).json()["devices"]
    app_state.devices.invalidate()
    after = client.get("/api/v1/state", headers=HEADERS).json()["devices"]
    assert after["items"] == before["items"]
    assert after["online"] is False
    assert after["valid"] is True


def test_initial_document_is_schema_valid_and_empty():
    body = client.get("/api/v1/state", headers=HEADERS).json()
    jsonschema.validate(body, _state_schema())
    assert body["devices"] == {
        "valid": False,
        "online": False,
        "age_s": None,
        "rev": 0,
        "total": 0,
        "active_total": 0,
        "items": [],
    }
    assert body["cameras"] == {
        "valid": False,
        "online": False,
        "age_s": None,
        "rev": 0,
        "items": [],
    }
    assert body["weather"]["valid"] is False
    assert body["weather"]["online"] is False
    assert body["weather"]["age_s"] is None
    assert body["weather"]["rev"] == 0
    assert len(body["weather"]["hourly"]) == 24


def test_each_section_carries_its_own_rev():
    section = DevicesSection(items=[], total=0, active_total=0)
    app_state.devices.publish(section)
    app_state.devices.publish(section)
    body = client.get("/api/v1/state", headers=HEADERS).json()
    assert body["devices"]["rev"] == 2
    assert body["devices"]["rev"] == app_state.devices.rev
    assert body["weather"]["rev"] == 0
    assert body["cameras"]["rev"] == 0


def test_section_ttls_are_silent_source_backstops():
    # Not the poll cadence: the pollers sleep after the fetch, so a cycle is
    # interval + fetch, and these sit above one cycle.
    assert (WEATHER_TTL_S, DEVICES_TTL_S, CAMERAS_TTL_S, MAC_TTL_S) == (
        1800.0,
        45.0,
        20.0,
        3.0,
    )


def test_invalidate_advances_the_section_rev():
    app_state.devices.publish(DevicesSection(items=[], total=0, active_total=0))
    before = client.get("/api/v1/state", headers=HEADERS).json()["devices"]
    app_state.devices.invalidate()
    after = client.get("/api/v1/state", headers=HEADERS).json()["devices"]
    assert after["rev"] == before["rev"] + 1


def test_state_answers_are_not_stored():
    response = client.get("/api/v1/state", headers=HEADERS)
    assert response.status_code == 200
    assert response.headers["cache-control"] == "no-store"
    assert "etag" not in response.headers


def test_totals_are_separate_from_the_items():
    devices = [
        Device(
            entity_id=f"light.desk_{index}",
            name=f"Desk lamp {index}",
            kind="load",
            state="on",
            active=True,
            available=True,
        )
        for index in range(2)
    ]
    app_state.devices.publish(DevicesSection(items=devices, total=57, active_total=3))
    body = client.get("/api/v1/state", headers=HEADERS).json()["devices"]
    assert body["total"] == 57
    assert body["active_total"] == 3
    assert len(body["items"]) == 2


def test_multibyte_names_are_cut_to_the_byte_budget():
    name = "שלום עולם" * 4
    assert len(name) <= 40  # characters: pydantic lets it through
    assert len(name.encode("utf-8")) > 40  # bytes: the panel would not

    app_state.devices.publish(
        DevicesSection(
            items=[
                Device(
                    entity_id="sensor.office_temp",
                    name=name,
                    kind="sensor",
                    state="21.4",
                    active=False,
                    available=True,
                )
            ],
            total=1,
            active_total=0,
        )
    )
    body = client.get("/api/v1/state", headers=HEADERS).json()
    item = body["devices"]["items"][0]
    fitted = item["name"]

    assert len(fitted.encode("utf-8")) <= 40
    assert len(fitted.encode("utf-8")) == 40  # budget fully used
    assert fitted == name[: len(fitted)]  # whole characters only
    assert name.startswith(fitted)
    assert fitted.encode("utf-8").decode("utf-8") == fitted
    assert body["devices"]["rev"] == 1  # the fitted copy kept the section rev


def test_section_caps_reject_oversize_publishes():
    devices = [
        Device(
            entity_id=f"light.desk_{index}",
            name="Desk lamp",
            kind="load",
            state="on",
            active=True,
            available=True,
        )
        for index in range(33)
    ]
    with pytest.raises(ValidationError):
        DevicesSection(items=devices, total=33, active_total=0)

    cameras = [
        Camera(
            id=f"cam{index}",
            name="Camera",
            online=True,
            recording=False,
            frame_seq=0,
            frame_age_s=0,
        )
        for index in range(7)
    ]
    with pytest.raises(ValidationError):
        CamerasSection(items=cameras)


def test_every_api_route_requires_the_token():
    # This FastAPI keeps included routers lazy on app.routes, so the resolved
    # table is the one openapi() builds (still not served: openapi_url is None).
    operations = {
        path: sorted(methods)
        for path, methods in app.openapi()["paths"].items()
        if path.startswith("/api/v1")
    }
    assert operations, "no /api/v1 routes are mounted"
    for path, methods in operations.items():
        for method in methods:
            call = getattr(client, method)
            without = call(path)
            assert without.status_code == 401, f"{method.upper()} {path}"
            wrong = call(path, headers={"Authorization": "Bearer wrong"})
            assert wrong.status_code == 401, f"{method.upper()} {path}"

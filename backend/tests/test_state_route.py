import json
import pathlib

import jsonschema
import pytest
from fastapi.testclient import TestClient
from pydantic import ValidationError

from app.main import app
from app.models import Camera, CamerasSection, Device, DevicesSection
from app.state import app_state

client = TestClient(app)
HEADERS = {"Authorization": "Bearer test-token"}

ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"


def _state_schema() -> dict:
    return json.loads((ROOT / "panel-state.v1.schema.json").read_text())


def test_state_is_cached_with_etag():
    first = client.get("/api/v1/state", headers=HEADERS)
    assert first.status_code == 200
    etag = first.headers["etag"]
    assert etag.startswith('"') and ":" in etag
    second = client.get("/api/v1/state", headers={**HEADERS, "If-None-Match": etag})
    assert second.status_code == 304


def test_boot_id_change_invalidates_etag():
    first = client.get("/api/v1/state", headers=HEADERS)
    etag = first.headers["etag"]
    app_state.rotate_boot_id()
    second = client.get("/api/v1/state", headers={**HEADERS, "If-None-Match": etag})
    assert second.status_code == 200


def test_invalid_section_keeps_last_value():
    app_state.devices.publish(DevicesSection(items=[], total=0, active_total=0), valid=True)
    before = client.get("/api/v1/state", headers=HEADERS).json()["devices"]
    app_state.devices.invalidate()
    after = client.get("/api/v1/state", headers=HEADERS).json()["devices"]
    assert after["items"] == before["items"]
    assert after["online"] is False


def test_initial_document_is_schema_valid_and_empty():
    body = client.get("/api/v1/state", headers=HEADERS).json()
    jsonschema.validate(body, _state_schema())
    assert body["devices"] == {
        "valid": False,
        "online": False,
        "age_s": None,
        "total": 0,
        "active_total": 0,
        "items": [],
    }
    assert body["cameras"] == {
        "valid": False,
        "online": False,
        "age_s": None,
        "items": [],
    }
    assert body["weather"]["valid"] is False
    assert body["weather"]["online"] is False
    assert body["weather"]["age_s"] is None
    assert len(body["weather"]["hourly"]) == 24


def test_state_answers_are_not_stored():
    response = client.get("/api/v1/state", headers=HEADERS)
    assert response.headers["cache-control"] == "no-store"
    cached = client.get(
        "/api/v1/state",
        headers={**HEADERS, "If-None-Match": response.headers["etag"]},
    )
    assert cached.status_code == 304
    assert cached.headers["cache-control"] == "no-store"


def test_invalidate_advances_the_etag():
    app_state.devices.publish(DevicesSection(items=[], total=0, active_total=0))
    etag = client.get("/api/v1/state", headers=HEADERS).headers["etag"]
    app_state.devices.invalidate()
    response = client.get("/api/v1/state", headers={**HEADERS, "If-None-Match": etag})
    assert response.status_code == 200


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
    api_paths = sorted(path for path in app.openapi()["paths"] if path.startswith("/api/v1"))
    assert api_paths, "no /api/v1 routes are mounted"
    for path in api_paths:
        without = client.get(path)
        assert without.status_code == 401, path
        wrong = client.get(path, headers={"Authorization": "Bearer wrong"})
        assert wrong.status_code == 401, path

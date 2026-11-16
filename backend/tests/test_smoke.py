"""End-to-end smoke: both documents the panel polls are served behind auth.

The rest of the suite exercises each route in isolation; this one boots the
whole app once and checks the two endpoints the firmware reads on every cycle.
The response bodies themselves - not the committed examples - are validated
against the contract schemas here.
"""

import json
import pathlib

import jsonschema
import pytest
from fastapi.testclient import TestClient

from app.main import app
from app.models import Device, DevicesSection
from app.state import app_state, empty_mac_section

AUTH = {"Authorization": "Bearer test-token"}
ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"


@pytest.fixture
def client() -> TestClient:
    return TestClient(app)


def _contract(name: str) -> dict:
    return json.loads((ROOT / name).read_text())


def test_state_and_mac_documents_are_available(client):
    unauth = client.get("/api/v1/state")
    state = client.get("/api/v1/state", headers=AUTH)
    mac = client.get("/api/v1/mac", headers=AUTH)
    assert unauth.status_code == 401
    assert state.status_code == 200
    assert mac.status_code == 200
    assert "weather" in state.json()
    assert "mac" in mac.json()


def test_live_state_response_matches_the_contract(client):
    app_state.devices.publish(
        DevicesSection(
            items=[
                Device(
                    entity_id="light.kitchen",
                    name="Kitchen",
                    kind="load",
                    state="on",
                    active=True,
                    available=True,
                )
            ],
            total=1,
            active_total=1,
        )
    )

    response = client.get("/api/v1/state", headers=AUTH)

    assert response.status_code == 200
    body = response.json()
    jsonschema.validate(body, _contract("panel-state.v1.schema.json"))
    assert body["devices"]["items"][0]["entity_id"] == "light.kitchen"


def test_live_mac_response_matches_the_contract(client):
    app_state.mac.publish(
        empty_mac_section().model_copy(
            update={"seq": 7, "host": "alex-studio", "os": "macOS 15.2"}
        )
    )

    response = client.get("/api/v1/mac", headers=AUTH)

    assert response.status_code == 200
    body = response.json()
    jsonschema.validate(body, _contract("panel-mac.v1.schema.json"))
    assert body["mac"]["seq"] == 7
    assert body["mac"]["host"] == "alex-studio"

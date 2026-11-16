"""POST /api/v1/actions: allowlist, HA proxy, optimistic cache and errors."""

import asyncio
import json
import logging
import pathlib
from types import SimpleNamespace
from unittest.mock import AsyncMock

import httpx
import pytest
from fastapi.testclient import TestClient

import app.routes.actions as actions
from app.main import app
from app.sources.ha import HaSource, ha_source
from app.state import app_state

FIXTURE = pathlib.Path(__file__).parent / "fixtures" / "ha_states.json"
TOKEN = "fixture-ha-token"
AUTH = {"Authorization": "Bearer test-token"}


def states() -> list[dict]:
    return json.loads(FIXTURE.read_text())


@pytest.fixture
def client() -> TestClient:
    return TestClient(app)


@pytest.fixture
def api(monkeypatch):
    """A HA source with a mocked transport, mounted on the real route."""

    calls: list[httpx.Request] = []
    mode = {"service_status": 200, "state_status": 200, "state": "off"}

    def handler(request: httpx.Request) -> httpx.Response:
        calls.append(request)
        path = request.url.path
        if path == "/api/states":
            return httpx.Response(200, json=states())
        if path.startswith("/api/services/"):
            return httpx.Response(mode["service_status"], json=[])
        if path.startswith("/api/states/"):
            if mode["state_status"] != 200:
                return httpx.Response(mode["state_status"])
            entity_id = path.rsplit("/", 1)[1]
            return httpx.Response(
                200,
                json={
                    "entity_id": entity_id,
                    "state": mode["state"],
                    "attributes": {"friendly_name": "Kitchen Light"},
                },
            )
        return httpx.Response(404)

    source = HaSource(
        cache=app_state.devices,
        clock=app_state.clock,
        base_url="http://ha.test",
        token=TOKEN,
        client=httpx.AsyncClient(
            transport=httpx.MockTransport(handler),
            headers={"Authorization": f"Bearer {TOKEN}"},
        ),
    )
    asyncio.run(source.poll(app_state.clock))
    monkeypatch.setattr(actions, "ha_source", source)
    return SimpleNamespace(source=source, calls=calls, mode=mode)


def _cached(entity_id: str):
    section = app_state.devices.view(app_state.clock).value
    assert section is not None
    return next(item for item in section.items if item.entity_id == entity_id)


def test_action_requires_the_token(client):
    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_off"},
    )
    assert response.status_code == 401


@pytest.mark.parametrize(
    ("entity_id", "service"),
    [
        ("light.kitchen", "set_temperature"),
        ("cover.garage", "turn_on"),
        ("sensor.office", "turn_on"),
        ("sun.sun", "turn_on"),
        ("notanentity", "turn_on"),
        ("Light.Kitchen", "turn_on"),
        ("light.kitchen/../config", "turn_on"),
        ("light.kitchen extra", "turn_on"),
        ("light.kitchen", ""),
    ],
)
def test_wrong_service_is_rejected(client, entity_id, service):
    response = client.post(
        "/api/v1/actions",
        json={"entity_id": entity_id, "service": service},
        headers=AUTH,
    )
    assert response.status_code == 422
    assert response.json()["ok"] is False


def test_action_posts_the_service_and_returns_the_reread_device(client, api):
    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_off"},
        headers=AUTH,
    )

    assert response.status_code == 200
    body = response.json()
    assert body["ok"] is True
    assert body["item"]["entity_id"] == "light.kitchen"
    assert body["item"]["state"] == "off"
    assert body["item"]["active"] is False
    assert _cached("light.kitchen").state == "off"
    assert _cached("light.kitchen").active is False
    section = app_state.devices.view(app_state.clock).value
    assert section is not None
    assert section.total == 5
    assert section.active_total == 2

    posts = [request for request in api.calls if request.method == "POST"]
    assert len(posts) == 1
    assert posts[0].url.path == "/api/services/light/turn_off"
    assert json.loads(posts[0].content) == {"entity_id": "light.kitchen"}
    assert posts[0].headers["authorization"] == f"Bearer {TOKEN}"

    reads = [
        request
        for request in api.calls
        if request.method == "GET" and request.url.path == "/api/states/light.kitchen"
    ]
    assert len(reads) == 1


def test_the_reread_value_wins_over_the_optimistic_one(client, api):
    api.mode["state"] = "unavailable"

    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_off"},
        headers=AUTH,
    )

    assert response.status_code == 200
    item = response.json()["item"]
    assert item["state"] == "unavailable"
    assert item["available"] is False
    assert _cached("light.kitchen").available is False


def test_a_failed_reread_keeps_the_optimistic_value(client, api):
    api.mode["state_status"] = 500

    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_off"},
        headers=AUTH,
    )

    assert response.status_code == 200
    assert response.json()["item"]["state"] == "off"
    assert _cached("light.kitchen").state == "off"


def test_ha_timeout_returns_502(client, monkeypatch):
    monkeypatch.setattr(
        ha_source,
        "call",
        AsyncMock(side_effect=httpx.TimeoutException("slow")),
    )

    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_off"},
        headers=AUTH,
    )

    assert response.status_code == 502
    assert response.json()["ok"] is False


def test_ha_5xx_returns_502_and_leaves_the_cache_untouched(client, api):
    api.mode["service_status"] = 503

    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_off"},
        headers=AUTH,
    )

    assert response.status_code == 502
    assert response.json()["ok"] is False
    # The optimistic value must not survive a failed service call.
    assert _cached("light.kitchen").state == "on"
    assert _cached("light.kitchen").active is True


def test_an_action_does_not_refresh_a_stale_section(client, api):
    app_state.advance_for_tests(60)
    app_state.devices.invalidate()
    stale = app_state.devices.view(app_state.clock)
    rev = app_state.devices.rev
    assert stale.online is False
    assert stale.age_s is not None and stale.age_s >= 60

    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_off"},
        headers=AUTH,
    )

    assert response.status_code == 200
    assert response.json()["item"]["state"] == "off"
    after = app_state.devices.view(app_state.clock)
    assert after.online is False
    assert after.age_s == stale.age_s
    assert app_state.devices.rev == rev
    assert _cached("light.kitchen").state == "on"


def test_ha_connection_error_returns_502(client, monkeypatch):
    monkeypatch.setattr(
        ha_source,
        "call",
        AsyncMock(side_effect=httpx.ConnectError("refused")),
    )

    response = client.post(
        "/api/v1/actions",
        json={"entity_id": "light.kitchen", "service": "turn_on"},
        headers=AUTH,
    )

    assert response.status_code == 502
    assert response.json()["error"]["code"]


def test_action_errors_never_log_the_token(client, api, caplog):
    api.mode["service_status"] = 503
    with caplog.at_level(logging.DEBUG, logger="app.sources.ha"):
        response = client.post(
            "/api/v1/actions",
            json={"entity_id": "light.kitchen", "service": "turn_off"},
            headers=AUTH,
        )

    assert response.status_code == 502
    assert caplog.text
    assert TOKEN not in caplog.text

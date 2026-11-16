import json
import pathlib

import jsonschema
from fastapi.testclient import TestClient

from app.clock import FakeClock
from app.main import app
from app.models import MacSection
from app.state import app_state, empty_mac_section

client = TestClient(app)
HEADERS = {"Authorization": "Bearer test-token"}

ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"


def _mac_schema() -> dict:
    return json.loads((ROOT / "panel-mac.v1.schema.json").read_text())


def _sample(seq: int) -> MacSection:
    return empty_mac_section().model_copy(
        update={"seq": seq, "host": "alex-studio", "os": "macOS 15.2"}
    )


def test_mac_is_cached_with_etag():
    app_state.mac.publish(_sample(1))
    first = client.get("/api/v1/mac", headers=HEADERS)
    assert first.status_code == 200
    etag = first.headers["etag"]
    assert etag.startswith('"') and ":" in etag
    second = client.get("/api/v1/mac", headers={**HEADERS, "If-None-Match": etag})
    assert second.status_code == 304


def test_mac_keeps_seq_and_carries_no_state_sections():
    app_state.mac.publish(_sample(184322))
    body = client.get("/api/v1/mac", headers=HEADERS).json()
    assert body["mac"]["seq"] == 184322
    assert "weather" not in body
    assert "devices" not in body
    assert set(body) == {"api", "boot_id", "rev", "mac"}


def test_mac_document_matches_contract_schema():
    app_state.mac.publish(_sample(2))
    body = client.get("/api/v1/mac", headers=HEADERS).json()
    jsonschema.validate(body, _mac_schema())


def test_empty_mac_document_is_schema_valid():
    body = client.get("/api/v1/mac", headers=HEADERS).json()
    jsonschema.validate(body, _mac_schema())
    assert body["mac"]["valid"] is False
    assert body["mac"]["online"] is False
    assert body["mac"]["age_s"] is None


def test_mac_cache_miss_after_two_seconds_returns_200(monkeypatch):
    """The Mac publishes every 2 s; a newer sample must defeat the validator."""

    clock = FakeClock(1000.0)
    monkeypatch.setattr(app_state, "clock", clock)
    app_state.mac.publish(_sample(10), clock)
    etag = client.get("/api/v1/mac", headers=HEADERS).headers["etag"]

    clock.advance(2)
    app_state.mac.publish(_sample(11), clock)
    response = client.get("/api/v1/mac", headers={**HEADERS, "If-None-Match": etag})

    assert response.status_code == 200
    body = response.json()
    assert body["mac"]["seq"] == 11
    assert body["mac"]["age_s"] == 0


def test_mac_publish_advances_the_shared_rev():
    before = client.get("/api/v1/mac", headers=HEADERS).json()["rev"]
    app_state.mac.publish(_sample(5))
    after = client.get("/api/v1/mac", headers=HEADERS).json()["rev"]
    assert after > before


def test_mac_answers_are_not_stored():
    response = client.get("/api/v1/mac", headers=HEADERS)
    assert response.headers["cache-control"] == "no-store"

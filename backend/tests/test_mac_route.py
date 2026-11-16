import json
import pathlib

import jsonschema
from fastapi.testclient import TestClient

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


def test_mac_is_always_200_and_keeps_seq_and_rev():
    app_state.mac.publish(_sample(184322))
    response = client.get("/api/v1/mac", headers=HEADERS)
    assert response.status_code == 200
    assert "etag" not in response.headers
    body = response.json()
    assert body["mac"]["seq"] == 184322
    assert body["mac"]["rev"] == 1
    assert body["mac"]["rev"] == app_state.mac.rev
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
    assert body["mac"]["rev"] == 0


def test_mac_stays_fresh_after_two_seconds():
    """The Mac publishes every 2 s; each poll must be a fresh 200."""

    app_state.mac.publish(_sample(10))
    first = client.get("/api/v1/mac", headers=HEADERS)
    assert first.status_code == 200
    assert first.json()["mac"]["online"] is True

    app_state.advance_for_tests(2)
    second = client.get(
        "/api/v1/mac",
        headers={**HEADERS, "If-None-Match": '"stale-validator"'},
    )
    assert second.status_code == 200
    body = second.json()
    assert body["mac"]["seq"] == 10
    assert body["mac"]["online"] is True
    assert body["mac"]["age_s"] >= 2


def test_mac_publish_advances_the_shared_rev():
    before = client.get("/api/v1/mac", headers=HEADERS).json()["rev"]
    app_state.mac.publish(_sample(5))
    after = client.get("/api/v1/mac", headers=HEADERS).json()["rev"]
    assert after > before


def test_mac_answers_are_not_stored():
    response = client.get("/api/v1/mac", headers=HEADERS)
    assert response.status_code == 200
    assert response.headers["cache-control"] == "no-store"
    assert "etag" not in response.headers

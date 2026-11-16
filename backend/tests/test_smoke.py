"""End-to-end smoke: both documents the panel polls are served behind auth.

The rest of the suite exercises each route in isolation; this one boots the
whole app once and checks the two endpoints the firmware reads on every cycle.
"""

import pytest
from fastapi.testclient import TestClient

from app.main import app

AUTH = {"Authorization": "Bearer test-token"}


@pytest.fixture
def client() -> TestClient:
    return TestClient(app)


def test_state_and_mac_documents_are_available(client):
    unauth = client.get("/api/v1/state")
    state = client.get("/api/v1/state", headers=AUTH)
    mac = client.get("/api/v1/mac", headers=AUTH)
    assert unauth.status_code == 401
    assert state.status_code == 200
    assert mac.status_code == 200
    assert "weather" in state.json()
    assert "mac" in mac.json()

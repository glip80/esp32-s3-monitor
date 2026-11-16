from fastapi.testclient import TestClient

from app.main import app

client = TestClient(app)


def test_healthz_is_open_and_reports_sources():
    response = client.get("/healthz")
    assert response.status_code == 200
    body = response.json()
    assert body["ok"] is True
    assert isinstance(body["sources"], dict)

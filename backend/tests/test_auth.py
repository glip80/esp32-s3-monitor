import pytest
from fastapi.testclient import TestClient
from pydantic import ValidationError

from app.main import app
from app.settings import Settings

client = TestClient(app)


def test_healthz_needs_no_token():
    assert client.get("/healthz").status_code == 200


def test_api_needs_bearer_token():
    assert client.get("/api/v1/state").status_code == 401
    wrong = client.get("/api/v1/state", headers={"Authorization": "Bearer nope"})
    assert wrong.status_code == 401
    ok = client.get("/api/v1/state", headers={"Authorization": "Bearer test-token"})
    assert ok.status_code == 200


@pytest.mark.parametrize("blank", ["", "   ", "\t\n"])
def test_backend_token_must_not_be_blank(blank):
    with pytest.raises(ValidationError):
        Settings(backend_token=blank, _env_file=None)

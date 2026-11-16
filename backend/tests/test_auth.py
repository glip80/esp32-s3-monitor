import pytest
from fastapi.testclient import TestClient
from pydantic import ValidationError

from app.auth import UnauthorizedError, require_token
from app.main import app
from app.settings import Settings

client = TestClient(app)

UNAUTHORIZED = {"ok": False, "error": {"code": "unauthorized", "message": "invalid token"}}


def test_healthz_needs_no_token():
    assert client.get("/healthz").status_code == 200


def test_api_needs_bearer_token():
    missing = client.get("/api/v1/state")
    assert missing.status_code == 401
    assert missing.headers["www-authenticate"] == "Bearer"
    assert missing.json() == UNAUTHORIZED

    wrong = client.get("/api/v1/state", headers={"Authorization": "Bearer nope"})
    assert wrong.status_code == 401
    assert wrong.json() == UNAUTHORIZED

    ok = client.get("/api/v1/state", headers={"Authorization": "Bearer test-token"})
    assert ok.status_code == 200


def test_openapi_is_not_served():
    assert client.get("/openapi.json").status_code == 404


def test_non_ascii_header_is_rejected_not_crashed():
    # Raw latin-1 header bytes, as HTTP actually carries them: secrets.compare_digest
    # would raise on str, so the dependency compares bytes.
    response = client.get(
        "/api/v1/state",
        headers=[(b"authorization", b"Bearer t\xf6k\xe9n")],
    )
    assert response.status_code == 401
    assert response.json() == UNAUTHORIZED


@pytest.mark.parametrize("blank", ["", "   ", "\t\n"])
def test_backend_token_must_not_be_blank(blank):
    with pytest.raises(ValidationError):
        Settings(backend_token=blank, _env_file=None)


@pytest.mark.parametrize("bad", ["tökén", "two words"])
def test_backend_token_must_be_plain_ascii(bad):
    with pytest.raises(ValidationError):
        Settings(backend_token=bad, _env_file=None)


def test_require_token_compares_bytes():
    with pytest.raises(UnauthorizedError):
        require_token("Bearer tökén")

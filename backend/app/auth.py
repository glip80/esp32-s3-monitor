"""Bearer-token gate for every panel-facing API route."""

import secrets

from fastapi import Header, HTTPException

from .settings import settings


def require_token(authorization: str | None = Header(default=None)) -> None:
    """Reject a request whose Authorization header is not the shared token."""

    expected = f"Bearer {settings.backend_token}"
    if authorization is None or not secrets.compare_digest(authorization, expected):
        raise HTTPException(
            status_code=401,
            detail={"ok": False, "error": {"code": "unauthorized", "message": "invalid token"}},
        )

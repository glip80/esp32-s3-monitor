"""Bearer-token gate for every panel-facing API route."""

import secrets

from fastapi import Header

from .settings import settings


class UnauthorizedError(Exception):
    """The request did not carry the shared bearer token."""


def require_token(authorization: str | None = Header(default=None)) -> None:
    """Reject a request whose Authorization header is not the shared token."""

    expected = f"Bearer {settings.backend_token}".encode()
    # Headers arrive as latin-1 text; encode rather than compare str, because
    # secrets.compare_digest raises TypeError on non-ASCII strings.
    provided = authorization.encode("latin-1", "replace") if authorization else None
    if provided is None or not secrets.compare_digest(provided, expected):
        raise UnauthorizedError

import asyncio
from collections.abc import AsyncIterator
from contextlib import asynccontextmanager

from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse

from .auth import UnauthorizedError
from .routes import actions_router, mac_router, state_router
from .settings import settings
from .sources.ha import HaPoller, ha_configured, ha_source

UNAUTHORIZED_BODY = {
    "ok": False,
    "error": {"code": "unauthorized", "message": "invalid token"},
}


@asynccontextmanager
async def lifespan(app: FastAPI) -> AsyncIterator[None]:
    """Start the Home Assistant loop only when both URL and token exist.

    An unconfigured hub (including every test run, where the conftest blanks
    ``HASS_TOKEN``) must not open a connection or leave a background task.
    """

    poller_task: asyncio.Task | None = None
    if ha_configured(settings):
        poller_task = asyncio.create_task(HaPoller(ha_source).run(), name="ha-poller")
    try:
        yield
    finally:
        if poller_task is not None:
            poller_task.cancel()
            try:
                await poller_task
            except asyncio.CancelledError:
                pass
        await ha_source.aclose()


app = FastAPI(
    title="panel-hub",
    docs_url=None,
    redoc_url=None,
    openapi_url=None,
    lifespan=lifespan,
)


@app.exception_handler(UnauthorizedError)
async def unauthorized(request: Request, exc: UnauthorizedError) -> JSONResponse:
    """Answer with the contract envelope, not FastAPI's {"detail": ...} wrapper."""

    return JSONResponse(
        status_code=401,
        content=UNAUTHORIZED_BODY,
        headers={"WWW-Authenticate": "Bearer"},
    )


@app.get("/healthz")
def healthz() -> dict:
    return {"ok": True, "sources": {}}


app.include_router(state_router)
app.include_router(mac_router)
app.include_router(actions_router)

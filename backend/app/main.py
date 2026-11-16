import asyncio
from collections.abc import AsyncIterator
from contextlib import asynccontextmanager

from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse

from .auth import UnauthorizedError
from .routes import actions_router, mac_router, state_router
from .settings import settings
from .sources.ha import HaPoller, ha_configured, ha_source
from .sources.mac import MacPoller, mac_configured, mac_source
from .sources.weather import WeatherPoller, weather_source

UNAUTHORIZED_BODY = {
    "ok": False,
    "error": {"code": "unauthorized", "message": "invalid token"},
}


@asynccontextmanager
async def lifespan(app: FastAPI) -> AsyncIterator[None]:
    """Start the source loops for as long as the app serves.

    Weather has defaults and runs unless ``WEATHER_ENABLED=false``. Home
    Assistant and macmon run only when their URL exists (and, for Home
    Assistant, its token): an unconfigured hub (including every test run, where
    the conftest blanks ``HASS_TOKEN`` and ``MACMON_URL``) must not open a
    connection or leave a background task.
    """

    tasks: list[asyncio.Task] = []
    if ha_configured(settings):
        tasks.append(asyncio.create_task(HaPoller(ha_source).run(), name="ha-poller"))
    if mac_configured(settings):
        tasks.append(
            asyncio.create_task(MacPoller(mac_source).run(), name="mac-poller")
        )
    if settings.weather_enabled:
        tasks.append(
            asyncio.create_task(
                WeatherPoller(weather_source).run(), name="weather-poller"
            )
        )
    try:
        yield
    finally:
        for task in tasks:
            task.cancel()
        for task in tasks:
            try:
                await task
            except asyncio.CancelledError:
                pass
        await ha_source.aclose()
        await mac_source.aclose()
        await weather_source.aclose()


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

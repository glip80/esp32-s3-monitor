import asyncio
import logging
from collections.abc import AsyncIterator, Awaitable, Callable
from contextlib import asynccontextmanager

from fastapi import FastAPI, Request, Response
from fastapi.responses import JSONResponse

from .auth import UnauthorizedError
from .routes import (
    actions_router,
    ai_router,
    cameras_router,
    device_router,
    mac_router,
    state_router,
)
from .sessions import session_store
from .settings import settings
from .sources.ai import ai_source
from .sources.board import BoardPoller, board_configured, board_source
from .sources.cameras import (
    CameraPoller,
    CameraPrefetcher,
    camera_configured,
    camera_source,
)
from .sources.ha import HaPoller, ha_configured, ha_source
from .sources.mac import MacPoller, mac_configured, mac_source
from .sources.weather import WeatherPoller, weather_source
from .tab import TAB_HEADER, tab_state

logger = logging.getLogger(__name__)

UNAUTHORIZED_BODY = {
    "ok": False,
    "error": {"code": "unauthorized", "message": "invalid token"},
}


@asynccontextmanager
async def lifespan(app: FastAPI) -> AsyncIterator[None]:
    """Start the source loops for as long as the app serves.

    Weather has defaults and runs unless ``WEATHER_ENABLED=false``. Home
    Assistant, macmon, the cam-dashboard and the board run only when their URL
    exists (and, for Home Assistant and the board, their token): an
    unconfigured hub (including every test run, where the conftest blanks
    ``HASS_TOKEN``, ``MACMON_URL``, ``CAM_URL``, ``PANEL_BASE_URL`` and
    ``PANEL_TOKEN``) must not open a connection or leave a background task.

    The camera stills get two loops: the overview poll fills the section on
    every tab, while the prefetch only fetches JPEGs when the panel last said
    it was on the cameras tab (``TabState``), so an idle hub is quiet.
    """

    tasks: list[asyncio.Task] = []

    # Seven days of chat is the whole retention policy; a missing volume must
    # not stop the hub, so the prune is best-effort and the store opens lazily
    # again on the next request.
    try:
        session_store.prune()
    except Exception as exc:  # noqa: BLE001 - startup must survive a bad volume
        logger.warning("ai session prune failed: %s", type(exc).__name__)

    if ha_configured(settings):
        tasks.append(asyncio.create_task(HaPoller(ha_source).run(), name="ha-poller"))
    if mac_configured(settings):
        tasks.append(
            asyncio.create_task(MacPoller(mac_source).run(), name="mac-poller")
        )
    if camera_configured(settings):
        tasks.append(
            asyncio.create_task(CameraPoller(camera_source).run(), name="camera-poller")
        )
        tasks.append(
            asyncio.create_task(
                CameraPrefetcher(camera_source).run(), name="camera-prefetcher"
            )
        )
    if board_configured(settings):
        tasks.append(
            asyncio.create_task(BoardPoller(board_source).run(), name="board-poller")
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
        await camera_source.aclose()
        await board_source.aclose()
        await ai_source.aclose()


app = FastAPI(
    title="panel-hub",
    docs_url=None,
    redoc_url=None,
    openapi_url=None,
    lifespan=lifespan,
)

# Only the two polling endpoints carry the tab hint. Recording a header from
# an unauthenticated caller would let anyone turn the camera egress on, so the
# hint is applied after the route answered 200.
TAB_PATHS = frozenset({"/api/v1/state", "/api/v1/mac"})


@app.middleware("http")
async def record_panel_tab(
    request: Request, call_next: Callable[[Request], Awaitable[Response]]
) -> Response:
    """Remember which tab the panel is showing, for the still prefetch."""

    tab = request.headers.get(TAB_HEADER)
    response = await call_next(request)
    if tab is not None and response.status_code == 200:
        if request.url.path in TAB_PATHS:
            tab_state.set(tab)
    return response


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
app.include_router(cameras_router)
app.include_router(device_router)
app.include_router(ai_router)

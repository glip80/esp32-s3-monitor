"""cam-dashboard cameras: the overview list and the still proxy.

The dashboard on the LAN already owns the camera credentials and the RTSP
paths, so the hub only reads its small JSON overview and asks it for one JPEG
per online camera. The stills are expensive for the dashboard (one ffmpeg grab
each), so they are prefetched only while the panel reports the cameras tab,
and the panel's own frame request is proxied rather than served from the
dashboard directly.

The cache envelope (``valid``/``online``/``age_s``/``rev``) is stamped by the
document builder, never by this source. A failed overview calls
``invalidate()`` and keeps the last camera list *and* the last stills, so the
wall keeps rendering while the dashboard is down. ``frame_seq`` advances only
when a new JPEG is stored; a failed or timed-out fetch never touches it.

Credentials come from ``cam_user``/``cam_password`` and travel only in a Basic
``Authorization`` header. No log line, error body or exception text contains
them: failures are logged by exception type and HTTP status.
"""

import asyncio
import logging
from collections.abc import Awaitable, Callable, Mapping
from dataclasses import dataclass

import httpx

from ..cache import SectionCache
from ..clock import Clock
from ..models import Camera, CamerasSection
from ..settings import Settings, settings
from ..state import (
    MAX_CAMERAS,
    MAX_NAME_BYTES,
    app_state,
    empty_cameras_section,
    fit_text,
)
from ..tab import TabState, tab_state
from .common import CachedSectionSource, StateClock, clock_for_publish

logger = logging.getLogger(__name__)

OVERVIEW_TIMEOUT_S = 8.0
FRAME_TIMEOUT_S = 6.0
CAMERA_POLL_INTERVAL_S = 15.0

# The prefetch is one gather per tick; a slow camera must not hold the others
# (or the next tick) hostage. The route's own frame request shares the bound.
PREFETCH_INTERVAL_S = 15.0
PREFETCH_TIMEOUT_S = 6.0

FRAME_WIDTH = 368
FRAME_HEIGHT = 154

MAX_CAMERA_ID_BYTES = 32

# The dashboard is down as a steady state; warn on the transition and every
# 10 minutes after it (40 x 15 s) instead of four lines a minute.
FAILURE_LOG_EVERY = 40


class UnknownCamera(Exception):
    """The request named a camera the cached overview does not list."""


class CameraFrameError(Exception):
    """The dashboard could not supply a still; the message never has secrets."""


@dataclass(frozen=True)
class CameraInfo:
    """One camera as the overview describes it, before the frame store."""

    id: str
    name: str
    online: bool
    recording: bool


@dataclass(frozen=True)
class StoredFrame:
    """The newest still for one camera: when it arrived and its sequence."""

    jpeg: bytes
    seq: int
    stored_at: float


def _basic_auth(cam_user: str, cam_password: str) -> httpx.BasicAuth | None:
    """Basic auth only when something is configured, like the firmware."""

    if not cam_user and not cam_password:
        return None
    return httpx.BasicAuth(cam_user, cam_password)


def cameras_from_overview(payload: object) -> list[CameraInfo] | None:
    """Parse ``<cam_url>/api/overview`` into at most six cameras.

    ``None`` means the body is not an overview at all (a failed poll); an empty
    list is a valid dashboard with no cameras. An entry without a usable id is
    skipped, and one whose id cannot fit the contract's 32-byte cap is skipped
    too, because the panel could not ask for its still by the shortened id.
    """

    if not isinstance(payload, Mapping):
        return None
    raw = payload.get("cameras")
    if not isinstance(raw, list):
        return None

    cameras: list[CameraInfo] = []
    for entry in raw:
        if len(cameras) >= MAX_CAMERAS:
            break
        if not isinstance(entry, Mapping):
            continue
        cam_id = entry.get("id")
        if not isinstance(cam_id, str) or not cam_id:
            continue
        if len(cam_id.encode("utf-8")) > MAX_CAMERA_ID_BYTES:
            continue
        name = entry.get("name")
        if not isinstance(name, str) or not name.strip():
            name = cam_id
        recording = entry.get("recording")
        active = isinstance(recording, Mapping) and recording.get("active") is True
        cameras.append(
            CameraInfo(
                id=cam_id,
                name=name,
                online=entry.get("online") is True,
                recording=active,
            )
        )
    return cameras


def camera_configured(config: Settings = settings) -> bool:
    """The camera loops only run when a dashboard URL is configured."""

    return bool(config.cam_url.strip())


def _seconds(now: float | Clock) -> float:
    return now.now() if isinstance(now, Clock) else float(now)


class CameraSource(CachedSectionSource[CamerasSection]):
    """Poll the dashboard overview and proxy one still per camera."""

    def __init__(
        self,
        cache: SectionCache[CamerasSection] | None = None,
        clock: Clock | None = None,
        *,
        url: str | None = None,
        config: Settings | None = None,
        client: httpx.AsyncClient | None = None,
        tab: TabState | None = None,
        prefetch_timeout_s: float = PREFETCH_TIMEOUT_S,
    ) -> None:
        config = config if config is not None else settings
        self._cache = cache if cache is not None else app_state.cameras
        self._clock: Clock = clock or StateClock(lambda: app_state.clock)
        self._tab = tab if tab is not None else tab_state
        resolved = url if url is not None else config.cam_url
        self._url = resolved.strip().rstrip("/")
        self._auth = _basic_auth(config.cam_user, config.cam_password)
        self._prefetch_timeout_s = prefetch_timeout_s
        self._client = client
        self._owns_client = client is None
        self._infos: list[CameraInfo] = []
        self._frames: dict[str, StoredFrame] = {}
        self._last_ok = False
        self._failures = 0

    @property
    def cache(self) -> SectionCache[CamerasSection]:
        return self._cache

    @property
    def last_poll_ok(self) -> bool:
        """Whether the most recent overview poll returned a usable list."""

        return self._last_ok

    def _client_or_create(self) -> httpx.AsyncClient:
        if self._client is None:
            self._client = httpx.AsyncClient(timeout=FRAME_TIMEOUT_S)
        return self._client

    async def aclose(self) -> None:
        """Release the connection pool; an injected client belongs to its owner."""

        if self._client is not None and self._owns_client:
            await self._client.aclose()
            self._client = None

    def _empty(self) -> CamerasSection:
        return empty_cameras_section()

    def _failed(
        self, now: float | Clock, message: str, *args: object
    ) -> CamerasSection:
        """Count one failed overview, log it if due, and keep the last cameras."""

        self._last_ok = False
        self._failures += 1
        if self._failures == 1 or self._failures % FAILURE_LOG_EVERY == 0:
            logger.warning(message, *args)
        return self._keep_last(now)

    async def poll_overview(self, now: float | Clock) -> CamerasSection:
        """Fetch and publish; a failure keeps the last list and the last stills."""

        if not self._url:
            return self._failed(
                now, "camera dashboard is not configured; keeping the last cameras"
            )
        if not self._url.lower().startswith(("http://", "https://")):
            return self._failed(now, "camera dashboard URL is not an http(s) URL")

        try:
            response = await self._client_or_create().get(
                f"{self._url}/api/overview",
                timeout=OVERVIEW_TIMEOUT_S,
                auth=self._auth,
            )
        except (httpx.HTTPError, httpx.InvalidURL) as exc:
            return self._failed(
                now, "camera overview failed: %s", type(exc).__name__
            )

        if response.status_code != 200:
            return self._failed(
                now, "camera overview failed with status %d", response.status_code
            )

        try:
            payload = response.json()
        except (ValueError, TypeError):
            return self._failed(now, "camera overview is not valid JSON")

        infos = cameras_from_overview(payload)
        if infos is None:
            return self._failed(now, "camera overview has no usable camera list")

        self._infos = infos
        self._drop_missing_frames()
        section = self._publish(now)
        self._last_ok = True
        if self._failures:
            logger.info(
                "camera overview recovered after %d failed polls", self._failures
            )
            self._failures = 0
        logger.debug(
            "cameras: %d configured, %d online",
            len(infos),
            sum(1 for info in infos if info.online),
        )
        return section

    async def frame(self, cam_id: str) -> bytes:
        """Return one camera's current JPEG, after checking the whitelist.

        The still is fetched fresh from the dashboard: a failure is a 502 at
        the route, never an old picture passed off as the current one. A
        successful fetch is stored so ``frame_seq`` changes and a timed-out
        prefetch keeps the previous frame.
        """

        if cam_id not in self._known_ids():
            raise UnknownCamera(cam_id)
        jpeg = await self._fetch_jpeg(cam_id)
        self._store(cam_id, jpeg)
        return jpeg

    async def prefetch_once(self) -> None:
        """Refresh the stills of online cameras while the panel is on the tab.

        No work if the last overview poll failed: four ffmpeg grabs per tick
        would only add load to an unhealthy dashboard. No work either when the
        panel's cameras hint has gone stale, so a panel that dies or loses
        Wi-Fi does not keep the stills coming forever. The request that
        switches tabs returns first; this runs on the next loop tick. One
        camera's timeout or failure never stops the others and never clears a
        frame.
        """

        if not self._last_ok:
            return
        if not self._tab.on_cameras:
            return
        online = [info.id for info in self._infos if info.online]
        if not online:
            return
        await asyncio.gather(*(self._prefetch(cam_id) for cam_id in online))

    async def _prefetch(self, cam_id: str) -> None:
        try:
            await asyncio.wait_for(
                self.frame(cam_id), timeout=self._prefetch_timeout_s
            )
        except TimeoutError:
            logger.debug(
                "camera %s prefetch timed out; keeping the last frame", cam_id
            )
        except (UnknownCamera, CameraFrameError):
            pass
        except Exception as exc:  # noqa: BLE001 - one camera must not stop the rest
            logger.warning(
                "camera %s prefetch error: %s", cam_id, type(exc).__name__
            )

    def _known_ids(self) -> set[str]:
        return {info.id for info in self._infos}

    async def _fetch_jpeg(self, cam_id: str) -> bytes:
        if not self._url:
            raise CameraFrameError("camera dashboard is not configured")
        if not self._url.lower().startswith(("http://", "https://")):
            raise CameraFrameError("camera dashboard URL is not an http(s) URL")

        try:
            response = await self._client_or_create().get(
                f"{self._url}/api/frame",
                params={"cam": cam_id, "w": FRAME_WIDTH, "h": FRAME_HEIGHT},
                timeout=FRAME_TIMEOUT_S,
                auth=self._auth,
            )
        except (httpx.HTTPError, httpx.InvalidURL) as exc:
            logger.debug(
                "camera %s still failed: %s", cam_id, type(exc).__name__
            )
            raise CameraFrameError("camera still fetch failed") from None

        if response.status_code != 200:
            logger.debug(
                "camera %s still returned status %d", cam_id, response.status_code
            )
            raise CameraFrameError("camera still fetch failed")

        body = response.content
        if len(body) < 2 or body[0] != 0xFF or body[1] != 0xD8:
            logger.debug("camera %s still is not a JPEG", cam_id)
            raise CameraFrameError("camera still is not a JPEG")
        return body

    def _store(self, cam_id: str, jpeg: bytes) -> None:
        """Keep the newest still; the sequence and age reach the next publish."""

        now = self._clock.now()
        previous = self._frames.get(cam_id)
        seq = 1 if previous is None else previous.seq + 1
        self._frames[cam_id] = StoredFrame(jpeg=jpeg, seq=seq, stored_at=now)
        # Publishing while the overview is known bad would mark the section
        # live again; the next successful overview publishes the new sequence.
        if self._last_ok:
            self._publish(now)

    def _publish(self, now: float | Clock) -> CamerasSection:
        section = self._section(now)
        self._cache.publish(section, clock_for_publish(now, self._clock))
        return section

    def _section(self, now: float | Clock) -> CamerasSection:
        current = _seconds(now)
        items: list[Camera] = []
        for info in self._infos:
            frame = self._frames.get(info.id)
            items.append(
                Camera(
                    id=fit_text(info.id, MAX_CAMERA_ID_BYTES),
                    name=fit_text(info.name, MAX_NAME_BYTES),
                    online=info.online,
                    recording=info.recording,
                    frame_seq=0 if frame is None else frame.seq,
                    frame_age_s=(
                        None
                        if frame is None
                        else max(0, int(round(current - frame.stored_at)))
                    ),
                )
            )
        return CamerasSection(items=items)

    def _drop_missing_frames(self) -> None:
        """Forget stills of cameras a successful overview no longer lists."""

        keep = self._known_ids()
        for cam_id in [cam_id for cam_id in self._frames if cam_id not in keep]:
            del self._frames[cam_id]


class CameraPoller:
    """The fixed 15 s overview loop; the 20 s TTL backstops a silent source."""

    def __init__(
        self,
        source: CameraSource,
        interval_s: float = CAMERA_POLL_INTERVAL_S,
        clock: Clock | None = None,
        sleep: Callable[[float], Awaitable[None]] | None = None,
    ) -> None:
        self._source = source
        self._interval_s = interval_s
        self._clock = clock or StateClock(lambda: app_state.clock)
        self._sleep = sleep or asyncio.sleep

    async def poll_once(self) -> bool:
        await self._source.poll_overview(self._clock.now())
        return self._source.last_poll_ok

    async def run(self) -> None:
        while True:
            try:
                await self.poll_once()
            except asyncio.CancelledError:
                raise
            except Exception as exc:  # noqa: BLE001 - the loop must survive a bug
                logger.warning(
                    "camera overview loop error: %s", type(exc).__name__
                )
            await self._sleep(self._interval_s)


class CameraPrefetcher:
    """The 15 s prefetch loop; ``prefetch_once`` itself is gated by the tab."""

    def __init__(
        self,
        source: CameraSource,
        interval_s: float = PREFETCH_INTERVAL_S,
        sleep: Callable[[float], Awaitable[None]] | None = None,
    ) -> None:
        self._source = source
        self._interval_s = interval_s
        self._sleep = sleep or asyncio.sleep

    async def run(self) -> None:
        while True:
            try:
                await self._source.prefetch_once()
            except asyncio.CancelledError:
                raise
            except Exception as exc:  # noqa: BLE001 - the loop must survive a bug
                logger.warning("camera prefetch loop error: %s", type(exc).__name__)
            await self._sleep(self._interval_s)


camera_source = CameraSource()

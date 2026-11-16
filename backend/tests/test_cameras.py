"""The cameras section, the tab-gated still prefetch and the frame proxy.

The cam-dashboard's overview is a real-shaped body; ``MockTransport`` serves
it and the JPEG, so no test reaches the network: the source under test is the
only thing that talks HTTP. The still is a real 368x154 JPEG (567 bytes of a
flat frame), which lets the proxy test prove the bytes pass through untouched.
"""

import asyncio
import base64
import json
import logging
import pathlib
import threading

import httpx
import jsonschema
import pytest
from fastapi.testclient import TestClient

import app.routes.cameras as cameras_route
from app.cache import SectionCache
from app.clock import FakeClock
from app.main import app
from app.sources.cameras import (
    CAMERA_POLL_INTERVAL_S,
    FRAME_HEIGHT,
    FRAME_TIMEOUT_S,
    FRAME_WIDTH,
    OVERVIEW_TIMEOUT_S,
    PREFETCH_INTERVAL_S,
    PREFETCH_TIMEOUT_S,
    CameraFrameError,
    CameraPoller,
    CameraPrefetcher,
    CameraSource,
    UnknownCamera,
    camera_configured,
    cameras_from_overview,
)
from app.state import CAMERAS_TTL_S, MAX_CAMERAS, app_state
from app.tab import TAB_FRESH_S, TabState, tab_state

FIXTURE = pathlib.Path(__file__).parent / "fixtures" / "cameras.json"
ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"

CAM_URL = "http://cam-dashboard.test:8099"
USER = "panel"
PASSWORD = "cam-panel-secret"
SEEN_SECRETS = (USER, PASSWORD, "Basic ")

AUTH = {"Authorization": "Bearer test-token"}

# A real 368x154 JPEG of a flat colour, produced once with ffmpeg. The proxy
# never decodes, so this tiny still proves byte-for-byte pass-through while
# still carrying the real SOF dimensions.
FRAME_JPEG = base64.b64decode(
    "/9j/4AAQSkZJRgABAgAAAQABAAD//gAPTGF2YzYzLjEuMTAyAP/bAEMACD4+ST5JVVVVVV"
    "VVZF1kaGhoZGRkZGhoaHBwcIODg3BwcGhocHB8fIODj5OPh4eDh5OTm5uburqystnZ4P//"
    "///EAEwAAQEAAAAAAAAAAAAAAAAAAAAGAQEBAAAAAAAAAAAAAAAAAAAABBABAAAAAAAAAA"
    "AAAAAAAAAAABEBAAAAAAAAAAAAAAAAAAAAAP/AABEIAJoBcAMBIgACEQADEQD/2gAMAwEA"
    "AhEDEQA/AIABWkAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAf//Z"
)


def payload() -> dict:
    return json.loads(FIXTURE.read_text())


TWO_ONLINE = {
    "cameras": [
        {
            "id": "cam-01",
            "name": "Front door",
            "online": True,
            "recording": {"active": True},
        },
        {
            "id": "hik-01",
            "name": "Driveway",
            "online": True,
            "recording": {"active": False},
        },
    ]
}


class Config:
    """The three camera settings the source reads, without loading Settings."""

    def __init__(
        self, url: str = CAM_URL, user: str = USER, password: str = PASSWORD
    ) -> None:
        self.cam_url = url
        self.cam_user = user
        self.cam_password = password


def jpeg_size(data: bytes) -> tuple[int, int]:
    """Width and height from the JPEG SOF marker."""

    index = 2
    while index + 9 <= len(data):
        if data[index] != 0xFF:
            index += 1
            continue
        marker = data[index + 1]
        if marker in (0xC0, 0xC1, 0xC2, 0xC3):
            height = int.from_bytes(data[index + 5 : index + 7], "big")
            width = int.from_bytes(data[index + 7 : index + 9], "big")
            return width, height
        if marker in (0xD8, 0xD9) or 0xD0 <= marker <= 0xD7:
            index += 2
            continue
        index += 2 + int.from_bytes(data[index + 2 : index + 4], "big")
    raise AssertionError("no SOF marker in the JPEG fixture")


def dashboard_handler(seen: list[httpx.Request] | None = None, **overrides):
    """Serve the overview and the still; ``overrides`` scripts failures."""

    state = {
        "overview_status": 200,
        "overview": payload(),
        "frame_status": 200,
        "frame": FRAME_JPEG,
    }
    state.update(overrides)

    def handler(request: httpx.Request) -> httpx.Response:
        if seen is not None:
            seen.append(request)
        if request.url.path == "/api/overview":
            status = state["overview_status"]
            if status != 200:
                return httpx.Response(status)
            return httpx.Response(200, json=state["overview"])
        if request.url.path == "/api/frame":
            return httpx.Response(
                state["frame_status"],
                content=state["frame"],
                headers={"content-type": "image/jpeg"},
            )
        return httpx.Response(404)

    return handler


def make_source(
    handler,
    clock,
    cache: SectionCache | None = None,
    *,
    url: str = CAM_URL,
    config: Config | None = None,
    client: httpx.AsyncClient | None = None,
    **kwargs,
) -> CameraSource:
    if client is None:
        client = httpx.AsyncClient(transport=httpx.MockTransport(handler))
    return CameraSource(
        cache=cache if cache is not None else SectionCache(
            ttl_s=CAMERAS_TTL_S, clock=clock
        ),
        clock=clock,
        url=url,
        config=config if config is not None else Config(),
        client=client,
        **kwargs,
    )


def item(cache: SectionCache, clock: FakeClock, cam_id: str):
    section = cache.view(clock).value
    assert section is not None
    return next(camera for camera in section.items if camera.id == cam_id)


def _decode_auth(request: httpx.Request) -> str:
    scheme, _, token = request.headers["authorization"].partition(" ")
    assert scheme == "Basic"
    return base64.b64decode(token).decode()


@pytest.fixture(autouse=True)
def _fresh_tab():
    """The tab is process-wide; no test may inherit another one's hint."""

    tab_state.reset()
    yield
    tab_state.reset()


@pytest.fixture
def clock() -> FakeClock:
    return FakeClock(1000.0)


@pytest.fixture
def cache(clock) -> SectionCache:
    return SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock)


class _CountingCameraSource(CameraSource):
    """Counts the stills ``prefetch_once`` would fetch; no frame goes on the wire."""

    def __init__(self, *args, **kwargs) -> None:
        super().__init__(*args, **kwargs)
        self.calls = 0

    async def _fetch_jpeg(self, cam_id: str) -> bytes:
        self.calls += 1
        return FRAME_JPEG


@pytest.fixture
def fake_camera_source(clock) -> _CountingCameraSource:
    source = _CountingCameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(
            transport=httpx.MockTransport(dashboard_handler(overview=TWO_ONLINE))
        ),
    )
    asyncio.run(source.poll_overview(clock))
    return source


# ---------------------------------------------------------------------------
# Overview parsing and publication
# ---------------------------------------------------------------------------


def test_the_overview_uses_the_configured_url_and_basic_auth(clock, cache):
    seen: list[httpx.Request] = []
    source = make_source(dashboard_handler(seen), clock, cache)

    asyncio.run(source.poll_overview(clock))

    assert len(seen) == 1
    assert seen[0].method == "GET"
    assert str(seen[0].url) == f"{CAM_URL}/api/overview"
    assert _decode_auth(seen[0]) == f"{USER}:{PASSWORD}"
    assert PASSWORD not in str(seen[0].url)


def test_the_overview_publishes_both_cameras(clock, cache):
    source = make_source(dashboard_handler(), clock, cache)

    section = asyncio.run(source.poll_overview(clock))

    assert [camera.id for camera in section.items] == ["cam-01", "hik-01"]
    front, driveway = section.items
    assert front.name == "Front door"
    assert front.online is True
    assert front.recording is True
    assert front.frame_seq == 0
    assert front.frame_age_s is None
    assert driveway.name == "Driveway"
    assert driveway.online is False
    assert driveway.recording is False

    view = cache.view(clock)
    assert view.value == section
    assert view.valid is True
    assert view.online is True
    assert view.age_s == 0
    assert cache.rev == 1


def test_at_most_six_cameras_are_kept(clock, cache):
    many = {
        "cameras": [
            {
                "id": f"cam-{index:02d}",
                "name": f"Camera {index}",
                "online": True,
                "recording": {"active": False},
            }
            for index in range(8)
        ]
    }
    source = make_source(dashboard_handler(overview=many), clock, cache)

    section = asyncio.run(source.poll_overview(clock))

    assert MAX_CAMERAS == 6
    assert [camera.id for camera in section.items] == [
        f"cam-{index:02d}" for index in range(6)
    ]


def test_a_missing_name_falls_back_to_the_id(clock, cache):
    body = {
        "cameras": [
            {"id": "cam-01", "online": True, "recording": {"active": False}},
        ]
    }
    source = make_source(dashboard_handler(overview=body), clock, cache)

    section = asyncio.run(source.poll_overview(clock))

    assert section.items[0].name == "cam-01"


def test_an_empty_overview_is_valid_and_clears_the_list(clock, cache):
    source = make_source(dashboard_handler(), clock, cache)
    asyncio.run(source.poll_overview(clock))
    asyncio.run(source.frame("cam-01"))

    empty = make_source(dashboard_handler(overview={"cameras": []}), clock, cache)
    section = asyncio.run(empty.poll_overview(clock))

    assert section.items == []
    assert cache.view(clock).valid is True
    assert cache.view(clock).online is True
    with pytest.raises(UnknownCamera):
        asyncio.run(empty.frame("cam-01"))


def test_an_unusable_overview_is_a_failed_poll(clock, cache):
    for handler in (
        lambda request: httpx.Response(200, text="not json"),
        lambda request: httpx.Response(200, json={"cameras": "nope"}),
        lambda request: httpx.Response(200, json=[1, 2, 3]),
        lambda request: httpx.Response(500, json=payload()),
    ):
        source = make_source(
            handler, clock, SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock)
        )
        section = asyncio.run(source.poll_overview(clock))

        assert section.items == []
        assert source.last_poll_ok is False
        assert source.cache.view(clock).online is False


def test_a_failed_overview_keeps_the_last_cameras_and_frames(clock, cache):
    mode = {"overview_status": 200}
    source = make_source(
        lambda request: (
            httpx.Response(mode["overview_status"], json=payload())
            if request.url.path == "/api/overview"
            else httpx.Response(
                200, content=FRAME_JPEG, headers={"content-type": "image/jpeg"}
            )
        ),
        clock,
        cache,
    )
    first = asyncio.run(source.poll_overview(clock))
    asyncio.run(source.frame("cam-01"))
    assert item(cache, clock, "cam-01").frame_seq == 1

    mode["overview_status"] = 500
    clock.advance(15)
    second = asyncio.run(source.poll_overview(clock))

    assert [
        (camera.id, camera.name, camera.online, camera.recording)
        for camera in second.items
    ] == [
        (camera.id, camera.name, camera.online, camera.recording)
        for camera in first.items
    ]
    assert second.items[0].frame_seq == 1
    view = cache.view(clock)
    assert view.value is not None
    assert view.value.items[0].frame_seq == 1
    assert view.valid is True
    assert view.online is False
    assert view.age_s == 15
    # The whitelist survives the failure: the still may still be fetched.
    assert asyncio.run(source.frame("cam-01")) == FRAME_JPEG


def test_a_scheme_less_url_is_a_failed_poll_without_a_request(clock, cache):
    def handler(request: httpx.Request) -> httpx.Response:
        raise AssertionError("a scheme-less URL must not be requested")

    source = make_source(handler, clock, cache, url="cam-dashboard.test:8099")

    section = asyncio.run(source.poll_overview(clock))

    assert section.items == []
    assert source.last_poll_ok is False
    assert cache.view(clock).online is False


def test_no_credentials_reach_the_logs_on_overview_failure(clock, cache, caplog):
    def handler(request: httpx.Request) -> httpx.Response:
        raise httpx.ConnectError("refused", request=request)

    source = make_source(handler, clock, cache)

    with caplog.at_level(logging.WARNING, logger="app.sources.cameras"):
        asyncio.run(source.poll_overview(clock))

    assert "overview failed" in caplog.text
    for secret in (USER, PASSWORD):
        assert secret not in caplog.text


def test_cameras_configured_requires_a_url():
    assert camera_configured(Config(CAM_URL)) is True
    assert camera_configured(Config("")) is False
    assert camera_configured(Config("   ")) is False


def test_the_overview_parser_rejects_an_unusable_body():
    assert cameras_from_overview(None) is None
    assert cameras_from_overview([]) is None
    assert cameras_from_overview({}) is None
    assert cameras_from_overview({"cameras": []}) == []
    parsed = cameras_from_overview(payload())
    assert parsed is not None
    assert [camera.id for camera in parsed] == ["cam-01", "hik-01"]


# ---------------------------------------------------------------------------
# The still: fetching, storing and frame_seq
# ---------------------------------------------------------------------------


def test_frame_requests_the_dashboard_size_and_returns_the_jpeg(clock, cache):
    seen: list[httpx.Request] = []
    source = make_source(dashboard_handler(seen), clock, cache)
    asyncio.run(source.poll_overview(clock))
    seen.clear()

    jpeg = asyncio.run(source.frame("cam-01"))

    assert jpeg == FRAME_JPEG
    assert jpeg_size(jpeg) == (FRAME_WIDTH, FRAME_HEIGHT)
    assert len(seen) == 1
    assert seen[0].url.path == "/api/frame"
    query = seen[0].url.query.decode()
    assert "w=368&h=154" in query
    assert "cam=cam-01" in query
    assert _decode_auth(seen[0]) == f"{USER}:{PASSWORD}"


def test_frame_is_whitelisted_by_the_cached_overview(clock, cache):
    seen: list[httpx.Request] = []
    source = make_source(dashboard_handler(seen), clock, cache)

    with pytest.raises(UnknownCamera):
        asyncio.run(source.frame("cam-01"))
    assert seen == []

    asyncio.run(source.poll_overview(clock))
    with pytest.raises(UnknownCamera):
        asyncio.run(source.frame("unknown"))
    assert [request.url.path for request in seen] == ["/api/overview"]


def test_frame_seq_increments_only_when_a_new_jpeg_is_stored(clock, cache):
    mode = {"frame_status": 200}
    source = make_source(
        lambda request: (
            httpx.Response(200, json=payload())
            if request.url.path == "/api/overview"
            else httpx.Response(
                mode["frame_status"],
                content=FRAME_JPEG,
                headers={"content-type": "image/jpeg"},
            )
        ),
        clock,
        cache,
    )
    asyncio.run(source.poll_overview(clock))
    assert item(cache, clock, "cam-01").frame_seq == 0
    assert item(cache, clock, "cam-01").frame_age_s is None

    asyncio.run(source.frame("cam-01"))
    stored = item(cache, clock, "cam-01")
    assert stored.frame_seq == 1
    assert stored.frame_age_s == 0

    mode["frame_status"] = 500
    with pytest.raises(CameraFrameError):
        asyncio.run(source.frame("cam-01"))
    assert item(cache, clock, "cam-01").frame_seq == 1

    mode["frame_status"] = 200
    asyncio.run(source.frame("cam-01"))
    assert item(cache, clock, "cam-01").frame_seq == 2


def test_frame_age_is_seconds_since_the_store(clock, cache):
    source = make_source(dashboard_handler(), clock, cache)
    asyncio.run(source.poll_overview(clock))
    asyncio.run(source.frame("cam-01"))

    clock.advance(7)
    asyncio.run(source.poll_overview(clock))
    aged = item(cache, clock, "cam-01")
    assert aged.frame_seq == 1
    assert aged.frame_age_s == 7

    clock.advance(3)
    asyncio.run(source.frame("cam-01"))
    fresh = item(cache, clock, "cam-01")
    assert fresh.frame_seq == 2
    assert fresh.frame_age_s == 0


def test_a_non_jpeg_reply_is_not_stored(clock, cache):
    mode = {"frame_body": FRAME_JPEG}
    source = make_source(
        lambda request: (
            httpx.Response(200, json=payload())
            if request.url.path == "/api/overview"
            else httpx.Response(
                200, content=mode["frame_body"], headers={"content-type": "image/jpeg"}
            )
        ),
        clock,
        cache,
    )
    asyncio.run(source.poll_overview(clock))
    asyncio.run(source.frame("cam-01"))
    assert item(cache, clock, "cam-01").frame_seq == 1

    mode["frame_body"] = b"<html>not a still</html>"
    with pytest.raises(CameraFrameError):
        asyncio.run(source.frame("cam-01"))
    assert item(cache, clock, "cam-01").frame_seq == 1


# ---------------------------------------------------------------------------
# The tab-gated prefetch
# ---------------------------------------------------------------------------


def test_prefetch_runs_only_for_cameras_tab(fake_camera_source):
    tab_state.set("dashboard")
    asyncio.run(fake_camera_source.prefetch_once())
    assert fake_camera_source.calls == 0

    tab_state.set("cameras")
    asyncio.run(fake_camera_source.prefetch_once())
    assert fake_camera_source.calls == 2


def test_the_cameras_hint_expires_after_sixty_seconds(clock):
    tab = TabState(clock=clock)
    assert tab.last_tab == "dashboard"
    assert tab.on_cameras is False

    assert tab.set("cameras") is True
    assert tab.on_cameras is True
    clock.advance(TAB_FRESH_S)
    assert tab.on_cameras is True

    clock.advance(1)
    assert tab.on_cameras is False
    assert tab.last_tab == "cameras"  # the property still reports the last hint

    assert tab.set("cameras") is True
    assert tab.on_cameras is True


def test_a_stale_cameras_hint_does_not_prefetch(clock):
    tab = TabState(clock=clock)
    source = _CountingCameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(
            transport=httpx.MockTransport(dashboard_handler(overview=TWO_ONLINE))
        ),
        tab=tab,
    )
    asyncio.run(source.poll_overview(clock))
    tab.set("cameras")
    asyncio.run(source.prefetch_once())
    assert source.calls == 2  # a fresh hint fetches

    clock.advance(TAB_FRESH_S + 1)
    asyncio.run(source.prefetch_once())
    assert source.calls == 2  # a stale hint does not


def test_a_failed_overview_stops_the_prefetch(clock):
    mode = {"overview_status": 200}

    def handler(request: httpx.Request) -> httpx.Response:
        assert request.url.path == "/api/overview"
        return httpx.Response(mode["overview_status"], json=payload())

    source = _CountingCameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(transport=httpx.MockTransport(handler)),
    )
    asyncio.run(source.poll_overview(clock))
    tab_state.set("cameras")
    asyncio.run(source.prefetch_once())
    assert source.calls == 1

    mode["overview_status"] = 500
    asyncio.run(source.poll_overview(clock))
    asyncio.run(source.prefetch_once())
    assert source.calls == 1  # no ffmpeg grabs against a failing dashboard

    mode["overview_status"] = 200
    asyncio.run(source.poll_overview(clock))
    asyncio.run(source.prefetch_once())
    assert source.calls == 2  # a recovered overview resumes the prefetch


def test_prefetch_skips_offline_cameras(clock):
    source = _CountingCameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(
            transport=httpx.MockTransport(dashboard_handler())
        ),
    )
    asyncio.run(source.poll_overview(clock))
    tab_state.set("cameras")

    asyncio.run(source.prefetch_once())

    assert source.calls == 1


def test_prefetch_without_an_overview_does_nothing(clock):
    source = _CountingCameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(
            transport=httpx.MockTransport(dashboard_handler())
        ),
    )
    tab_state.set("cameras")

    asyncio.run(source.prefetch_once())

    assert source.calls == 0


def test_a_prefetch_timeout_keeps_the_previous_frame_and_does_not_raise(clock):
    mode = {"hang": False}

    async def handler(request: httpx.Request) -> httpx.Response:
        if request.url.path == "/api/overview":
            return httpx.Response(200, json=payload())
        if mode["hang"]:
            await asyncio.sleep(30)
        return httpx.Response(
            200, content=FRAME_JPEG, headers={"content-type": "image/jpeg"}
        )

    source = CameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(transport=httpx.MockTransport(handler)),
        prefetch_timeout_s=0.05,
    )
    asyncio.run(source.poll_overview(clock))
    tab_state.set("cameras")
    asyncio.run(source.prefetch_once())
    assert item(source.cache, clock, "cam-01").frame_seq == 1

    mode["hang"] = True
    asyncio.run(source.prefetch_once())  # returns instead of hanging

    assert item(source.cache, clock, "cam-01").frame_seq == 1


def test_a_timed_out_camera_does_not_stop_the_other(clock):
    async def handler(request: httpx.Request) -> httpx.Response:
        if request.url.path == "/api/overview":
            return httpx.Response(200, json=TWO_ONLINE)
        if request.url.params.get("cam") == "cam-01":
            await asyncio.sleep(30)
        return httpx.Response(
            200, content=FRAME_JPEG, headers={"content-type": "image/jpeg"}
        )

    source = CameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(transport=httpx.MockTransport(handler)),
        prefetch_timeout_s=0.05,
    )
    asyncio.run(source.poll_overview(clock))
    tab_state.set("cameras")

    asyncio.run(source.prefetch_once())

    assert item(source.cache, clock, "cam-01").frame_seq == 0
    assert item(source.cache, clock, "hik-01").frame_seq == 1


def test_a_prefetch_failure_keeps_the_previous_frame(clock):
    mode = {"frame_status": 200}

    def handler(request: httpx.Request) -> httpx.Response:
        if request.url.path == "/api/overview":
            return httpx.Response(200, json=payload())
        return httpx.Response(
            mode["frame_status"],
            content=FRAME_JPEG,
            headers={"content-type": "image/jpeg"},
        )

    source = CameraSource(
        cache=SectionCache(ttl_s=CAMERAS_TTL_S, clock=clock),
        clock=clock,
        url=CAM_URL,
        config=Config(),
        client=httpx.AsyncClient(transport=httpx.MockTransport(handler)),
    )
    asyncio.run(source.poll_overview(clock))
    tab_state.set("cameras")
    asyncio.run(source.prefetch_once())
    assert item(source.cache, clock, "cam-01").frame_seq == 1

    mode["frame_status"] = 503
    asyncio.run(source.prefetch_once())

    assert item(source.cache, clock, "cam-01").frame_seq == 1


def test_the_intervals_timeout_and_still_size_are_pinned():
    assert CAMERA_POLL_INTERVAL_S == 15.0
    assert PREFETCH_INTERVAL_S == 15.0
    assert PREFETCH_TIMEOUT_S == 6.0
    assert FRAME_TIMEOUT_S == 6.0
    assert OVERVIEW_TIMEOUT_S == 8.0
    assert (FRAME_WIDTH, FRAME_HEIGHT) == (368, 154)
    assert jpeg_size(FRAME_JPEG) == (368, 154)


class _FakeOverviewSource:
    last_poll_ok = True

    def __init__(self) -> None:
        self.polls = 0

    async def poll_overview(self, now) -> None:
        self.polls += 1


def _run_loop_until_two_sleeps(factory):
    delays: list[float] = []

    async def sleep(seconds: float) -> None:
        delays.append(seconds)
        if len(delays) == 2:
            raise asyncio.CancelledError

    loop = factory(sleep)

    async def go() -> None:
        try:
            await loop.run()
        except asyncio.CancelledError:
            pass

    asyncio.run(go())
    return delays


def test_the_overview_poller_ticks_every_fifteen_seconds():
    source = _FakeOverviewSource()
    delays = _run_loop_until_two_sleeps(
        lambda sleep: CameraPoller(source, sleep=sleep)
    )

    assert delays == [CAMERA_POLL_INTERVAL_S, CAMERA_POLL_INTERVAL_S]
    assert source.polls == 2


def test_the_prefetcher_ticks_every_fifteen_seconds():
    class _FakePrefetchSource:
        def __init__(self) -> None:
            self.calls = 0

        async def prefetch_once(self) -> None:
            self.calls += 1

    source = _FakePrefetchSource()
    delays = _run_loop_until_two_sleeps(
        lambda sleep: CameraPrefetcher(source, sleep=sleep)
    )

    assert delays == [PREFETCH_INTERVAL_S, PREFETCH_INTERVAL_S]
    assert source.calls == 2


# ---------------------------------------------------------------------------
# The frame proxy route
# ---------------------------------------------------------------------------


def _mounted_source(handler) -> CameraSource:
    """A source on the app-state cache and clock, as the route sees it."""

    source = make_source(handler, app_state.clock, cache=app_state.cameras)
    asyncio.run(source.poll_overview(app_state.clock))
    return source


def test_the_frame_route_returns_the_still_with_http_headers(monkeypatch):
    source = _mounted_source(dashboard_handler())
    monkeypatch.setattr(cameras_route, "camera_source", source)

    response = TestClient(app).get(
        "/api/v1/cameras/cam-01/frame.jpg", headers=AUTH
    )

    assert response.status_code == 200
    assert response.headers["content-type"] == "image/jpeg"
    assert int(response.headers["content-length"]) == len(FRAME_JPEG)
    assert response.headers["cache-control"] == "no-store"
    assert response.content == FRAME_JPEG
    assert jpeg_size(response.content) == (368, 154)


def test_the_frame_route_publishes_the_new_frame_seq(monkeypatch):
    source = _mounted_source(dashboard_handler())
    monkeypatch.setattr(cameras_route, "camera_source", source)
    client = TestClient(app)

    assert client.get(
        "/api/v1/cameras/cam-01/frame.jpg", headers=AUTH
    ).status_code == 200

    body = client.get("/api/v1/state", headers=AUTH).json()
    cameras = body["cameras"]
    assert [camera["id"] for camera in cameras["items"]] == ["cam-01", "hik-01"]
    assert cameras["online"] is True
    assert cameras["age_s"] <= 1
    front, driveway = cameras["items"]
    assert front["frame_seq"] == 1
    assert front["frame_age_s"] <= 1
    assert driveway["frame_seq"] == 0
    assert driveway["frame_age_s"] is None
    assert cameras["rev"] == app_state.cameras.rev == 2
    jsonschema.validate(
        body, json.loads((ROOT / "panel-state.v1.schema.json").read_text())
    )


def test_the_frame_route_404s_an_unknown_camera(monkeypatch):
    seen: list[httpx.Request] = []
    source = _mounted_source(dashboard_handler(seen))
    monkeypatch.setattr(cameras_route, "camera_source", source)
    seen.clear()

    response = TestClient(app).get(
        "/api/v1/cameras/unknown/frame.jpg", headers=AUTH
    )

    assert response.status_code == 404
    assert response.json()["ok"] is False
    assert response.json()["error"]["code"] == "unknown_camera"
    assert seen == []


def test_the_frame_route_502s_an_upstream_failure_without_credentials(
    monkeypatch, caplog
):
    mode = {"frame_status": 200}
    seen: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        seen.append(request)
        if request.url.path == "/api/overview":
            return httpx.Response(200, json=payload())
        return httpx.Response(mode["frame_status"])

    source = _mounted_source(handler)
    monkeypatch.setattr(cameras_route, "camera_source", source)
    mode["frame_status"] = 500

    with caplog.at_level(logging.DEBUG, logger="app.sources.cameras"):
        response = TestClient(app).get(
            "/api/v1/cameras/cam-01/frame.jpg", headers=AUTH
        )

    assert response.status_code == 502
    assert response.json()["ok"] is False
    assert response.json()["error"]["code"] == "camera_unavailable"
    for secret in SEEN_SECRETS:
        assert secret not in response.text
        assert secret not in caplog.text


def test_the_frame_route_requires_the_token(monkeypatch):
    source = _mounted_source(dashboard_handler())
    monkeypatch.setattr(cameras_route, "camera_source", source)

    response = TestClient(app).get("/api/v1/cameras/cam-01/frame.jpg")

    assert response.status_code == 401


# ---------------------------------------------------------------------------
# Tab middleware and lifespan wiring
# ---------------------------------------------------------------------------


def test_the_tab_header_is_recorded_on_state_and_mac():
    client = TestClient(app)

    assert tab_state.last_tab == "dashboard"
    response = client.get(
        "/api/v1/state", headers={**AUTH, "X-Panel-Tab": "cameras"}
    )
    assert response.status_code == 200
    assert tab_state.last_tab == "cameras"

    response = client.get("/api/v1/mac", headers={**AUTH, "X-Panel-Tab": "mac"})
    assert response.status_code == 200
    assert tab_state.last_tab == "mac"

    for tab in ("dashboard", "devices", "ai"):
        client.get("/api/v1/state", headers={**AUTH, "X-Panel-Tab": tab})
        assert tab_state.last_tab == tab


def test_an_unknown_tab_or_another_route_does_not_move_the_tab():
    client = TestClient(app)
    tab_state.set("dashboard")

    assert client.get(
        "/api/v1/state", headers={**AUTH, "X-Panel-Tab": "not-a-tab"}
    ).status_code == 200
    assert tab_state.last_tab == "dashboard"

    assert client.get(
        "/healthz", headers={"X-Panel-Tab": "cameras"}
    ).status_code == 200
    assert tab_state.last_tab == "dashboard"


def test_an_unauthorized_request_does_not_move_the_tab():
    tab_state.set("dashboard")

    response = TestClient(app).get(
        "/api/v1/state", headers={"X-Panel-Tab": "cameras"}
    )

    assert response.status_code == 401
    assert tab_state.last_tab == "dashboard"


def test_lifespan_starts_the_camera_loops_with_a_cam_url(monkeypatch):
    import app.main as main

    monkeypatch.setattr(main, "camera_configured", lambda config: True)
    poller_started = threading.Event()
    prefetcher_started = threading.Event()

    class FakePoller:
        def __init__(self, source) -> None:
            pass

        async def run(self) -> None:
            poller_started.set()
            await asyncio.Event().wait()

    class FakePrefetcher:
        def __init__(self, source) -> None:
            pass

        async def run(self) -> None:
            prefetcher_started.set()
            await asyncio.Event().wait()

    monkeypatch.setattr(main, "CameraPoller", FakePoller)
    monkeypatch.setattr(main, "CameraPrefetcher", FakePrefetcher)

    with TestClient(main.app) as client:
        assert poller_started.wait(1.0)
        assert prefetcher_started.wait(1.0)
        assert client.get("/healthz").status_code == 200


def test_lifespan_starts_no_camera_loop_without_a_cam_url(monkeypatch):
    import app.main as main

    monkeypatch.setattr(main, "camera_configured", lambda config: False)
    monkeypatch.setattr(main.settings, "cam_url", "")

    def must_not_start(*args, **kwargs):
        raise AssertionError("a camera loop started without a CAM_URL")

    monkeypatch.setattr(main, "CameraPoller", must_not_start)
    monkeypatch.setattr(main, "CameraPrefetcher", must_not_start)

    with TestClient(main.app) as client:
        assert client.get("/healthz").status_code == 200

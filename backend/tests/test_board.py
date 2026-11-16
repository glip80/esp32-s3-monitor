"""Board health and the OTA proxy, against a fake board over ``MockTransport``.

No test opens a socket: the fake board is the only upstream, and it answers
``/api/metrics`` and ``/update`` the way the companion firmware serves them.
The reboot tests drive a ``FakeClock`` from the injected sleep, so the 60 s
rollback window costs no real time.
"""

import asyncio
import json
import logging
import threading

import httpx
import pytest
from fastapi.testclient import TestClient

import app.routes.device as device_route
from app.clock import FakeClock
from app.main import app
from app.settings import Settings
from app.sources.board import (
    BOARD_POLL_INTERVAL_S,
    MAX_OTA_BYTES,
    BoardPoller,
    BoardRejected,
    BoardSource,
    BoardUnauthorized,
    BoardUnavailable,
    OtaResult,
    board_configured,
    board_from_payload,
)
from app.state import app_state

BASE = "https://192.168.68.123"
TOKEN = "panel-test-token"
CA = "/certs/ca.crt"
HEADERS = {"Authorization": "Bearer test-token"}
UNAUTHORIZED = {
    "ok": False,
    "error": {"code": "unauthorized", "message": "invalid token"},
}

# A 1 MiB image: the first byte is the ESP image magic, the rest is padding.
IMAGE = b"\xe9" + b"\x00" * (1024 * 1024 - 1)


class FakeBoard:
    """One in-memory board: metrics, token gate and the /update handler."""

    def __init__(
        self,
        *,
        version: str = "1.2.3",
        partition: str = "ota_0",
        uptime_s: int = 500,
        token: str = TOKEN,
        ota_token: str | None = None,
        reboot_to: str | None = None,
        ota_reset: bool = False,
        go_dark: bool = False,
    ) -> None:
        self.version = version
        self.partition = partition
        self.uptime_s = uptime_s
        self.token = token
        self.ota_token = ota_token if ota_token is not None else token
        self.reboot_to = reboot_to
        self.ota_reset = ota_reset
        self.go_dark = go_dark
        self.dark = False
        self.metrics_status = 200
        self.metrics_text: str | None = None
        self.ota_status = 200
        self.payload_overrides: dict = {}
        self.down_polls = 0
        self.down_after_upload = 2
        self.requests: list[httpx.Request] = []
        self.updates = 0
        self.upload_len: int | None = None
        self.upload_headers: httpx.Headers | None = None

    def metrics_body(self) -> dict:
        body = {
            "version": self.version,
            "partition": self.partition,
            "next_partition": "ota_1",
            "slot_kb": 4096,
            "ip": "192.168.68.123",
            "wifi": True,
            "uptime_s": self.uptime_s,
            "temperature_c": 41.5,
            "heap_free_kb": 182,
            "psram_free_kb": 4096,
            "rssi_dbm": -58,
            "remote": 0.0123,
            "remote_host": "alex-studio",
            "cam_valid": True,
            "cam_count": 2,
        }
        body.update(self.payload_overrides)
        return body

    def __call__(self, request: httpx.Request) -> httpx.Response:
        self.requests.append(request)

        if request.method == "GET" and request.url.path == "/api/metrics":
            if request.headers.get("X-Panel-Token") != self.token:
                return httpx.Response(401)
            if self.dark:
                raise httpx.ConnectError("board dark", request=request)
            if self.down_polls > 0:
                self.down_polls -= 1
                raise httpx.ConnectError("board rebooting", request=request)
            if self.metrics_text is not None:
                return httpx.Response(self.metrics_status, text=self.metrics_text)
            return httpx.Response(self.metrics_status, json=self.metrics_body())

        if request.method == "POST" and request.url.path == "/update":
            if request.headers.get("X-Panel-Token") != self.ota_token:
                return httpx.Response(401)
            if self.ota_status != 200:
                return httpx.Response(self.ota_status)
            self.updates += 1
            self.upload_len = len(request.content)
            self.upload_headers = request.headers
            if self.go_dark:
                self.dark = True
            if self.reboot_to is not None:
                # The new slot answers only once the board has rebooted.
                self.version = self.reboot_to
            self.down_polls = self.down_after_upload
            if self.ota_reset:
                # The board reset the socket after writing the image.
                raise httpx.ReadError("connection reset by peer", request=request)
            return httpx.Response(200, text="ok")

        return httpx.Response(404)


@pytest.fixture
def clock() -> FakeClock:
    return FakeClock(1000.0)


def make_source(handler, clock: FakeClock, *, token: str = TOKEN) -> BoardSource:
    client = httpx.AsyncClient(transport=httpx.MockTransport(handler), base_url=BASE)
    return BoardSource(
        clock=clock,
        base_url=BASE,
        token=token,
        ca_certfile=CA,
        client=client,
    )


def make_ota_source(
    board: FakeBoard, clock: FakeClock, *, token: str = TOKEN
) -> BoardSource:
    """An OTA source whose sleep advances the fake clock by the asked amount."""

    async def sleep(seconds: float) -> None:
        clock.advance(seconds)

    client = httpx.AsyncClient(transport=httpx.MockTransport(board), base_url=BASE)
    return BoardSource(
        clock=clock,
        base_url=BASE,
        token=token,
        ca_certfile=CA,
        client=client,
        sleep=sleep,
    )


# ---------------------------------------------------------------------------
# Metrics
# ---------------------------------------------------------------------------


def test_poll_is_https_with_the_configured_ca(monkeypatch):
    import app.sources.board as board_module

    real_client = httpx.AsyncClient
    captured: dict = {}
    seen: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        seen.append(request)
        return httpx.Response(200, json=FakeBoard().metrics_body())

    def factory(**kwargs):
        captured.update(kwargs)
        kwargs.pop("verify", None)
        return real_client(transport=httpx.MockTransport(handler), **kwargs)

    monkeypatch.setattr(board_module.httpx, "AsyncClient", factory)

    source = BoardSource(
        clock=FakeClock(1000.0), base_url=BASE, token=TOKEN, ca_certfile=CA
    )

    async def go() -> None:
        await source.poll(1000.0)
        await source.aclose()

    asyncio.run(go())

    assert captured["base_url"] == BASE
    assert captured["verify"] == CA
    assert seen[0].url.scheme == "https"
    assert seen[0].url.path == "/api/metrics"
    assert seen[0].headers["X-Panel-Token"] == TOKEN


def test_a_200_updates_every_device_field(clock):
    board = FakeBoard()
    source = make_source(board, clock)

    status = asyncio.run(source.poll(clock))

    assert status.online is True
    assert status.version == "1.2.3"
    assert status.partition == "ota_0"
    assert status.ip == "192.168.68.123"
    assert status.heap_free_kb == 182
    assert status.psram_free_kb == 4096
    assert status.rssi_dbm == -58
    assert status.uptime_s == 500
    assert status.age_s == 0
    assert source.status(clock) == status
    assert source.last_poll_ok is True
    json.dumps(status.model_dump(mode="json"), allow_nan=False)


def test_null_metrics_stay_none_instead_of_zero(clock):
    board = FakeBoard()
    board.payload_overrides = {
        "heap_free_kb": None,
        "psram_free_kb": None,
        "rssi_dbm": None,
    }

    status = asyncio.run(make_source(board, clock).poll(clock))

    assert status.online is True
    assert status.heap_free_kb is None
    assert status.psram_free_kb is None
    assert status.rssi_dbm is None


def test_a_failure_keeps_the_last_status_with_online_false(clock):
    board = FakeBoard()
    source = make_source(board, clock)
    first = asyncio.run(source.poll(clock))
    clock.advance(5)
    board.metrics_status = 500

    second = asyncio.run(source.poll(clock))

    assert second.online is False
    assert second.version == first.version
    assert second.partition == first.partition
    assert second.age_s == 5
    assert source.status(clock) == second
    assert source.last_poll_ok is False


def test_the_device_goes_stale_after_fifteen_seconds_without_a_poll(clock):
    board = FakeBoard()
    source = make_source(board, clock)
    asyncio.run(source.poll(clock))

    clock.advance(15)
    assert source.status(clock).online is True
    clock.advance(1)
    assert source.status(clock).online is False
    assert source.status(clock).version == "1.2.3"


def test_a_never_seen_board_is_offline_with_no_age(clock):
    board = FakeBoard()
    board.dark = True
    source = make_source(board, clock)

    status = asyncio.run(source.poll(clock))

    assert status.online is False
    assert status.version == ""
    assert status.age_s is None
    assert source.status(clock).online is False


def test_an_invalid_metrics_body_is_a_failed_poll(clock):
    source = make_source(lambda request: httpx.Response(200, text="not json"), clock)
    status = asyncio.run(source.poll(clock))

    assert status.online is False
    assert status.version == ""


def test_a_body_without_a_version_has_no_usable_sample(clock):
    source = make_source(
        lambda request: httpx.Response(200, json={"partition": "ota_0"}), clock
    )
    assert asyncio.run(source.poll(clock)).online is False
    assert board_from_payload(None) is None
    assert board_from_payload({"partition": "ota_0"}) is None


def test_a_scheme_less_url_is_not_requested(clock, caplog):
    seen: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        seen.append(request)
        return httpx.Response(200, json=FakeBoard().metrics_body())

    source = BoardSource(
        clock=clock,
        base_url="192.168.68.123",
        token=TOKEN,
        client=httpx.AsyncClient(transport=httpx.MockTransport(handler)),
    )

    with caplog.at_level(logging.WARNING, logger="app.sources.board"):
        status = asyncio.run(source.poll(clock))

    assert seen == []
    assert status.online is False
    assert "https" in caplog.text


def test_a_missing_ca_file_is_a_failed_poll_not_a_crash(clock):
    source = BoardSource(
        clock=clock, base_url=BASE, token=TOKEN, ca_certfile="/nope/ca.crt"
    )

    status = asyncio.run(source.poll(clock))

    assert status.online is False
    assert source.last_poll_ok is False
    asyncio.run(source.aclose())


def test_the_poller_polls_every_five_seconds():
    class _FakeSource:
        def __init__(self, results: list[bool]) -> None:
            self._results = list(results)
            self.last_poll_ok = False
            self.polls = 0

        async def poll(self, now) -> None:
            self.polls += 1
            self.last_poll_ok = self._results.pop(0)

    delays: list[float] = []

    async def sleep(seconds: float) -> None:
        delays.append(seconds)
        if len(delays) == 2:
            raise asyncio.CancelledError

    poller = BoardPoller(_FakeSource([True, False]), sleep=sleep)

    async def go() -> None:
        try:
            await poller.run()
        except asyncio.CancelledError:
            pass

    asyncio.run(go())

    assert BOARD_POLL_INTERVAL_S == 5.0
    assert delays == [BOARD_POLL_INTERVAL_S, BOARD_POLL_INTERVAL_S]


def test_board_configured_requires_an_address_and_a_token():
    def config(base: str, token: str) -> Settings:
        return Settings(
            backend_token="test-token",
            panel_base_url=base,
            panel_token=token,
            _env_file=None,
        )

    assert board_configured(config(BASE, TOKEN)) is True
    assert board_configured(config("", TOKEN)) is False
    assert board_configured(config("   ", TOKEN)) is False
    assert board_configured(config(BASE, "")) is False


# ---------------------------------------------------------------------------
# OTA
# ---------------------------------------------------------------------------


def test_a_one_mib_image_reaches_update_with_length_and_token(clock):
    board = FakeBoard(reboot_to="1.3.0")
    source = make_ota_source(board, clock)

    result = asyncio.run(source.ota(IMAGE))

    assert board.updates == 1
    assert board.upload_len == 1024 * 1024
    assert board.upload_headers["Content-Length"] == "1048576"
    assert board.upload_headers["X-Panel-Token"] == TOKEN
    assert board.upload_headers["Content-Type"] == "application/octet-stream"
    # The board's handler never sees a chunked upload.
    assert "Transfer-Encoding" not in board.upload_headers
    assert [request.method for request in board.requests[:2]] == ["GET", "POST"]
    assert str(board.requests[1].url) == f"{BASE}/update"
    assert result.status == "updated"
    assert result.from_version == "1.2.3"
    assert result.to_version == "1.3.0"
    assert source.status(clock).version == "1.3.0"


def test_a_reboot_connection_reset_is_success(clock):
    board = FakeBoard(reboot_to="1.3.0", ota_reset=True)
    source = make_ota_source(board, clock)

    result = asyncio.run(source.ota(IMAGE))

    assert board.updates == 1
    assert result == OtaResult(
        status="updated",
        from_version="1.2.3",
        to_version="1.3.0",
        waited_s=2.0,
    )


def test_a_rolled_back_version_is_reported_after_sixty_seconds(clock):
    board = FakeBoard()  # no reboot_to: the old slot keeps answering
    source = make_ota_source(board, clock)

    result = asyncio.run(source.ota(IMAGE))

    assert board.updates == 1
    assert result.status == "rolled_back"
    assert result.from_version == "1.2.3"
    assert result.to_version == "1.2.3"
    assert result.waited_s == 60.0
    assert clock.now() == 1060.0


def test_a_board_that_never_returns_is_unknown(clock):
    board = FakeBoard(reboot_to="1.3.0", go_dark=True)
    source = make_ota_source(board, clock)

    result = asyncio.run(source.ota(IMAGE))

    assert result.status == "unknown"
    assert result.to_version is None
    assert result.waited_s == 60.0


def test_a_wrong_token_is_a_structured_error_and_no_upload(clock, monkeypatch):
    board = FakeBoard()
    board.ota_token = "the-board-expects-something-else"
    source = make_ota_source(board, clock)

    with pytest.raises(BoardUnauthorized) as info:
        asyncio.run(source.ota(IMAGE))

    assert board.updates == 0
    assert TOKEN not in str(info.value)
    assert "the-board-expects-something-else" not in str(info.value)

    monkeypatch.setattr(device_route, "board_source", source)
    response = TestClient(app).post(
        "/api/v1/device/ota",
        headers={**HEADERS, "Content-Type": "application/octet-stream"},
        content=IMAGE,
    )

    assert response.status_code == 502
    assert response.json() == {
        "ok": False,
        "error": {
            "code": "board_unauthorized",
            "message": "the board rejected the hub token",
        },
    }
    assert TOKEN not in response.text
    assert board.updates == 0


def test_a_missing_token_is_refused_before_any_request(clock):
    board = FakeBoard()
    source = make_ota_source(board, clock, token="")

    with pytest.raises(BoardUnauthorized):
        asyncio.run(source.ota(IMAGE))

    assert board.requests == []
    assert board.updates == 0


def test_a_board_rejection_keeps_the_status_code(clock):
    board = FakeBoard()
    board.ota_status = 413
    source = make_ota_source(board, clock)

    with pytest.raises(BoardRejected) as info:
        asyncio.run(source.ota(IMAGE))

    assert info.value.status_code == 413
    assert board.updates == 0


def test_an_unreachable_board_fails_before_uploading(clock):
    board = FakeBoard()
    board.dark = True
    source = make_ota_source(board, clock)

    with pytest.raises(BoardUnavailable) as info:
        asyncio.run(source.ota(IMAGE))

    assert "unreachable" in str(info.value)
    assert board.updates == 0


def test_no_token_reaches_a_log_line(clock, caplog):
    board = FakeBoard()
    board.ota_token = "board-side-secret"
    source = make_ota_source(board, clock)

    with (
        caplog.at_level(logging.DEBUG, logger="app.sources.board"),
        pytest.raises(BoardUnauthorized),
    ):
        asyncio.run(source.ota(IMAGE))

    messages = " ".join(record.getMessage() for record in caplog.records)
    assert TOKEN not in messages
    assert "board-side-secret" not in messages
    assert "401" in messages


# ---------------------------------------------------------------------------
# Routes
# ---------------------------------------------------------------------------


def test_get_device_returns_the_last_status(clock, monkeypatch):
    board = FakeBoard()
    source = make_source(board, clock)
    asyncio.run(source.poll(clock))
    monkeypatch.setattr(device_route, "board_source", source)
    app_state.clock = clock

    response = TestClient(app).get("/api/v1/device", headers=HEADERS)

    assert response.status_code == 200
    assert response.headers["cache-control"] == "no-store"
    body = response.json()
    assert body["online"] is True
    assert body["version"] == "1.2.3"
    assert body["partition"] == "ota_0"
    assert body["ip"] == "192.168.68.123"
    assert body["heap_free_kb"] == 182
    assert body["psram_free_kb"] == 4096
    assert body["rssi_dbm"] == -58
    assert body["uptime_s"] == 500
    assert body["age_s"] == 0


def test_device_routes_need_the_hub_token():
    missing = TestClient(app).get("/api/v1/device")
    assert missing.status_code == 401
    assert missing.json() == UNAUTHORIZED

    unauthenticated_ota = TestClient(app).post("/api/v1/device/ota", content=b"\xe9")
    assert unauthenticated_ota.status_code == 401
    assert unauthenticated_ota.json() == UNAUTHORIZED


def test_post_device_ota_returns_updated(clock, monkeypatch):
    board = FakeBoard(reboot_to="1.3.0")
    source = make_ota_source(board, clock)
    monkeypatch.setattr(device_route, "board_source", source)

    response = TestClient(app).post(
        "/api/v1/device/ota",
        headers={**HEADERS, "Content-Type": "application/octet-stream"},
        content=IMAGE,
    )

    assert response.status_code == 200
    assert response.headers["cache-control"] == "no-store"
    assert response.json() == {
        "ok": True,
        "ota": {
            "status": "updated",
            "from_version": "1.2.3",
            "to_version": "1.3.0",
            "waited_s": 2.0,
        },
    }
    assert board.upload_len == 1024 * 1024


def test_post_device_ota_rejects_more_than_four_mib(monkeypatch):
    class _NoUpload:
        async def ota(self, image) -> OtaResult:
            raise AssertionError("an oversized image reached the board")

    monkeypatch.setattr(device_route, "board_source", _NoUpload())

    response = TestClient(app).post(
        "/api/v1/device/ota",
        headers={**HEADERS, "Content-Type": "application/octet-stream"},
        content=b"x" * (MAX_OTA_BYTES + 1),
    )

    assert response.status_code == 413
    assert response.json()["error"]["code"] == "ota_too_large"


def test_post_device_ota_rejects_an_empty_body(monkeypatch):
    class _NoUpload:
        async def ota(self, image) -> OtaResult:
            raise AssertionError("an empty image reached the board")

    monkeypatch.setattr(device_route, "board_source", _NoUpload())

    response = TestClient(app).post("/api/v1/device/ota", headers=HEADERS, content=b"")

    assert response.status_code == 400
    assert response.json()["error"]["code"] == "empty_image"


def test_post_device_ota_maps_an_unreachable_board(clock, monkeypatch):
    board = FakeBoard()
    board.dark = True
    source = make_ota_source(board, clock)
    monkeypatch.setattr(device_route, "board_source", source)

    response = TestClient(app).post(
        "/api/v1/device/ota",
        headers={**HEADERS, "Content-Type": "application/octet-stream"},
        content=IMAGE,
    )

    assert response.status_code == 502
    assert response.json()["error"]["code"] == "board_unavailable"
    assert board.updates == 0


def test_post_device_ota_maps_a_board_rejection(clock, monkeypatch):
    board = FakeBoard()
    board.ota_status = 413
    source = make_ota_source(board, clock)
    monkeypatch.setattr(device_route, "board_source", source)

    response = TestClient(app).post(
        "/api/v1/device/ota",
        headers={**HEADERS, "Content-Type": "application/octet-stream"},
        content=IMAGE,
    )

    assert response.status_code == 502
    assert response.json()["error"]["code"] == "ota_rejected"
    assert "413" in response.json()["error"]["message"]


# ---------------------------------------------------------------------------
# Lifespan
# ---------------------------------------------------------------------------


def test_lifespan_starts_the_board_poller(monkeypatch):
    from app import main

    monkeypatch.setattr(main.settings, "panel_base_url", BASE)
    monkeypatch.setattr(main.settings, "panel_token", TOKEN)
    started = threading.Event()

    class FakePoller:
        def __init__(self, source) -> None:
            self.source = source

        async def run(self) -> None:
            started.set()
            await asyncio.Event().wait()

    monkeypatch.setattr(main, "BoardPoller", FakePoller)

    with TestClient(main.app) as client:
        assert started.wait(1.0)
        assert client.get("/healthz").status_code == 200


def test_lifespan_skips_the_board_poller_without_configuration(monkeypatch):
    from app import main

    monkeypatch.setattr(main.settings, "panel_base_url", "")
    monkeypatch.setattr(main.settings, "panel_token", "")

    def must_not_start(*args, **kwargs):
        raise AssertionError("the board poller started without a configuration")

    monkeypatch.setattr(main, "BoardPoller", must_not_start)

    with TestClient(main.app) as client:
        assert client.get("/healthz").status_code == 200

"""macmon normalization: the Mac card, sample sequence and 2 s freshness.

The fixture is a real-shaped ``macmon /metrics.json`` body. ``MockTransport``
serves it, so no test reaches the network: the source under test is the only
thing that touches HTTP.
"""

import asyncio
import json
import logging
import pathlib
import threading

import httpx
import jsonschema
import pytest
from fastapi.testclient import TestClient

from app.cache import SectionCache
from app.clock import FakeClock
from app.models import MacSection
from app.sources.mac import (
    FAILURE_LOG_EVERY,
    MAC_POLL_INTERVAL_S,
    MacPoller,
    MacSource,
    finite_number,
    mac_configured,
    mac_from_payload,
)
from app.state import MAX_CORES, MAX_PROCS, MAC_TTL_S

FIXTURE = pathlib.Path(__file__).parent / "fixtures" / "macmon.json"
ROOT = pathlib.Path(__file__).resolve().parents[2] / "contract"
URL = "http://macmon.test:9100/metrics.json"


def payload() -> dict:
    return json.loads(FIXTURE.read_text())


def _warnings(caplog) -> list[logging.LogRecord]:
    return [
        record
        for record in caplog.records
        if record.name == "app.sources.mac" and record.levelno == logging.WARNING
    ]


def _serve(body: object) -> httpx.Response:
    """A JSON response that keeps Python's NaN/Infinity spellings.

    ``httpx.Response(json=...)`` refuses non-finite values; the wire can still
    carry them (invalid JSON), which is exactly what sanitizing must survive.
    """

    return httpx.Response(
        200,
        content=json.dumps(body, allow_nan=True),
        headers={"content-type": "application/json"},
    )


def make_source(handler, clock, cache=None, url=URL) -> MacSource:
    client = httpx.AsyncClient(transport=httpx.MockTransport(handler))
    return MacSource(
        cache=cache if cache is not None else SectionCache(ttl_s=2.0, clock=clock),
        clock=clock,
        url=url,
        client=client,
    )


@pytest.fixture
def clock() -> FakeClock:
    return FakeClock(1000.0)


@pytest.fixture
def cache(clock) -> SectionCache[MacSection]:
    return SectionCache(ttl_s=2.0, clock=clock)


@pytest.fixture
def mac_source(cache, clock) -> MacSource:
    return make_source(lambda request: httpx.Response(200, json=payload()), clock, cache)


def test_requests_the_configured_url(clock, cache):
    seen: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        seen.append(request)
        return httpx.Response(200, json=payload())

    asyncio.run(make_source(handler, clock, cache, url=URL).poll(clock))

    assert len(seen) == 1
    assert seen[0].method == "GET"
    assert str(seen[0].url) == URL


def test_publishes_the_fixture_fields(mac_source, cache, clock):
    section = asyncio.run(mac_source.poll(clock))

    assert section.seq == 1
    assert section.host == "alex-studio"
    assert section.os == "macOS 15.2"
    assert section.uptime_s == 382144
    assert section.load == pytest.approx([3.42, 2.87, 2.51])
    assert section.cpu_pct == pytest.approx(24.6)
    assert len(section.cores) == 10
    assert section.cores[0] == pytest.approx(42.0)
    assert section.core_mhz[0] == 3228
    assert section.p_count == 8
    assert section.gpu_pct == pytest.approx(11.3)
    assert section.gpu_mhz == 612
    assert section.gpu_temp_c == pytest.approx(39.5)
    assert section.cpu_temp_c == pytest.approx(46.2)
    assert section.fan_rpm == 1298
    assert section.pkg_w == pytest.approx(16.7)
    assert section.mem.total_kb == 67108864
    assert section.mem.used_kb == 28704768
    assert section.mem.pressure == 18
    assert section.disk.total_kb == 994662584
    assert section.disk.free_kb == 412316860
    assert section.net.iface == "en0"
    assert section.net.rx_bps == 48213
    assert section.net.tx_bps == 9214
    assert len(section.procs) == 8
    assert section.procs[0].pid == 431
    assert section.procs[0].name == "WindowServer"
    assert section.procs[0].cpu == pytest.approx(11.8)
    assert section.procs[0].mem_kb == 1179648
    assert section.proc_total == 613

    view = cache.view(clock)
    assert view.value == section
    assert view.valid is True
    assert view.online is True
    assert view.age_s == 0
    assert cache.rev == 1


def test_seq_increments_once_per_accepted_sample(clock, cache):
    mode = {"status": 200}

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(mode["status"], json=payload())

    source = make_source(handler, clock, cache)

    first = asyncio.run(source.poll(clock))
    second = asyncio.run(source.poll(clock))
    assert (first.seq, second.seq) == (1, 2)

    mode["status"] = 500
    failed = asyncio.run(source.poll(clock))
    assert failed.seq == 2
    assert source.last_poll_ok is False

    mode["status"] = 200
    accepted = asyncio.run(source.poll(clock))
    assert accepted.seq == 3
    assert cache.view(clock).value.seq == 3
    assert cache.rev == 4


def test_a_500_keeps_the_last_sample_with_age_two_and_offline(
    mac_source, cache, clock
):
    first = asyncio.run(mac_source.poll(clock))
    clock.advance(2)

    def refuse(request: httpx.Request) -> httpx.Response:
        return httpx.Response(500)

    failing = make_source(refuse, clock, cache)
    second = asyncio.run(failing.poll(clock))

    assert second.seq == first.seq == 1
    assert second.host == first.host
    view = cache.view(clock)
    assert view.value is not None
    assert view.value.seq == 1
    assert view.valid is True
    assert view.online is False
    assert view.age_s == 2


def test_arrays_are_trimmed_and_proc_total_keeps_the_full_count(clock, cache):
    extra = payload()
    extra["cores"] = [float(index) for index in range(20)]
    extra["core_mhz"] = [1000 + index for index in range(20)]
    extra["procs"] = [
        {
            "pid": 1000 + index,
            "name": f"proc-{index:02d}",
            "cpu": float(index),
            "mem_kb": 1024 * (index + 1),
        }
        for index in range(10)
    ]

    section = asyncio.run(
        make_source(lambda request: _serve(extra), clock, cache).poll(clock)
    )

    assert MAX_CORES == 16
    assert len(section.cores) == MAX_CORES
    assert section.cores == [float(index) for index in range(MAX_CORES)]
    assert len(section.core_mhz) == MAX_CORES
    assert section.core_mhz[-1] == 1015
    assert MAX_PROCS == 8
    assert len(section.procs) == MAX_PROCS
    assert [proc.pid for proc in section.procs] == list(range(1000, 1008))
    assert section.proc_total == 613


def test_process_names_are_capped_at_21_bytes(clock, cache):
    long_names = payload()
    long_names["procs"][0]["name"] = "A-Very-Long-Process-Name"
    long_names["procs"][1]["name"] = "é" * 12

    section = asyncio.run(
        make_source(lambda request: _serve(long_names), clock, cache).poll(clock)
    )

    for proc in section.procs[:2]:
        assert len(proc.name.encode("utf-8")) <= 21
    assert section.procs[0].name == "A-Very-Long-Process-N"
    assert section.procs[1].name == "é" * 10


def test_a_missing_field_is_null_not_a_crash(clock, cache):
    """Absence is None at the parse boundary and a documented default after it."""

    missing = payload()
    del missing["gpu_temp"]
    del missing["pkg_w"]
    del missing["mem"]["pressure"]

    assert finite_number(None) is None
    assert finite_number(missing.get("gpu_temp")) is None

    section = mac_from_payload(missing, seq=1)
    assert section is not None
    assert section.gpu_temp_c == 0.0
    assert section.pkg_w == 0.0
    assert section.mem.pressure == 0

    # A missing required block makes the whole sample null, never an exception.
    for required in ("load", "cpu", "mem", "disk", "net"):
        broken = payload()
        del broken[required]
        assert mac_from_payload(broken, seq=1) is None
    assert mac_from_payload(None, seq=1) is None
    assert mac_from_payload([], seq=1) is None


def test_non_finite_values_become_safe_defaults_and_never_reach_the_wire(
    clock, cache
):
    bad = payload()
    bad["cpu"] = float("nan")
    bad["gpu"] = float("inf")
    bad["gpu_temp"] = float("nan")
    bad["pkg_w"] = float("-inf")
    bad["cores"][0] = float("nan")
    bad["mem"]["free_kb"] = float("nan")
    bad["procs"][0]["cpu"] = float("inf")

    assert finite_number(float("nan")) is None
    assert finite_number(float("inf")) is None
    assert finite_number(float("-inf")) is None
    assert finite_number("21.4") is None
    assert finite_number(True) is None

    section = asyncio.run(
        make_source(lambda request: _serve(bad), clock, cache).poll(clock)
    )

    assert section.cpu_pct == 0.0
    assert section.gpu_pct == 0.0
    assert section.gpu_temp_c == 0.0
    assert section.pkg_w == 0.0
    assert section.cores[0] == 0.0
    assert section.mem.free_kb == 0
    assert section.procs[0].cpu == 0.0
    # Strict JSON: raises if any non-finite value survived.
    json.dumps(section.model_dump(mode="json"), allow_nan=False)
    assert cache.view(clock).valid is True
    assert cache.view(clock).online is True


def test_a_network_error_is_a_failed_poll_without_a_previous_sample(clock, cache):
    def refuse(request: httpx.Request) -> httpx.Response:
        raise httpx.ConnectError("refused", request=request)

    source = make_source(refuse, clock, cache)
    section = asyncio.run(source.poll(clock))

    assert section.seq == 0
    assert section.host == ""
    assert source.last_poll_ok is False
    view = cache.view(clock)
    assert view.value is None
    assert view.valid is False
    assert view.online is False


def test_an_invalid_body_is_a_failed_poll(clock, cache):
    for handler in (
        lambda request: httpx.Response(200, text="not json"),
        lambda request: httpx.Response(200, json={"ok": False}),
    ):
        source = make_source(handler, clock, SectionCache(ttl_s=2.0, clock=clock))
        asyncio.run(source.poll(clock))
        assert source.last_poll_ok is False
        assert source.cache.view(clock).online is False


def test_a_scheme_less_url_is_a_failed_poll_not_an_exception(clock, cache, caplog):
    def handler(request: httpx.Request) -> httpx.Response:
        raise AssertionError("a scheme-less URL must not be requested")

    source = make_source(handler, clock, cache, url="macmon.test/metrics.json")
    with caplog.at_level(logging.WARNING, logger="app.sources.mac"):
        section = asyncio.run(source.poll(clock))

    assert section.seq == 0
    assert source.last_poll_ok is False
    assert cache.view(clock).online is False
    warnings = _warnings(caplog)
    assert len(warnings) == 1
    assert "http(s)" in warnings[0].getMessage()


def test_an_unparseable_url_is_a_failed_poll_not_an_exception(clock, cache):
    source = make_source(
        lambda request: httpx.Response(200, json=payload()),
        clock,
        cache,
        url="http://[::1",
    )
    section = asyncio.run(source.poll(clock))

    assert section.seq == 0
    assert source.last_poll_ok is False
    assert cache.view(clock).online is False


def test_failures_log_one_warning_then_every_300_and_reset_on_success(
    clock, cache, caplog
):
    mode = {"status": 500}

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(mode["status"], json=payload())

    source = make_source(handler, clock, cache)

    with caplog.at_level(logging.WARNING, logger="app.sources.mac"):
        asyncio.run(source.poll(clock))
        assert len(_warnings(caplog)) == 1

        for _ in range(FAILURE_LOG_EVERY - 2):
            asyncio.run(source.poll(clock))
        assert len(_warnings(caplog)) == 1

        asyncio.run(source.poll(clock))  # FAILURE_LOG_EVERY-th failure
        assert len(_warnings(caplog)) == 2

        mode["status"] = 200
        asyncio.run(source.poll(clock))  # recovery resets the streak
        mode["status"] = 500
        asyncio.run(source.poll(clock))  # first failure of a new streak
        assert len(_warnings(caplog)) == 3


def test_a_successful_poll_warns_nothing_and_logs_at_debug(clock, cache, caplog):
    source = make_source(
        lambda request: httpx.Response(200, json=payload()), clock, cache
    )

    with caplog.at_level(logging.DEBUG, logger="app.sources.mac"):
        asyncio.run(source.poll(clock))

    assert _warnings(caplog) == []
    assert not [
        record
        for record in caplog.records
        if record.name == "app.sources.mac" and record.levelno >= logging.INFO
    ]
    assert [
        record
        for record in caplog.records
        if record.name == "app.sources.mac"
        and record.levelno == logging.DEBUG
        and "macmon:" in record.getMessage()
    ]


def test_aclose_leaves_an_injected_client_open(clock, cache):
    client = httpx.AsyncClient(
        transport=httpx.MockTransport(
            lambda request: httpx.Response(200, json=payload())
        )
    )
    source = MacSource(cache=cache, clock=clock, url=URL, client=client)

    asyncio.run(source.poll(clock))
    asyncio.run(source.aclose())

    assert client.is_closed is False
    asyncio.run(client.aclose())


def test_mac_configured_requires_a_url():
    class Config:
        def __init__(self, url: str) -> None:
            self.macmon_url = url

    assert mac_configured(Config(URL)) is True
    assert mac_configured(Config("")) is False
    assert mac_configured(Config("   ")) is False


def test_the_poller_cadence_and_ttl_allow_for_the_fetch():
    assert MAC_POLL_INTERVAL_S == 2.0
    # The loop sleeps after the fetch, so the backstop must exceed the interval.
    assert MAC_TTL_S == 3.0
    assert MAC_TTL_S > MAC_POLL_INTERVAL_S


class _FakeSource:
    """A source whose success/failure is scripted, for the poller tests."""

    def __init__(self, results: list[bool]) -> None:
        self._results = list(results)
        self.last_poll_ok = False
        self.polls = 0

    async def poll(self, now) -> None:
        self.polls += 1
        self.last_poll_ok = self._results.pop(0)


def _run_poller(results: list[bool]) -> list[float]:
    """Run the loop until the fake sleep stops it; return the delays it used."""

    delays: list[float] = []

    async def sleep(seconds: float) -> None:
        delays.append(seconds)
        if len(delays) == 2:
            raise asyncio.CancelledError

    poller = MacPoller(_FakeSource(results), sleep=sleep)

    async def go() -> None:
        try:
            await poller.run()
        except asyncio.CancelledError:
            pass

    asyncio.run(go())
    return delays


def test_the_poller_polls_every_two_seconds():
    assert _run_poller([True, False]) == [
        MAC_POLL_INTERVAL_S,
        MAC_POLL_INTERVAL_S,
    ]


def test_the_published_sample_reaches_the_mac_document():
    """Wire check: the real sample through the contract schema."""

    from app.main import app
    from app.state import app_state

    client = httpx.AsyncClient(
        transport=httpx.MockTransport(
            lambda request: httpx.Response(200, json=payload())
        )
    )
    source = MacSource(
        cache=app_state.mac,
        clock=app_state.clock,
        url=URL,
        client=client,
    )
    asyncio.run(source.poll(app_state.clock.now()))

    response = TestClient(app).get(
        "/api/v1/mac", headers={"Authorization": "Bearer test-token"}
    )

    assert response.status_code == 200
    body = response.json()
    mac = body["mac"]
    assert mac["seq"] == 1
    assert mac["host"] == "alex-studio"
    assert len(mac["cores"]) == 10
    assert len(mac["procs"]) == 8
    assert mac["proc_total"] == 613
    assert mac["valid"] is True
    assert mac["online"] is True
    assert "NaN" not in response.text
    assert "Infinity" not in response.text
    jsonschema.validate(
        body, json.loads((ROOT / "panel-mac.v1.schema.json").read_text())
    )


def test_lifespan_starts_the_mac_poller(monkeypatch):
    import app.main as main

    monkeypatch.setattr(main.settings, "macmon_url", URL)
    started = threading.Event()

    class FakePoller:
        def __init__(self, source) -> None:
            self.source = source

        async def run(self) -> None:
            started.set()
            await asyncio.Event().wait()

    monkeypatch.setattr(main, "MacPoller", FakePoller)

    with TestClient(main.app) as client:
        assert started.wait(1.0)
        assert client.get("/healthz").status_code == 200


def test_lifespan_starts_no_mac_poller_without_a_url(monkeypatch):
    import app.main as main

    monkeypatch.setattr(main.settings, "macmon_url", "")

    def must_not_start(*args, **kwargs):
        raise AssertionError("the mac poller started without a MACMON_URL")

    monkeypatch.setattr(main, "MacPoller", must_not_start)

    with TestClient(main.app) as client:
        assert client.get("/healthz").status_code == 200

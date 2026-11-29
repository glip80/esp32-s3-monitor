"""Open-Meteo normalization: the 24-hour curve, freshness and failure.

The fixture is a real-shaped Open-Meteo response. ``MockTransport`` serves it,
so no test reaches the network: the source under test is the only thing that
touches HTTP.
"""

import asyncio
import json
import logging
import math
import pathlib
import threading

import httpx
import pytest
from fastapi.testclient import TestClient

from app.cache import SectionCache
from app.clock import FakeClock
from app.models import WeatherSection
from app.sources.weather import (
    WEATHER_POLL_INTERVAL_S,
    WEATHER_RETRY_INTERVAL_S,
    WeatherPoller,
    WeatherSource,
    finite_number,
    weather_from_payload,
)

FIXTURE = pathlib.Path(__file__).parent / "fixtures" / "weather.json"


def payload() -> dict:
    return json.loads(FIXTURE.read_text())


class Config:
    """The ``Settings`` fields the weather source reads, without an env file."""

    def __init__(self, **overrides: object) -> None:
        self.weather_lat = 0.0000
        self.weather_lon = 0.0000
        self.weather_label = "HOME"
        self.weather_tz = "UTC0"
        self.monitor_tz = "UTC0"
        for key, value in overrides.items():
            setattr(self, key, value)


def make_source(handler, clock, cache=None, config=None) -> WeatherSource:
    client = httpx.AsyncClient(transport=httpx.MockTransport(handler))
    return WeatherSource(
        cache=cache if cache is not None else SectionCache(ttl_s=900.0, clock=clock),
        clock=clock,
        config=config or Config(),
        client=client,
    )


def _serve(payload: dict) -> httpx.Response:
    """A JSON response that keeps Python's NaN/Infinity spellings.

    ``httpx.Response(json=...)`` refuses non-finite values; the wire can still
    carry them (invalid JSON), which is exactly what sanitizing must survive.
    """

    return httpx.Response(
        200,
        content=json.dumps(payload, allow_nan=True),
        headers={"content-type": "application/json"},
    )


@pytest.fixture
def clock() -> FakeClock:
    return FakeClock(1000.0)


@pytest.fixture
def cache(clock) -> SectionCache[WeatherSection]:
    return SectionCache(ttl_s=900.0, clock=clock)


@pytest.fixture
def weather_source(cache, clock) -> WeatherSource:
    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=payload())

    return make_source(handler, clock, cache)


def test_requests_the_contract_fields_for_the_configured_place(clock, cache):
    seen: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        seen.append(request)
        return httpx.Response(200, json=payload())

    asyncio.run(make_source(handler, clock, cache).poll(clock))

    assert len(seen) == 1
    request = seen[0]
    assert request.method == "GET"
    assert request.url.scheme == "https"
    assert request.url.host == "api.open-meteo.com"
    assert request.url.path == "/v1/forecast"
    params = request.url.params
    assert params["latitude"] == "0.0"
    assert params["longitude"] == "0.0"
    assert params["current"] == (
        "temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m"
    )
    assert params["daily"] == "temperature_2m_max,temperature_2m_min"
    assert params["hourly"] == "temperature_2m"
    assert params["forecast_hours"] == "24"
    assert params["timezone"] == "UTC"


def test_publishes_the_current_conditions_and_a_24_hour_curve(
    weather_source, cache, clock
):
    section = asyncio.run(weather_source.poll(clock))

    assert len(section.hourly) == 24
    assert all(math.isfinite(value) for value in section.hourly)
    assert section.temp_c == pytest.approx(23.4)
    assert section.tmax_c == pytest.approx(25.1)
    assert section.tmin_c == pytest.approx(13.2)
    assert section.humidity == 58
    assert section.wind_kmh == pytest.approx(11.2)
    assert section.code == 1
    assert section.label == "HOME"

    view = cache.view(clock)
    assert view.value == section
    assert view.valid is True
    assert view.online is True
    assert view.age_s == 0


def test_a_500_keeps_the_last_value_and_marks_it_offline(clock, cache):
    mode = {"status": 200}

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(mode["status"], json=payload())

    source = make_source(handler, clock, cache)
    first = asyncio.run(source.poll(clock))
    mode["status"] = 500
    second = asyncio.run(source.poll(clock))

    assert second.temp_c == first.temp_c
    assert second.hourly == first.hourly
    view = cache.view(clock)
    assert view.value is not None
    assert view.value.hourly == first.hourly
    assert view.valid is True
    assert view.online is False
    assert view.rev == 2
    assert source.last_poll_ok is False


def test_network_and_malformed_json_are_failed_polls(clock, cache):
    def refuse(request: httpx.Request) -> httpx.Response:
        raise httpx.ConnectError("refused", request=request)

    def garbage(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, text="not json")

    for handler in (refuse, garbage):
        source = make_source(handler, clock, SectionCache(ttl_s=900.0, clock=clock))
        section = asyncio.run(source.poll(clock))
        assert section.temp_c == 0.0
        assert source.last_poll_ok is False
        assert source.cache.view(clock).online is False


def test_a_nan_temperature_is_none_and_never_reaches_the_wire(
    weather_source, cache, clock
):
    asyncio.run(weather_source.poll(clock))
    good = cache.view(clock).value

    bad = payload()
    bad["current"]["temperature_2m"] = float("nan")
    source = make_source(lambda request: _serve(bad), clock, cache)
    asyncio.run(source.poll(clock))

    assert finite_number(float("nan")) is None
    assert finite_number(float("inf")) is None
    assert finite_number(float("-inf")) is None
    assert finite_number("21.4") is None
    assert finite_number(True) is None
    assert weather_from_payload(bad, label="HOME") is None

    # The bad sample is a failed poll: the last good section survives, no NaN.
    section = cache.view(clock).value
    assert section.temp_c == good.temp_c
    assert all(math.isfinite(value) for value in section.hourly)
    assert cache.view(clock).online is False


def test_non_finite_hourly_and_wind_values_are_filled_or_dropped(clock, cache):
    bad = payload()
    bad["hourly"]["temperature_2m"][3] = float("nan")
    bad["current"]["wind_speed_10m"] = float("inf")
    bad["current"]["relative_humidity_2m"] = 140

    source = make_source(lambda request: _serve(bad), clock, cache)
    section = asyncio.run(source.poll(clock))

    assert len(section.hourly) == 24
    assert all(math.isfinite(value) for value in section.hourly)
    # A hole carries the previous hour; it never becomes NaN or a zero dip.
    assert section.hourly[3] == section.hourly[2]
    assert section.wind_kmh == 0.0
    assert section.humidity == 100
    assert source.last_poll_ok is True


def test_an_unexpected_hourly_count_is_rejected_or_truncated(clock, cache):
    long = payload()
    long["hourly"]["temperature_2m"].append(12.9)
    section = asyncio.run(
        make_source(lambda request: httpx.Response(200, json=long), clock, cache).poll(
            clock
        )
    )
    assert len(section.hourly) == 24
    assert section.hourly[-1] == pytest.approx(13.2)

    short = payload()
    short["hourly"]["temperature_2m"] = short["hourly"]["temperature_2m"][:23]
    source = make_source(
        lambda request: httpx.Response(200, json=short),
        clock,
        SectionCache(ttl_s=900.0, clock=clock),
    )
    asyncio.run(source.poll(clock))
    assert source.last_poll_ok is False
    assert source.cache.view(clock).online is False


def test_the_label_comes_from_settings_not_the_source(clock, cache):
    source = make_source(
        lambda request: httpx.Response(200, json=payload()),
        clock,
        cache,
        Config(weather_label="WORK"),
    )
    section = asyncio.run(source.poll(clock))
    assert section.label == "WORK"


def test_a_timezone_mismatch_warns_once(clock, cache, caplog):
    source = make_source(
        lambda request: httpx.Response(200, json=payload()),
        clock,
        cache,
        Config(monitor_tz="UTC"),
    )
    with caplog.at_level(logging.WARNING, logger="app.sources.weather"):
        asyncio.run(source.poll(clock))
        asyncio.run(source.poll(clock))

    warnings = [
        record
        for record in caplog.records
        if record.levelno == logging.WARNING
        and "weather_tz differs from monitor_tz" in record.getMessage()
    ]
    assert len(warnings) == 1
    assert "weather_tz" in warnings[0].getMessage()
    assert "monitor_tz" in warnings[0].getMessage()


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

    poller = WeatherPoller(_FakeSource(results), sleep=sleep)

    async def go() -> None:
        try:
            await poller.run()
        except asyncio.CancelledError:
            pass

    asyncio.run(go())
    return delays


def test_the_poller_waits_900_s_after_a_good_poll():
    assert _run_poller([True, True]) == [
        WEATHER_POLL_INTERVAL_S,
        WEATHER_POLL_INTERVAL_S,
    ]


def test_the_poller_retries_after_15_s_after_a_failed_poll():
    assert _run_poller([False, True]) == [
        WEATHER_RETRY_INTERVAL_S,
        WEATHER_POLL_INTERVAL_S,
    ]


def test_the_published_sample_reaches_the_state_document():
    """Wire check: no NaN, 24 hours, and the label the panel renders."""

    from app.main import app
    from app.state import app_state

    client = httpx.AsyncClient(
        transport=httpx.MockTransport(
            lambda request: httpx.Response(200, json=payload())
        )
    )
    source = WeatherSource(config=Config(), client=client)
    asyncio.run(source.poll(app_state.clock.now()))

    response = TestClient(app).get(
        "/api/v1/state", headers={"Authorization": "Bearer test-token"}
    )

    assert response.status_code == 200
    weather = response.json()["weather"]
    assert weather["label"] == "HOME"
    assert weather["temp_c"] == pytest.approx(23.4)
    assert len(weather["hourly"]) == 24
    assert weather["online"] is True
    assert weather["valid"] is True
    assert "NaN" not in response.text
    assert "Infinity" not in response.text


def test_lifespan_starts_the_weather_poller(monkeypatch):
    import app.main as main

    monkeypatch.setattr(main.settings, "weather_enabled", True)
    started = threading.Event()

    class FakePoller:
        def __init__(self, source) -> None:
            self.source = source

        async def run(self) -> None:
            started.set()
            await asyncio.Event().wait()

    monkeypatch.setattr(main, "WeatherPoller", FakePoller)

    with TestClient(main.app) as client:
        assert started.wait(1.0)
        assert client.get("/healthz").status_code == 200


def test_lifespan_starts_no_weather_poller_when_disabled(monkeypatch):
    import app.main as main

    def must_not_start(*args, **kwargs):
        raise AssertionError("the weather poller started while disabled")

    monkeypatch.setattr(main.settings, "weather_enabled", False)
    monkeypatch.setattr(main, "WeatherPoller", must_not_start)

    with TestClient(main.app) as client:
        assert client.get("/healthz").status_code == 200


def test_aclose_leaves_an_injected_client_open(clock, cache):
    client = httpx.AsyncClient(
        transport=httpx.MockTransport(
            lambda request: httpx.Response(200, json=payload())
        )
    )
    source = WeatherSource(cache=cache, clock=clock, config=Config(), client=client)

    asyncio.run(source.poll(clock))
    asyncio.run(source.aclose())

    assert client.is_closed is False
    asyncio.run(client.aclose())

"""Home Assistant normalization: filtering, mapping, sorting and freshness."""

import asyncio
import json
import logging
import pathlib

import httpx
import pytest

from app.cache import SectionCache
from app.clock import FakeClock
from app.models import DevicesSection
from app.sources.ha import (
    KIND_RANK,
    ActionRejected,
    HaPoller,
    HaSource,
    ha_configured,
)

FIXTURE = pathlib.Path(__file__).parent / "fixtures" / "ha_states.json"
PARITY_FIXTURE = pathlib.Path(__file__).parent / "fixtures" / "ha_parity_states.json"
TOKEN = "fixture-ha-token"


def states() -> list[dict]:
    return json.loads(FIXTURE.read_text())


def make_source(handler, clock, cache=None) -> HaSource:
    client = httpx.AsyncClient(
        transport=httpx.MockTransport(handler),
        headers={"Authorization": f"Bearer {TOKEN}"},
    )
    return HaSource(
        cache=cache if cache is not None else SectionCache(ttl_s=30.0, clock=clock),
        clock=clock,
        base_url="http://ha.test",
        token=TOKEN,
        client=client,
    )


@pytest.fixture
def clock() -> FakeClock:
    return FakeClock(1000.0)


@pytest.fixture
def cache(clock) -> SectionCache[DevicesSection]:
    return SectionCache(ttl_s=30.0, clock=clock)


@pytest.fixture
def ha_source(cache, clock) -> HaSource:
    def handler(request: httpx.Request) -> httpx.Response:
        assert request.url.path == "/api/states"
        assert request.headers["authorization"] == f"Bearer {TOKEN}"
        return httpx.Response(200, json=states())

    return make_source(handler, clock, cache)


def test_filters_and_sorts(ha_source, clock):
    section = asyncio.run(ha_source.poll(clock))
    ids = [item.entity_id for item in section.items]

    assert "switch.boiler_child_lock" not in ids
    assert ids == [
        "light.kitchen",
        "cover.garage",
        "binary_sensor.door",
        "switch.boiler",
        "lock.front",
    ]
    assert [KIND_RANK[item.kind] for item in section.items] == [0, 1, 4, 0, 5]
    assert section.active_total == 3
    assert section.total == 5

    by_id = {item.entity_id: item for item in section.items}
    assert by_id["light.kitchen"].kind == "load"
    assert by_id["light.kitchen"].active is True
    assert by_id["cover.garage"].kind == "cover"
    assert by_id["cover.garage"].active is True
    assert by_id["switch.boiler"].active is False
    assert by_id["lock.front"].active is False


def test_firmware_activity_and_unavailable_ordering(clock, cache):
    payload = json.loads(PARITY_FIXTURE.read_text())

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=payload)

    section = asyncio.run(make_source(handler, clock, cache).poll(clock))
    ids = [item.entity_id for item in section.items]

    # Active band (cover, media, climate, vacuum ranks), then idle (load,
    # lock), then the unavailable load - after the idle lock despite its rank.
    assert ids == [
        "cover.shutter",
        "media_player.tv",
        "climate.living",
        "vacuum.roomba",
        "switch.idle",
        "lock.front",
        "switch.offline",
    ]
    by_id = {item.entity_id: item for item in section.items}
    assert by_id["climate.living"].active is True
    assert by_id["media_player.tv"].active is True
    assert by_id["cover.shutter"].active is True
    assert by_id["vacuum.roomba"].active is True
    assert by_id["switch.idle"].active is False
    assert by_id["lock.front"].active is False
    assert by_id["switch.offline"].available is False
    assert by_id["switch.offline"].active is False
    assert section.total == 7
    assert section.active_total == 4


def test_successful_poll_publishes_a_live_section(ha_source, cache, clock):
    section = asyncio.run(ha_source.poll(clock))

    view = cache.view(clock)
    assert view.value == section
    assert view.valid is True
    assert view.online is True
    assert view.age_s == 0
    assert cache.rev == 1


def test_failed_poll_keeps_the_last_value_and_goes_offline(clock, cache):
    mode = {"fail": False}

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(500 if mode["fail"] else 200, json=states())

    source = make_source(handler, clock, cache)
    first = asyncio.run(source.poll(clock))
    mode["fail"] = True
    second = asyncio.run(source.poll(clock))

    assert second.items == first.items
    view = cache.view(clock)
    assert view.value is not None
    assert view.value.items == first.items
    assert view.valid is True
    assert view.online is False
    assert view.rev == 2


def test_network_error_is_a_failed_poll_not_an_exception(clock, cache):
    def handler(request: httpx.Request) -> httpx.Response:
        raise httpx.ConnectError("refused", request=request)

    source = make_source(handler, clock, cache)
    section = asyncio.run(source.poll(clock))

    assert section.items == []
    assert section.total == 0
    view = cache.view(clock)
    assert view.value is None
    assert view.valid is False
    assert view.online is False


def test_unavailable_and_unknown_are_not_available(clock, cache):
    payload = [
        {"entity_id": "light.offline", "state": "unavailable", "attributes": {}},
        {"entity_id": "binary_sensor.mystery", "state": "unknown", "attributes": {}},
        {"entity_id": "light.on", "state": "on", "attributes": {}},
    ]

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=payload)

    section = asyncio.run(make_source(handler, clock, cache).poll(clock))
    by_id = {item.entity_id: item for item in section.items}

    assert by_id["light.offline"].available is False
    assert by_id["light.offline"].active is False
    assert by_id["binary_sensor.mystery"].available is False
    assert by_id["binary_sensor.mystery"].active is False
    assert by_id["light.on"].available is True
    assert by_id["light.on"].active is True
    assert section.total == 3
    assert section.active_total == 1


def test_domains_map_like_the_firmware(clock, cache):
    payload = [
        {
            "entity_id": f"{domain}.thing",
            "state": state,
            "attributes": {"friendly_name": domain},
        }
        for domain, state in (
            ("switch", "on"),
            ("light", "on"),
            ("fan", "on"),
            ("siren", "on"),
            ("humidifier", "on"),
            ("input_boolean", "on"),
            ("cover", "open"),
            ("media_player", "playing"),
            ("climate", "heat"),
            ("water_heater", "on"),
            ("binary_sensor", "on"),
            ("lock", "unlocked"),
            ("vacuum", "cleaning"),
            ("sensor", "21.4"),
            ("sun", "above_horizon"),
            ("button", "unknown"),
        )
    ]

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=payload)

    section = asyncio.run(make_source(handler, clock, cache).poll(clock))
    kinds = {item.entity_id: item.kind for item in section.items}

    assert kinds == {
        "switch.thing": "load",
        "light.thing": "load",
        "fan.thing": "load",
        "siren.thing": "load",
        "humidifier.thing": "load",
        "input_boolean.thing": "load",
        "cover.thing": "cover",
        "media_player.thing": "media",
        "climate.thing": "climate",
        "water_heater.thing": "climate",
        "binary_sensor.thing": "sensor",
        "lock.thing": "lock",
        "vacuum.thing": "vacuum",
    }
    assert section.total == 13


def test_items_are_capped_but_the_totals_describe_the_whole_house(clock, cache):
    payload = [
        {
            "entity_id": f"light.desk_{index:02d}",
            "state": "on",
            "attributes": {"friendly_name": f"Desk {index:02d}"},
        }
        for index in range(40)
    ]

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=payload)

    section = asyncio.run(make_source(handler, clock, cache).poll(clock))

    assert len(section.items) == 32
    assert section.items[0].entity_id == "light.desk_00"
    assert section.items[-1].entity_id == "light.desk_31"
    assert section.total == 40
    assert section.active_total == 40
    assert cache.view(clock).value.total == 40


def test_climate_turn_on_does_not_invent_an_on_state(clock, cache):
    payload = [
        {
            "entity_id": "climate.living",
            "state": "heat",
            "attributes": {"friendly_name": "Thermostat"},
        }
    ]

    def handler(request: httpx.Request) -> httpx.Response:
        if request.url.path == "/api/states":
            return httpx.Response(200, json=payload)
        if request.url.path == "/api/services/climate/turn_on":
            return httpx.Response(200, json=[])
        return httpx.Response(500)

    source = make_source(handler, clock, cache)
    asyncio.run(source.poll(clock))
    device = asyncio.run(source.call("climate.living", "turn_on", clock))

    assert device.state == "heat"
    assert device.active is True
    assert cache.view(clock).value.items[0].state == "heat"


def test_housekeeping_suffixes_are_dropped_case_sensitively(clock, cache):
    payload = [
        {"entity_id": "light.kitchen", "state": "on", "attributes": {}},
        {"entity_id": "light.kitchen_backlight", "state": "on", "attributes": {}},
        {"entity_id": "sensor.esp_update", "state": "on", "attributes": {}},
        {
            "entity_id": "binary_sensor.addon_pre_release",
            "state": "on",
            "attributes": {},
        },
        {"entity_id": "switch.amp_do_not_disturb", "state": "on", "attributes": {}},
        {"entity_id": "light.kitchen_child_lock", "state": "on", "attributes": {}},
    ]

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=payload)

    section = asyncio.run(make_source(handler, clock, cache).poll(clock))

    assert [item.entity_id for item in section.items] == ["light.kitchen"]


def test_entity_ids_outside_the_home_assistant_charset_are_dropped(clock, cache):
    payload = [
        {"entity_id": "light.kitchen", "state": "on", "attributes": {}},
        {"entity_id": "Light.Kitchen", "state": "on", "attributes": {}},
        {"entity_id": "light.kitchen/../config", "state": "on", "attributes": {}},
        {"entity_id": "light.kitchen extra", "state": "on", "attributes": {}},
        {"entity_id": "light.h%2Fkitchen", "state": "on", "attributes": {}},
        {"entity_id": "light.hé", "state": "on", "attributes": {}},
        {"entity_id": "light.", "state": "on", "attributes": {}},
        {"entity_id": ".kitchen", "state": "on", "attributes": {}},
    ]

    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=payload)

    section = asyncio.run(make_source(handler, clock, cache).poll(clock))

    assert [item.entity_id for item in section.items] == ["light.kitchen"]


def test_an_invalid_entity_id_is_rejected_before_any_request(clock, cache):
    seen: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        seen.append(request)
        return httpx.Response(200, json=states())

    source = make_source(handler, clock, cache)

    with pytest.raises(ActionRejected):
        asyncio.run(source.call("light.kitchen/../config", "turn_off", clock))

    assert seen == []


def test_malformed_payload_is_a_failed_poll(clock, cache):
    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json={"not": "a list"})

    section = asyncio.run(make_source(handler, clock, cache).poll(clock))

    assert section.items == []
    assert cache.view(clock).online is False


def test_the_token_never_reaches_the_log(clock, cache, caplog):
    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(500)

    source = make_source(handler, clock, cache)
    with caplog.at_level(logging.DEBUG, logger="app.sources.ha"):
        asyncio.run(source.poll(clock))

    assert caplog.text  # the failure was reported
    assert TOKEN not in caplog.text


def test_a_float_now_publishes_with_the_configured_clock(clock, cache):
    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(200, json=states())

    source = make_source(handler, clock, cache)
    section = asyncio.run(source.poll(clock.now()))

    # The epoch seconds never reach publish(); the source's Clock does.
    view = cache.view(clock)
    assert view.value == section
    assert view.online is True
    assert view.age_s == 0


def test_an_injected_client_supplies_the_base_url_and_bearer_header(clock):
    seen: list[httpx.Request] = []

    def handler(request: httpx.Request) -> httpx.Response:
        seen.append(request)
        return httpx.Response(200, json=states())

    cache = SectionCache(ttl_s=30.0, clock=clock)
    client = httpx.AsyncClient(
        transport=httpx.MockTransport(handler), base_url="http://ha.test"
    )
    source = HaSource(cache=cache, clock=clock, token=TOKEN, client=client)

    section = asyncio.run(source.poll(clock))

    assert section.total == 5
    assert seen[0].url.path == "/api/states"
    assert seen[0].headers["authorization"] == f"Bearer {TOKEN}"


def test_poller_polls_once_through_the_source(ha_source, cache, clock):
    poller = HaPoller(ha_source, clock=clock)
    asyncio.run(poller.poll_once())

    assert cache.view(clock).online is True


def test_ha_configured_requires_both_url_and_token():
    class Config:
        def __init__(self, ha_url: str, ha_token: str) -> None:
            self.ha_url = ha_url
            self.ha_token = ha_token

    assert ha_configured(Config("", "")) is False
    assert ha_configured(Config("http://ha.test", "")) is False
    assert ha_configured(Config("", "token")) is False
    assert ha_configured(Config("http://ha.test", "token")) is True


def test_lifespan_starts_no_poller_without_configuration(monkeypatch):
    import threading

    import app.main as main
    from fastapi.testclient import TestClient

    def must_not_start(*args, **kwargs):
        raise AssertionError("the HA poller started without a URL and token")

    monkeypatch.setattr(main, "HaPoller", must_not_start)
    with TestClient(main.app) as client:
        assert client.get("/healthz").status_code == 200


def test_lifespan_starts_the_poller_when_configured(monkeypatch):
    import asyncio
    import threading

    import app.main as main
    from fastapi.testclient import TestClient

    started = threading.Event()

    class FakePoller:
        def __init__(self, source) -> None:
            self.source = source

        async def run(self) -> None:
            started.set()
            await asyncio.Event().wait()

    monkeypatch.setattr(main, "HaPoller", FakePoller)
    monkeypatch.setattr(main, "ha_configured", lambda config: True)

    with TestClient(main.app) as client:
        assert started.wait(1.0)
        assert client.get("/healthz").status_code == 200



def test_aclose_leaves_an_injected_client_open(clock, cache):
    client = httpx.AsyncClient(
        transport=httpx.MockTransport(
            lambda request: httpx.Response(200, json=states())
        )
    )
    source = HaSource(
        cache=cache, clock=clock, base_url="http://ha.test", token=TOKEN, client=client
    )

    asyncio.run(source.poll(clock))
    asyncio.run(source.aclose())

    assert client.is_closed is False
    asyncio.run(client.aclose())

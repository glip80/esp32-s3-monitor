"""Process state, the per-source caches and the document builders.

One ``AppState`` exists per hub process. It owns the boot identity, the
monotonic document revision and one ``SectionCache`` per source. The builders
turn those caches into the two wire documents; they never read a source
directly, so a section keeps rendering its last value after the source dies.
"""

import uuid
from collections.abc import Callable
from typing import TypeVar

from pydantic import BaseModel

from .cache import SectionCache, SectionView
from .clock import Clock, FakeClock, SystemClock
from .models import (
    CamerasSection,
    Device,
    DevicesSection,
    MacDisk,
    MacDocument,
    MacMem,
    MacNet,
    MacProc,
    MacSection,
    Notice,
    StateDocument,
    WeatherSection,
)
from .settings import settings

# Contract caps from the global constraints: the firmware allocates for these
# and must never be sent more. ``total``/``active_total`` (and ``proc_total``)
# carry the full counts, so truncation loses no information.
MAX_DEVICES = 32
MAX_CAMERAS = 6
MAX_HOURLY = 24
MAX_NOTICES = 3
MAX_CORES = 16
MAX_PROCS = 8
MAX_NAME_BYTES = 40

# Freshness backstops per source, not the poll cadence. Every source calls
# invalidate() when a fetch fails, so a TTL only catches one that stops
# publishing silently. Every poller sleeps *after* its fetch, so one cycle
# costs interval + fetch time and the backstop has to sit above that: the Mac
# polls every 2 s, HA every 30 s, cameras every 15 s and weather every 15 min.
WEATHER_TTL_S = 1800.0
DEVICES_TTL_S = 45.0
CAMERAS_TTL_S = 20.0
MAC_TTL_S = 3.0

SectionT = TypeVar("SectionT", bound=BaseModel)


def fit_text(value: str, max_bytes: int) -> str:
    """Trim text to a byte budget without splitting a UTF-8 character.

    The contract caps most strings by character count, but the firmware's
    buffers are sized in bytes, so a name of non-ASCII characters can pass
    pydantic validation and still overflow the panel.
    """

    raw = value.encode("utf-8")
    if len(raw) <= max_bytes:
        return value
    return raw[:max_bytes].decode("utf-8", "ignore")


def empty_weather_section() -> WeatherSection:
    """The weather card before any sample exists: schema-valid and empty."""

    return WeatherSection(
        temp_c=0.0,
        tmax_c=0.0,
        tmin_c=0.0,
        humidity=0,
        wind_kmh=0.0,
        code=0,
        hourly=[0.0] * MAX_HOURLY,
        label=fit_text(settings.weather_label, 24),
    )


def empty_devices_section() -> DevicesSection:
    return DevicesSection(total=0, active_total=0, items=[])


def empty_cameras_section() -> CamerasSection:
    return CamerasSection(items=[])


def empty_mac_section() -> MacSection:
    """The Mac card before the first macmon sample."""

    return MacSection(
        seq=0,
        host="",
        os="",
        uptime_s=0,
        load=[0.0, 0.0, 0.0],
        cpu_pct=0.0,
        cores=[],
        core_mhz=[],
        p_count=0,
        gpu_pct=0.0,
        gpu_mhz=0,
        gpu_temp_c=0.0,
        cpu_temp_c=0.0,
        fan_rpm=0,
        pkg_w=0.0,
        mem=MacMem(
            total_kb=0,
            used_kb=0,
            app_kb=0,
            cached_kb=0,
            wired_kb=0,
            compressed_kb=0,
            free_kb=0,
            swap_used_kb=0,
            swap_total_kb=0,
            pressure=0,
        ),
        disk=MacDisk(total_kb=0, free_kb=0),
        net=MacNet(iface="", rx_bps=0, tx_bps=0),
        procs=[],
        proc_total=0,
    )


class _StateClock:
    """Reads whichever clock the app state currently uses.

    The caches publish and the routes build through this adapter, so swapping
    ``app_state.clock`` (a test clock, or ``advance_for_tests``) reaches both
    sides without rebinding every cache.
    """

    def __init__(self, state: "AppState") -> None:
        self._state = state

    def now(self) -> float:
        return self._state.clock.now()


class AppState:
    """Identity of this hub process and the caches sources publish into."""

    def __init__(self, clock: Clock | None = None) -> None:
        self._initial_clock = clock or SystemClock()
        self.clock: Clock = self._initial_clock
        adapter = _StateClock(self)
        self._boot_id = str(uuid.uuid4())
        self._rev = 0
        self.weather = SectionCache[WeatherSection](
            ttl_s=WEATHER_TTL_S, clock=adapter, on_change=self._bump
        )
        self.devices = SectionCache[DevicesSection](
            ttl_s=DEVICES_TTL_S, clock=adapter, on_change=self._bump
        )
        self.cameras = SectionCache[CamerasSection](
            ttl_s=CAMERAS_TTL_S, clock=adapter, on_change=self._bump
        )
        self.mac = SectionCache[MacSection](
            ttl_s=MAC_TTL_S, clock=adapter, on_change=self._bump
        )

    @property
    def boot_id(self) -> str:
        return self._boot_id

    @property
    def rev(self) -> int:
        """Monotonic document counter, advanced by every section change."""

        return self._rev

    def rotate_boot_id(self) -> None:
        """Take a new process identity; documents stop matching any old one."""

        self._boot_id = str(uuid.uuid4())

    def advance_for_tests(self, seconds: float) -> None:
        """Move the hub clock forward without sleeping; tests only."""

        if not isinstance(self.clock, FakeClock):
            self.clock = FakeClock(self.clock.now())
        self.clock.advance(seconds)

    def reset(self) -> None:
        """Return to the empty state a fresh process starts in."""

        self.rotate_boot_id()
        self._rev = 0
        self.clock = self._initial_clock
        for cache in (self.weather, self.devices, self.cameras, self.mac):
            cache.reset()

    def _bump(self) -> None:
        self._rev += 1


class StateBuilder:
    """Merge the caches into the document the panel polls."""

    def __init__(self, state: AppState) -> None:
        self._state = state

    def build(self, now: float) -> StateDocument:
        # Capture identity and revision before stamping sections: a publish
        # landing midway must not leave the document rev describing a mix of
        # old and new section revs.
        boot_id = self._state.boot_id
        rev = self._state.rev
        weather = _stamp(self._state.weather.view(now), empty_weather_section)
        devices = _stamp(self._state.devices.view(now), empty_devices_section)
        cameras = _stamp(self._state.cameras.view(now), empty_cameras_section)
        return StateDocument(
            boot_id=boot_id,
            rev=rev,
            weather=_fit_weather(weather),
            devices=_fit_devices(devices),
            cameras=_fit_cameras(cameras),
            notices=_notices(weather, devices, cameras),
        )


class MacBuilder:
    """The Mac document, same cache semantics as the state document."""

    def __init__(self, state: AppState) -> None:
        self._state = state

    def build(self, now: float) -> MacDocument:
        boot_id = self._state.boot_id
        rev = self._state.rev
        mac = _stamp(self._state.mac.view(now), empty_mac_section)
        return MacDocument(
            boot_id=boot_id,
            rev=rev,
            mac=_fit_mac(mac),
        )


def _stamp(view: SectionView[SectionT], make_empty: Callable[[], SectionT]) -> SectionT:
    """Put the cache's envelope on the last published section."""

    section = make_empty() if view.value is None else view.value
    return section.model_copy(
        update={
            "valid": view.valid,
            "online": view.online,
            "age_s": view.age_s,
            "rev": view.rev,
        }
    )


def _fit_weather(section: WeatherSection) -> WeatherSection:
    return section.model_copy(update={"label": fit_text(section.label, 24)})


def _fit_devices(section: DevicesSection) -> DevicesSection:
    return section.model_copy(
        update={"items": [_fit_device(item) for item in section.items[:MAX_DEVICES]]}
    )


def _fit_device(item: Device) -> Device:
    return item.model_copy(
        update={
            "entity_id": fit_text(item.entity_id, 64),
            "name": fit_text(item.name, MAX_NAME_BYTES),
            "state": fit_text(item.state, 20),
        }
    )


def _fit_cameras(section: CamerasSection) -> CamerasSection:
    return section.model_copy(
        update={
            "items": [
                item.model_copy(
                    update={
                        "id": fit_text(item.id, 32),
                        "name": fit_text(item.name, MAX_NAME_BYTES),
                    }
                )
                for item in section.items[:MAX_CAMERAS]
            ]
        }
    )


def _fit_mac(section: MacSection) -> MacSection:
    return section.model_copy(
        update={
            "host": fit_text(section.host, 24),
            "os": fit_text(section.os, 20),
            "cores": section.cores[:MAX_CORES],
            "core_mhz": section.core_mhz[:MAX_CORES],
            "procs": [_fit_proc(proc) for proc in section.procs[:MAX_PROCS]],
        }
    )


def _fit_proc(proc: MacProc) -> MacProc:
    return proc.model_copy(update={"name": fit_text(proc.name, 21)})


def _notices(
    weather: WeatherSection, devices: DevicesSection, cameras: CamerasSection
) -> list[Notice]:
    """The ticker lines: say which sources are not carrying fresh data."""

    notices: list[Notice] = []
    for name, section in (
        ("Weather", weather),
        ("Devices", devices),
        ("Cameras", cameras),
    ):
        if not section.valid:
            notices.append(Notice(severity="warn", text=f"{name} source offline"))
        elif not section.online:
            notices.append(Notice(severity="warn", text=f"{name} data is stale"))
    return notices[:MAX_NOTICES]


app_state = AppState()
state_builder = StateBuilder(app_state)
mac_builder = MacBuilder(app_state)

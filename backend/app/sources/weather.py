"""Open-Meteo current conditions and the next 24 hourly temperatures.

The panel owns the WMO code → text/icon mapping, so only the numeric code and
the place label cross the wire. The source normalizes the upstream payload to
the contract: exactly 24 finite hourly values, no NaN or Infinity (JSON cannot
carry them). A failed poll keeps the last published section and marks the
source offline; the poller decides when to try again.
"""

import asyncio
import logging
import math
from collections.abc import Awaitable, Callable, Mapping
from zoneinfo import ZoneInfo, ZoneInfoNotFoundError

import httpx

from ..cache import SectionCache
from ..clock import Clock
from ..models import WeatherSection
from ..settings import Settings, settings
from ..state import MAX_HOURLY, app_state, empty_weather_section, fit_text

logger = logging.getLogger(__name__)

FORECAST_URL = "https://api.open-meteo.com/v1/forecast"
POLL_TIMEOUT_S = 10.0
WEATHER_POLL_INTERVAL_S = 900.0
WEATHER_RETRY_INTERVAL_S = 15.0

CURRENT_FIELDS = "temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m"
DAILY_FIELDS = "temperature_2m_max,temperature_2m_min"
HOURLY_FIELDS = "temperature_2m"

# The firmware uses -1 when Open-Meteo sends no code; the panel renders it as
# "unknown" rather than inventing clear skies.
UNKNOWN_CODE = -1


def finite_number(value: object) -> float | None:
    """A finite float, or ``None`` for anything JSON cannot carry.

    ``bool`` is rejected despite being an ``int``; ``NaN`` and the infinities
    would make the FastAPI response invalid JSON, so they normalize to None.
    """

    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    return number if math.isfinite(number) else None


def _block(payload: object, key: str) -> Mapping | None:
    if not isinstance(payload, Mapping):
        return None
    block = payload.get(key)
    return block if isinstance(block, Mapping) else None


def _first_number(block: Mapping | None, key: str) -> float | None:
    """The first array element under ``key``, or None when missing/bad."""

    if block is None:
        return None
    values = block.get(key)
    if not isinstance(values, list) or not values:
        return None
    return finite_number(values[0])


def _hourly_temperatures(block: Mapping | None, fallback: float) -> list[float] | None:
    """Exactly ``MAX_HOURLY`` finite values, or None for an unusable curve.

    A short curve is rejected: the contract pins 24 and the panel draws all of
    them, so padding would fabricate the missing hours. Extra values are
    truncated. A hole inside a full-length curve carries the previous hour (or
    the current temperature for a leading hole), which keeps the sample usable
    without an invented spike.
    """

    if block is None:
        return None
    raw = block.get("temperature_2m")
    if not isinstance(raw, list) or len(raw) < MAX_HOURLY:
        return None
    values: list[float] = []
    carried = fallback
    for entry in raw[:MAX_HOURLY]:
        number = finite_number(entry)
        if number is not None:
            carried = number
        values.append(carried)
    return values


def weather_from_payload(payload: object, *, label: str) -> WeatherSection | None:
    """Normalize one Open-Meteo body, or None when it carries no usable sample.

    The current temperature is the card's headline, so a sample without a
    finite one is rejected outright. The other required numbers fall back the
    way the firmware does: today's max/min to the current temperature, humidity
    to 0, wind to 0, and the WMO code to -1.
    """

    current = _block(payload, "current")
    if current is None:
        return None
    temp_c = finite_number(current.get("temperature_2m"))
    if temp_c is None:
        return None

    daily = _block(payload, "daily")
    tmax_c = _first_number(daily, "temperature_2m_max")
    tmin_c = _first_number(daily, "temperature_2m_min")

    hourly = _hourly_temperatures(_block(payload, "hourly"), temp_c)
    if hourly is None:
        return None

    humidity = finite_number(current.get("relative_humidity_2m"))
    wind = finite_number(current.get("wind_speed_10m"))
    code = finite_number(current.get("weather_code"))

    return WeatherSection(
        temp_c=temp_c,
        tmax_c=temp_c if tmax_c is None else tmax_c,
        tmin_c=temp_c if tmin_c is None else tmin_c,
        humidity=0 if humidity is None else min(100, max(0, int(round(humidity)))),
        wind_kmh=0.0 if wind is None else max(0.0, wind),
        code=UNKNOWN_CODE if code is None else int(code),
        hourly=hourly,
        label=fit_text(label[:24], 24),
    )


class _LiveStateClock:
    """Follow ``app_state.clock`` even when tests swap it under us."""

    def now(self) -> float:
        return app_state.clock.now()


class WeatherSource:
    """Poll Open-Meteo into the weather cache."""

    def __init__(
        self,
        cache: SectionCache[WeatherSection] | None = None,
        clock: Clock | None = None,
        *,
        config: Settings | None = None,
        client: httpx.AsyncClient | None = None,
    ) -> None:
        self._config = config if config is not None else settings
        self._cache = cache if cache is not None else app_state.weather
        self._clock: Clock = clock or _LiveStateClock()
        self._client = client
        self._owns_client = client is None
        self._label = fit_text(self._config.weather_label[:24], 24)
        self._tz = self._resolve_zone()
        self._last_ok = False
        if self._config.weather_tz != self._config.monitor_tz:
            # Once per source: at 15-minute polls this warning would otherwise
            # fill the log. The values themselves are not printed.
            logger.warning(
                "weather_tz differs from monitor_tz; the forecast hours follow "
                "weather_tz"
            )

    @property
    def cache(self) -> SectionCache[WeatherSection]:
        return self._cache

    @property
    def last_poll_ok(self) -> bool:
        """Whether the most recent poll published a usable sample."""

        return self._last_ok

    def _resolve_zone(self) -> ZoneInfo:
        name = self._config.weather_tz or "UTC"
        try:
            return ZoneInfo(name)
        except (ZoneInfoNotFoundError, ValueError):
            logger.warning("weather_tz is not a known IANA zone; using UTC")
            return ZoneInfo("UTC")

    def _params(self) -> dict[str, object]:
        return {
            "latitude": self._config.weather_lat,
            "longitude": self._config.weather_lon,
            "current": CURRENT_FIELDS,
            "daily": DAILY_FIELDS,
            "hourly": HOURLY_FIELDS,
            "forecast_hours": MAX_HOURLY,
            # The request says which zone the hourly labels are in; the values
            # themselves are plain temperatures, so no conversion is needed.
            "timezone": self._tz.key,
        }

    def _client_or_create(self) -> httpx.AsyncClient:
        if self._client is None:
            self._client = httpx.AsyncClient(timeout=POLL_TIMEOUT_S)
        return self._client

    async def aclose(self) -> None:
        """Release the connection pool; an injected client belongs to its owner."""

        if self._client is not None and self._owns_client:
            await self._client.aclose()
        self._client = None

    def _publish_clock(self, now: float | Clock) -> Clock:
        # ``publish`` takes a Clock, never epoch seconds. When the caller hands
        # us a clock (tests do) use it; a float now means "the app's clock".
        if isinstance(now, Clock):
            return now
        return self._clock

    def _empty(self) -> WeatherSection:
        section = empty_weather_section()
        return section.model_copy(update={"label": self._label})

    def _last_or_empty(self, now: float | Clock) -> WeatherSection:
        view = self._cache.view(now)
        return view.value if view.value is not None else self._empty()

    def _failed(self, now: float | Clock) -> WeatherSection:
        self._last_ok = False
        self._cache.invalidate()
        return self._last_or_empty(now)

    async def poll(self, now: float | Clock) -> WeatherSection:
        """Fetch and publish; a failure keeps the last sample and goes offline."""

        try:
            response = await self._client_or_create().get(
                FORECAST_URL, params=self._params(), timeout=POLL_TIMEOUT_S
            )
        except httpx.HTTPError as exc:
            logger.warning("Open-Meteo poll failed: %s", type(exc).__name__)
            return self._failed(now)

        if response.status_code != 200:
            logger.warning(
                "Open-Meteo poll failed with status %d", response.status_code
            )
            return self._failed(now)

        try:
            payload = response.json()
        except (ValueError, TypeError):
            logger.warning("Open-Meteo body is not valid JSON")
            return self._failed(now)

        section = weather_from_payload(payload, label=self._label)
        if section is None:
            logger.warning("Open-Meteo payload has no usable weather sample")
            return self._failed(now)

        self._cache.publish(section, self._publish_clock(now))
        self._last_ok = True
        logger.info(
            "weather: %.1f C, code %d, %d%%, wind %.0f km/h, today %.0f/%.0f",
            section.temp_c,
            section.code,
            section.humidity,
            section.wind_kmh,
            section.tmax_c,
            section.tmin_c,
        )
        return section


class WeatherPoller:
    """The 900 s loop; after a failed poll it retries once after 15 s."""

    def __init__(
        self,
        source: WeatherSource,
        interval_s: float = WEATHER_POLL_INTERVAL_S,
        retry_s: float = WEATHER_RETRY_INTERVAL_S,
        clock: Clock | None = None,
        sleep: Callable[[float], Awaitable[None]] | None = None,
    ) -> None:
        self._source = source
        self._interval_s = interval_s
        self._retry_s = retry_s
        self._clock = clock or _LiveStateClock()
        self._sleep = sleep or asyncio.sleep

    async def poll_once(self) -> bool:
        await self._source.poll(self._clock.now())
        return self._source.last_poll_ok

    async def run(self) -> None:
        while True:
            try:
                ok = await self.poll_once()
            except asyncio.CancelledError:
                raise
            except Exception as exc:  # noqa: BLE001 - the loop must survive a bug
                logger.warning("weather poll loop error: %s", type(exc).__name__)
                ok = False
            await self._sleep(self._interval_s if ok else self._retry_s)


weather_source = WeatherSource()

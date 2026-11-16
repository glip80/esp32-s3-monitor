"""Home Assistant devices: the states poll and the service-call proxy.

The normalization mirrors ``main/net/ha_client.c`` so the panel shows the same
list whichever process feeds it: the same domain-to-kind map, the same
housekeeping suffixes, the same active states and the same ordering. The source
owns its section cache and always publishes a whole ``DevicesSection``; the
document builder stamps the freshness envelope from that cache.
"""

import asyncio
import logging

import httpx
from pydantic import ValidationError

from ..cache import SectionCache
from ..clock import Clock
from ..models import Device, DeviceKind, DevicesSection
from ..settings import Settings, settings
from ..state import MAX_DEVICES, app_state, empty_devices_section, fit_text

logger = logging.getLogger(__name__)

POLL_TIMEOUT_S = 10.0
ACTION_TIMEOUT_S = 5.0
HA_POLL_INTERVAL_S = 30.0

HOUSEKEEPING_SUFFIXES = (
    "_child_lock",
    "_backlight",
    "_update",
    "_pre_release",
    "_do_not_disturb",
)

# The firmware's ``is_active``: "doing something" is per kind, not a flat set
# of state names. An unavailable device is never active; the caller applies
# that gate because the firmware does the same.
_COVER_ACTIVE = frozenset({"open", "opening", "closing"})
_MEDIA_ACTIVE = frozenset({"playing", "paused", "buffering"})
_VACUUM_ACTIVE = frozenset({"cleaning", "returning"})


def is_active(kind: DeviceKind, state: str) -> bool:
    """Mirror ``is_active`` in ``main/net/ha_client.c`` exactly."""

    if kind == "load":
        return state == "on"
    if kind == "cover":
        return state in _COVER_ACTIVE
    if kind == "climate":
        return state != "off"
    if kind == "media":
        return state in _MEDIA_ACTIVE
    if kind == "sensor":
        return state == "on"
    if kind == "lock":
        return state == "unlocked"
    if kind == "vacuum":
        return state in _VACUUM_ACTIVE
    return False

DOMAIN_KINDS: dict[str, DeviceKind] = {
    "switch": "load",
    "light": "load",
    "fan": "load",
    "siren": "load",
    "humidifier": "load",
    "input_boolean": "load",
    "cover": "cover",
    "media_player": "media",
    "climate": "climate",
    "water_heater": "climate",
    "binary_sensor": "sensor",
    "lock": "lock",
    "vacuum": "vacuum",
}

KIND_RANK = {
    "load": 0,
    "cover": 1,
    "media": 2,
    "climate": 3,
    "sensor": 4,
    "lock": 5,
    "vacuum": 6,
}

# Exactly the services the panel's tiles can send, keyed by device kind. The
# sensor card has no buttons, so its set is empty.
ALLOWED_SERVICES: dict[str, set[str]] = {
    "load": {"turn_on", "turn_off"},
    "cover": {"open_cover", "stop_cover", "close_cover"},
    "media": {"media_play", "media_pause", "media_stop"},
    "climate": {"turn_on", "turn_off"},
    "lock": {"lock", "unlock"},
    "vacuum": {"start", "pause", "return_to_base"},
    "sensor": set(),
}

# The state a successful call implies before Home Assistant is read back,
# keyed by kind then service. ``None`` leaves the state alone: a cover stop
# does not move it, and climate has no valid ``on`` state to invent.
OPTIMISTIC_STATE: dict[str, dict[str, str | None]] = {
    "load": {"turn_on": "on", "turn_off": "off"},
    "cover": {"open_cover": "open", "stop_cover": None, "close_cover": "closed"},
    "media": {
        "media_play": "playing",
        "media_pause": "paused",
        "media_stop": "idle",
    },
    "climate": {"turn_on": None, "turn_off": "off"},
    "lock": {"lock": "locked", "unlock": "unlocked"},
    "vacuum": {
        "start": "cleaning",
        "pause": "paused",
        "return_to_base": "returning",
    },
    "sensor": {},
}


class ActionRejected(ValueError):
    """The entity/service pair is not one the panel may send (HTTP 422)."""


class HaActionError(Exception):
    """A service call could not be made at all (HTTP 502)."""

    def __init__(self, code: str, message: str) -> None:
        super().__init__(message)
        self.code = code
        self.message = message


class _LiveStateClock:
    """Follow ``app_state.clock`` even when tests swap it under us."""

    def now(self) -> float:
        return app_state.clock.now()


def ha_configured(config: Settings = settings) -> bool:
    """The poller only runs when both the URL and the token are set."""

    return bool(config.ha_url and config.ha_token)


def split_entity_id(entity_id: str) -> tuple[str, str] | None:
    """``light.kitchen`` -> ``("light", "kitchen")``; ``None`` when malformed."""

    domain, separator, object_id = entity_id.partition(".")
    if not separator or not domain or not object_id:
        return None
    return domain, object_id


def kind_for_entity(entity_id: str) -> DeviceKind | None:
    parsed = split_entity_id(entity_id)
    if parsed is None:
        return None
    return DOMAIN_KINDS.get(parsed[0])


def is_housekeeping(entity_id: str) -> bool:
    return any(
        len(entity_id) > len(suffix) and entity_id.endswith(suffix)
        for suffix in HOUSEKEEPING_SUFFIXES
    )


def device_from_state(entry: object) -> Device | None:
    """One ``/api/states`` object -> the contract's ``Device``, or ``None``.

    Malformed rows, unclassified domains and housekeeping entities are
    dropped; an id longer than the contract allows is dropped rather than
    truncated, because a truncated id can no longer be addressed.
    """

    if not isinstance(entry, dict):
        return None
    entity_id = entry.get("entity_id")
    state = entry.get("state")
    if not isinstance(entity_id, str) or not isinstance(state, str):
        return None
    if len(entity_id) > 64 or is_housekeeping(entity_id):
        return None

    parsed = split_entity_id(entity_id)
    if parsed is None:
        return None
    kind = DOMAIN_KINDS.get(parsed[0])
    if kind is None:
        return None

    attributes = entry.get("attributes")
    friendly = attributes.get("friendly_name") if isinstance(attributes, dict) else None
    name = friendly if isinstance(friendly, str) and friendly else entity_id
    name = fit_text(name[:40], 40)

    available = state not in ("unavailable", "unknown")
    return Device(
        entity_id=entity_id,
        name=name,
        kind=kind,
        state=fit_text(state[:20], 20),
        active=available and is_active(kind, state),
        available=available,
    )


def state_rank(device: Device) -> int:
    """Firmware band: lit 0, idle 1, stopped reporting 2."""

    if not device.available:
        return 2
    return 0 if device.active else 1


def sort_key(device: Device) -> tuple[int, int, str, str]:
    """Stopped reporting last, then lit before idle, then the tile order."""

    return (
        state_rank(device),
        KIND_RANK[device.kind],
        device.name.casefold(),
        device.entity_id,
    )


class HaSource:
    """Poll ``/api/states`` into a devices cache and proxy service calls."""

    def __init__(
        self,
        cache: SectionCache[DevicesSection] | None = None,
        clock: Clock | None = None,
        *,
        base_url: str | None = None,
        token: str | None = None,
        client: httpx.AsyncClient | None = None,
    ) -> None:
        self._cache = cache if cache is not None else app_state.devices
        self._clock: Clock = clock or _LiveStateClock()
        resolved_base = base_url if base_url is not None else settings.ha_url
        resolved_base = resolved_base.strip().rstrip("/")
        if not resolved_base and client is not None:
            # A test client normally carries the fake upstream as its base URL.
            resolved_base = str(client.base_url).strip().rstrip("/")
            if resolved_base in ("http://", "https://"):
                resolved_base = ""
        self._base_url = resolved_base
        self._token = token if token is not None else settings.ha_token
        self._client = client
        self._owns_client = client is None

    @property
    def cache(self) -> SectionCache[DevicesSection]:
        return self._cache

    def _auth_headers(self) -> dict[str, str]:
        return {"Authorization": f"Bearer {self._token}"} if self._token else {}

    def _client_or_create(self) -> httpx.AsyncClient:
        if self._client is None:
            self._client = httpx.AsyncClient(
                headers=self._auth_headers(), timeout=POLL_TIMEOUT_S
            )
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

    async def poll(self, now: float | Clock) -> DevicesSection:
        """Fetch every state, normalize and publish; failure keeps the last."""

        if not self._base_url:
            logger.warning("Home Assistant is not configured; keeping the last devices")
            self._cache.invalidate()
            return self._last_or_empty(now)

        try:
            response = await self._client_or_create().get(
                f"{self._base_url}/api/states",
                timeout=POLL_TIMEOUT_S,
                headers=self._auth_headers(),
            )
        except httpx.HTTPError as exc:
            logger.warning("Home Assistant poll failed: %s", type(exc).__name__)
            self._cache.invalidate()
            return self._last_or_empty(now)

        if response.status_code != 200:
            logger.warning(
                "Home Assistant poll failed with status %d", response.status_code
            )
            self._cache.invalidate()
            return self._last_or_empty(now)

        try:
            payload = response.json()
            if not isinstance(payload, list):
                raise ValueError("states body is not an array")
        except (ValueError, TypeError):
            logger.warning("Home Assistant states body is not valid JSON")
            self._cache.invalidate()
            return self._last_or_empty(now)

        devices = [
            device
            for entry in payload
            if (device := device_from_state(entry)) is not None
        ]
        devices.sort(key=sort_key)
        section = DevicesSection(
            total=len(devices),
            active_total=sum(1 for device in devices if device.active),
            items=devices[:MAX_DEVICES],
        )
        self._cache.publish(section, self._publish_clock(now))
        logger.info(
            "Home Assistant: %d devices, %d active", section.total, section.active_total
        )
        return section

    async def call(self, entity_id: str, service: str, now: float | Clock) -> Device:
        """POST one allowlisted service, update the cache, then re-read it."""

        domain, kind = self._require_action(entity_id, service)
        if not self._base_url:
            raise HaActionError(
                "ha_not_configured", "Home Assistant is not configured"
            )

        client = self._client_or_create()
        url = f"{self._base_url}/api/services/{domain}/{service}"
        try:
            response = await client.post(
                url,
                json={"entity_id": entity_id},
                timeout=ACTION_TIMEOUT_S,
                headers=self._auth_headers(),
            )
            response.raise_for_status()
        except httpx.HTTPStatusError as exc:
            logger.warning(
                "Home Assistant action %s.%s failed with status %d",
                domain,
                service,
                exc.response.status_code,
            )
            raise
        except httpx.HTTPError as exc:
            logger.warning(
                "Home Assistant action %s.%s failed: %s",
                domain,
                service,
                type(exc).__name__,
            )
            raise

        cached = self._find(entity_id, now)
        optimistic = self._optimistic(cached, service) if cached is not None else None
        if optimistic is not None:
            self._publish_item(optimistic, now)

        authoritative = await self._reread(client, entity_id)
        if authoritative is not None:
            self._publish_item(authoritative, now)
            return authoritative
        if optimistic is not None:
            return optimistic

        # The action succeeded but the entity is not in the current page and
        # the re-read failed; describe what the call implied.
        state = OPTIMISTIC_STATE.get(kind, {}).get(service) or ""
        return Device(
            entity_id=entity_id,
            name=fit_text(entity_id[:40], 40),
            kind=kind,
            state=fit_text(state[:20], 20),
            active=bool(state) and is_active(kind, state),
            available=True,
        )

    def _require_action(self, entity_id: str, service: str) -> tuple[str, DeviceKind]:
        parsed = split_entity_id(entity_id)
        if parsed is None:
            raise ActionRejected(f"{entity_id!r} is not an entity id")
        domain = parsed[0]
        kind = DOMAIN_KINDS.get(domain)
        if kind is None:
            raise ActionRejected(f"domain {domain!r} is not a device")
        if service not in ALLOWED_SERVICES.get(kind, frozenset()):
            raise ActionRejected(f"{service!r} is not allowed for {kind}")
        return domain, kind

    def _section(self, now: float | Clock) -> DevicesSection | None:
        return self._cache.view(now).value

    def _last_or_empty(self, now: float | Clock) -> DevicesSection:
        view = self._cache.view(now)
        return view.value if view.value is not None else empty_devices_section()

    def _find(self, entity_id: str, now: float | Clock) -> Device | None:
        section = self._section(now)
        if section is None:
            return None
        return next(
            (item for item in section.items if item.entity_id == entity_id), None
        )

    def _optimistic(self, device: Device, service: str) -> Device:
        state = OPTIMISTIC_STATE.get(device.kind, {}).get(service)
        if state is None:
            return device.model_copy(update={"available": True})
        return device.model_copy(
            update={
                "state": state,
                "active": is_active(device.kind, state),
                "available": True,
            }
        )

    def _publish_item(self, device: Device, now: float | Clock) -> None:
        """Replace one cached item, keeping the full-set totals coherent.

        An action proves Home Assistant answered *this* call, not that the
        ``/api/states`` poll is healthy. Publishing here would stamp a fresh
        age on a stale section, so it happens only while the section is online.
        """

        view = self._cache.view(now)
        if not view.online:
            return
        section = view.value
        if section is None:
            return
        previous = next(
            (item for item in section.items if item.entity_id == device.entity_id), None
        )
        if previous is None:
            return
        items = [
            device if item.entity_id == device.entity_id else item
            for item in section.items
        ]
        active_total = max(
            0, section.active_total + int(device.active) - int(previous.active)
        )
        self._cache.publish(
            section.model_copy(update={"items": items, "active_total": active_total}),
            self._publish_clock(now),
        )

    async def _reread(
        self, client: httpx.AsyncClient, entity_id: str
    ) -> Device | None:
        """Fetch the single entity after a call; failure leaves the optimistic value."""

        try:
            response = await client.get(
                f"{self._base_url}/api/states/{entity_id}",
                timeout=ACTION_TIMEOUT_S,
                headers=self._auth_headers(),
            )
        except httpx.HTTPError as exc:
            logger.info(
                "Home Assistant re-read of %s failed: %s", entity_id, type(exc).__name__
            )
            return None
        if response.status_code != 200:
            logger.info(
                "Home Assistant re-read of %s returned %d",
                entity_id,
                response.status_code,
            )
            return None
        try:
            return device_from_state(response.json())
        except (ValueError, TypeError, ValidationError):
            logger.info("Home Assistant re-read of %s was malformed", entity_id)
            return None


class HaPoller:
    """The 30 s states loop; the source handles its own failure semantics."""

    def __init__(
        self,
        source: HaSource,
        interval_s: float = HA_POLL_INTERVAL_S,
        clock: Clock | None = None,
    ) -> None:
        self._source = source
        self._interval_s = interval_s
        self._clock = clock or _LiveStateClock()

    async def poll_once(self) -> None:
        await self._source.poll(self._clock.now())

    async def run(self) -> None:
        while True:
            try:
                await self.poll_once()
            except asyncio.CancelledError:
                raise
            except Exception as exc:  # noqa: BLE001 - the loop must survive a bug
                logger.warning(
                    "Home Assistant poll loop error: %s", type(exc).__name__
                )
            await asyncio.sleep(self._interval_s)


ha_source = HaSource()

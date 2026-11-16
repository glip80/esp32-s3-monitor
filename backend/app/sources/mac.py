"""macmon metrics: the Mac card's CPU, GPU, memory, disk, net and processes.

``macmon`` serves one JSON document every couple of seconds. The source
normalizes it to the v1 contract: the per-core and process arrays are trimmed
to the firmware caps, ``proc_total`` keeps the full process count, process
names are byte-capped, and missing or non-finite numbers become the contract's
safe default instead of a crash or invalid JSON.

The cache envelope (``valid``/``online``/``age_s``/``rev``) is stamped by the
document builder, never by this source. ``seq`` is the source's own count of
accepted samples: it advances exactly once per published ``MacSection`` and
never on a failed poll. A failed poll calls ``invalidate()``, which keeps the
last sample for the panel and drops only its freshness.
"""

import asyncio
import logging
from collections.abc import Awaitable, Callable, Mapping

import httpx
from pydantic import ValidationError

from ..cache import SectionCache
from ..clock import Clock
from ..models import MacDisk, MacMem, MacNet, MacProc, MacSection
from ..settings import Settings, settings
from ..state import MAX_CORES, MAX_PROCS, app_state, empty_mac_section, fit_text
from .common import CachedSectionSource, StateClock, finite_number

logger = logging.getLogger(__name__)

POLL_TIMEOUT_S = 2.0
MAC_POLL_INTERVAL_S = 2.0

# A macmon that is down (the Mac asleep) fails every 2 s. Log the transition,
# then one reminder every 300 failures (~10 minutes), not 43k lines a day.
FAILURE_LOG_EVERY = 300

# The contract's caps for the two string fields sourced from macmon.
MAX_HOST_CHARS = 24
MAX_OS_CHARS = 20
MAX_PROC_NAME_BYTES = 21

# A body without these cannot fill the card; it is a failed poll, not a
# partially blank section.
REQUIRED_KEYS = ("load", "cpu", "mem", "disk", "net")


def _block(payload: Mapping, key: str) -> Mapping | None:
    block = payload.get(key)
    return block if isinstance(block, Mapping) else None


def _pct(value: object) -> float:
    """A 0..100 percentage; missing and non-finite values become 0."""

    number = finite_number(value)
    return 0.0 if number is None else min(100.0, max(0.0, number))


def _non_negative_float(value: object) -> float:
    number = finite_number(value)
    return 0.0 if number is None else max(0.0, number)


def _non_negative_int(value: object) -> int:
    number = finite_number(value)
    return 0 if number is None else max(0, int(number))


def _load(raw: object) -> list[float] | None:
    """Exactly three non-negative averages, or None when the key is not a list."""

    if not isinstance(raw, list):
        return None
    values = [finite_number(entry) for entry in raw[:3]]
    values.extend([None] * (3 - len(values)))
    return [0.0 if value is None else max(0.0, value) for value in values]


def _cores(raw: object) -> list[float]:
    if not isinstance(raw, list):
        return []
    return [_pct(entry) for entry in raw[:MAX_CORES]]


def _core_mhz(raw: object) -> list[int]:
    if not isinstance(raw, list):
        return []
    return [_non_negative_int(entry) for entry in raw[:MAX_CORES]]


def _procs(raw: object) -> list[MacProc]:
    """At most eight rows; the raw table is never copied past the cap."""

    if not isinstance(raw, list):
        return []
    procs: list[MacProc] = []
    for entry in raw[:MAX_PROCS]:
        if not isinstance(entry, Mapping):
            continue
        name = entry.get("name")
        if not isinstance(name, str):
            name = ""
        else:
            name = fit_text(name[:MAX_PROC_NAME_BYTES], MAX_PROC_NAME_BYTES)
        procs.append(
            MacProc(
                pid=_non_negative_int(entry.get("pid")),
                name=name,
                cpu=_non_negative_float(entry.get("cpu")),
                mem_kb=_non_negative_int(entry.get("mem_kb")),
            )
        )
    return procs


def _mem(block: Mapping) -> MacMem:
    return MacMem(
        total_kb=_non_negative_int(block.get("total_kb")),
        used_kb=_non_negative_int(block.get("used_kb")),
        app_kb=_non_negative_int(block.get("app_kb")),
        cached_kb=_non_negative_int(block.get("cached_kb")),
        wired_kb=_non_negative_int(block.get("wired_kb")),
        compressed_kb=_non_negative_int(block.get("compressed_kb")),
        free_kb=_non_negative_int(block.get("free_kb")),
        swap_used_kb=_non_negative_int(block.get("swap_used_kb")),
        swap_total_kb=_non_negative_int(block.get("swap_total_kb")),
        pressure=min(100, _non_negative_int(block.get("pressure"))),
    )


def _disk(block: Mapping) -> MacDisk:
    return MacDisk(
        total_kb=_non_negative_int(block.get("total_kb")),
        free_kb=_non_negative_int(block.get("free_kb")),
    )


def _net(block: Mapping) -> MacNet:
    iface = block.get("iface")
    return MacNet(
        iface=iface if isinstance(iface, str) else "",
        rx_bps=_non_negative_int(block.get("rx_bps")),
        tx_bps=_non_negative_int(block.get("tx_bps")),
    )


def _text(value: object, max_chars: int, max_bytes: int) -> str:
    if not isinstance(value, str):
        return ""
    return fit_text(value[:max_chars], max_bytes)


def mac_from_payload(payload: object, *, seq: int = 0) -> MacSection | None:
    """Normalize one macmon body, or None when it carries no usable sample.

    A missing block (memory, disk, net, load, cpu) makes the whole sample null:
    the contract has no nullable numbers, and a card with a missing headline
    would invent data. A missing field *inside* a block is normalized to the
    contract's zero default, which is what the firmware renders as "--".
    """

    if not isinstance(payload, Mapping):
        return None
    if payload.get("ok") is False:
        return None
    if any(key not in payload for key in REQUIRED_KEYS):
        return None

    load = _load(payload.get("load"))
    mem = _block(payload, "mem")
    disk = _block(payload, "disk")
    net = _block(payload, "net")
    if load is None or mem is None or disk is None or net is None:
        return None

    raw_procs = payload.get("procs")
    if "proc_total" in payload:
        proc_total = _non_negative_int(payload.get("proc_total"))
    else:
        proc_total = len(raw_procs) if isinstance(raw_procs, list) else 0

    try:
        return MacSection(
            seq=max(0, int(seq)),
            host=_text(payload.get("host"), MAX_HOST_CHARS, MAX_HOST_CHARS),
            os=_text(payload.get("os"), MAX_OS_CHARS, MAX_OS_CHARS),
            uptime_s=_non_negative_int(payload.get("uptime_s")),
            load=load,
            cpu_pct=_pct(payload.get("cpu")),
            cores=_cores(payload.get("cores")),
            core_mhz=_core_mhz(payload.get("core_mhz")),
            p_count=_non_negative_int(payload.get("p_count")),
            gpu_pct=_pct(payload.get("gpu")),
            gpu_mhz=_non_negative_int(payload.get("gpu_mhz")),
            gpu_temp_c=_non_negative_float(payload.get("gpu_temp")),
            cpu_temp_c=_non_negative_float(payload.get("cpu_temp")),
            fan_rpm=_non_negative_int(payload.get("fan_rpm")),
            pkg_w=_non_negative_float(payload.get("pkg_w")),
            mem=_mem(mem),
            disk=_disk(disk),
            net=_net(net),
            procs=_procs(raw_procs),
            proc_total=proc_total,
        )
    except ValidationError:
        logger.warning("macmon payload does not fit the contract; ignoring it")
        return None


def mac_configured(config: Settings = settings) -> bool:
    """The poller only runs when a macmon URL is configured."""

    return bool(config.macmon_url.strip())


class MacSource(CachedSectionSource[MacSection]):
    """Poll ``settings.macmon_url`` into the mac cache."""

    def __init__(
        self,
        cache: SectionCache[MacSection] | None = None,
        clock: Clock | None = None,
        *,
        url: str | None = None,
        config: Settings | None = None,
        client: httpx.AsyncClient | None = None,
    ) -> None:
        config = config if config is not None else settings
        self._cache = cache if cache is not None else app_state.mac
        self._clock: Clock = clock or StateClock(lambda: app_state.clock)
        resolved = url if url is not None else config.macmon_url
        self._url = resolved.strip()
        self._client = client
        self._owns_client = client is None
        self._last_ok = False
        self._failures = 0
        self._seq = 0

    @property
    def cache(self) -> SectionCache[MacSection]:
        return self._cache

    @property
    def seq(self) -> int:
        """The sequence number of the last accepted sample (0 before any)."""

        return self._seq

    @property
    def last_poll_ok(self) -> bool:
        """Whether the most recent poll published a usable sample."""

        return self._last_ok

    def _client_or_create(self) -> httpx.AsyncClient:
        if self._client is None:
            self._client = httpx.AsyncClient(timeout=POLL_TIMEOUT_S)
        return self._client

    async def aclose(self) -> None:
        """Release the connection pool; an injected client belongs to its owner."""

        if self._client is not None and self._owns_client:
            await self._client.aclose()
            self._client = None

    def _empty(self) -> MacSection:
        return empty_mac_section()

    def _failed(
        self, now: float | Clock, message: str, *args: object
    ) -> MacSection:
        """Count one failed poll, log it if due, and keep the last sample.

        macmon down is a steady state (the Mac sleeps), so only the first
        failure of a streak and every ``FAILURE_LOG_EVERY``-th after it warn.
        """

        self._last_ok = False
        self._failures += 1
        if self._failures == 1 or self._failures % FAILURE_LOG_EVERY == 0:
            logger.warning(message, *args)
        return self._keep_last(now)

    async def poll(self, now: float | Clock) -> MacSection:
        """Fetch and publish; a failure keeps the last sample and goes offline."""

        if not self._url:
            return self._failed(
                now, "macmon is not configured; keeping the last mac sample"
            )
        if not self._url.lower().startswith(("http://", "https://")):
            # A scheme-less MACMON_URL would raise deep inside httpx, after the
            # mock transport has already made a response; fail it as config.
            return self._failed(now, "macmon URL is not an http(s) URL")

        try:
            response = await self._client_or_create().get(
                self._url, timeout=POLL_TIMEOUT_S
            )
        except (httpx.HTTPError, httpx.InvalidURL) as exc:
            return self._failed(now, "macmon poll failed: %s", type(exc).__name__)

        if response.status_code != 200:
            return self._failed(
                now, "macmon poll failed with status %d", response.status_code
            )

        try:
            payload = response.json()
        except (ValueError, TypeError):
            return self._failed(now, "macmon body is not valid JSON")

        section = mac_from_payload(payload, seq=self._seq + 1)
        if section is None:
            return self._failed(now, "macmon payload has no usable sample")

        # ``publish`` takes a Clock, never epoch seconds: the app-state clock
        # (or the test clock injected as this source's clock) stamps the age.
        self._cache.publish(section, self._clock)
        self._seq = section.seq
        self._last_ok = True
        if self._failures:
            logger.info("macmon recovered after %d failed polls", self._failures)
            self._failures = 0
        logger.debug(
            "macmon: %.1f%% cpu, %.1f%% gpu, %d cores, %d procs",
            section.cpu_pct,
            section.gpu_pct,
            len(section.cores),
            section.proc_total,
        )
        return section


class MacPoller:
    """The fixed 2 s loop; the 3 s TTL backstops a source that never publishes."""

    def __init__(
        self,
        source: MacSource,
        interval_s: float = MAC_POLL_INTERVAL_S,
        clock: Clock | None = None,
        sleep: Callable[[float], Awaitable[None]] | None = None,
    ) -> None:
        self._source = source
        self._interval_s = interval_s
        self._clock = clock or StateClock(lambda: app_state.clock)
        self._sleep = sleep or asyncio.sleep

    async def poll_once(self) -> bool:
        await self._source.poll(self._clock.now())
        return self._source.last_poll_ok

    async def run(self) -> None:
        while True:
            try:
                await self.poll_once()
            except asyncio.CancelledError:
                raise
            except Exception as exc:  # noqa: BLE001 - the loop must survive a bug
                logger.warning("macmon poll loop error: %s", type(exc).__name__)
            await self._sleep(self._interval_s)


mac_source = MacSource()

"""The panel board: its ``/api/metrics`` health and the ``/update`` OTA proxy.

The hub is the only client of the board's HTTPS server. The board advertises
``esp32-panel.local`` for a browser, but Docker Desktop's resolver does not
reliably answer that mDNS name, so the source uses the reserved IP in
``PANEL_BASE_URL`` and the certificate's IP SAN. The shared ``PANEL_TOKEN``
travels in ``X-Panel-Token``; the local CA in ``CA_CERTFILE`` verifies the
board.

A successful upload reboots the board. The reset can cut the response off after
the bytes were already written, so a read-side reset is an accepted upload, not
a failure. The version is then watched for 60 s: a new version is ``updated``,
the old version still answering is ``rolled_back`` (the bootloader reverted the
pending image) and a board that never comes back is ``unknown``.

Nothing here logs a token or puts one in an exception message: the log lines
carry only event names and HTTP status codes.
"""

import asyncio
import logging
import ssl
from collections.abc import Awaitable, Callable, Mapping
from typing import Literal

import httpx
from pydantic import BaseModel, ConfigDict, Field, ValidationError

from ..clock import Clock
from ..settings import Settings, settings
from ..state import app_state
from .common import StateClock, finite_number

logger = logging.getLogger(__name__)

# The panel asks for its status every few seconds; the board's health moves
# slower than the Mac's, so 5 s is enough and keeps the little HTTPS server
# quiet.
BOARD_POLL_INTERVAL_S = 5.0

# A metrics body is tiny; a hung board must not hold the poller for long.
METRICS_TIMEOUT_S = 2.0

# The upload timeout scales with the body: the endpoint accepts 4 MiB, and a
# slow Wi-Fi link at roughly 20 kB/s needs about 210 s for that. The current
# 1.4 MiB image gets about 73 s. The floor covers connection setup and a slow
# first chunk.
OTA_MIN_UPLOAD_TIMEOUT_S = 30.0
OTA_UPLOAD_BYTES_PER_SECOND = 20_000.0

# After the upload the board reboots (about a second) and boots the new slot.
# The rollback decision needs the full window, so a board that keeps answering
# with the old version is only called rolled back at the deadline.
OTA_VERIFY_TIMEOUT_S = 60.0
OTA_VERIFY_INTERVAL_S = 1.0

# Three missed 5 s polls mark the board offline; the last sample stays for the
# panel, only its freshness is lost.
BOARD_TTL_S = 15.0

# The OTA slots are 4 MiB each; a larger body can never be a valid image.
MAX_OTA_BYTES = 4 * 1024 * 1024

# A board that is unplugged fails every 5 s forever. Log the transition, then
# one reminder every 5 minutes (60 failures), not 17k lines a day.
FAILURE_LOG_EVERY = 60

# The contract's string caps for the fields shown on the device panel.
MAX_VERSION_CHARS = 32
MAX_PARTITION_CHARS = 16
MAX_IP_CHARS = 39


def _seconds(now: float | Clock) -> float:
    return now.now() if isinstance(now, Clock) else float(now)


def _text(value: object, max_chars: int) -> str:
    if not isinstance(value, str):
        return ""
    return value[:max_chars]


def _optional_int(value: object) -> int | None:
    """A finite integer, or None for the ``null`` the board sends when invalid."""

    number = finite_number(value)
    return None if number is None else int(number)


def _non_negative_int(value: object) -> int:
    number = finite_number(value)
    return 0 if number is None else max(0, int(number))


def ota_upload_timeout(image_size: int) -> float:
    """The upload timeout for one body: a 30 s floor, scaled for 4 MiB."""

    return max(OTA_MIN_UPLOAD_TIMEOUT_S, image_size / OTA_UPLOAD_BYTES_PER_SECOND)


class BoardStatus(BaseModel):
    """One board health sample, as ``GET /api/v1/device`` returns it."""

    model_config = ConfigDict(extra="forbid")

    online: bool = False
    version: str = ""
    partition: str = ""
    ip: str = ""
    heap_free_kb: int | None = Field(default=None, ge=0)
    psram_free_kb: int | None = Field(default=None, ge=0)
    rssi_dbm: int | None = None
    uptime_s: int = Field(default=0, ge=0)

    # Seconds since the last successful poll. None means the board has never
    # answered in this process.
    age_s: int | None = Field(default=None, ge=0)


class OtaResult(BaseModel):
    """What became of one firmware upload."""

    status: Literal["updated", "rolled_back", "unknown"]
    from_version: str = ""
    to_version: str | None = None
    waited_s: float = Field(default=0.0, ge=0)


class BoardError(Exception):
    """The board could not complete a request the hub asked of it."""


class BoardUnauthorized(BoardError):
    """The board answered 401: the hub's panel token is wrong or missing."""


class BoardUnavailable(BoardError):
    """The board could not be reached, or answered an unusable body."""


class BoardTimeout(BoardError):
    """The board did not finish receiving the image before the upload timeout."""


class BoardRejected(BoardError):
    """The board answered a non-2xx status to the upload itself."""

    def __init__(self, status_code: int) -> None:
        super().__init__(f"board rejected the upload with status {status_code}")
        self.status_code = status_code


def board_from_payload(payload: object) -> BoardStatus | None:
    """Normalize one ``/api/metrics`` body, or None when it carries no sample.

    The board sends ``null`` for a metric it has not sampled yet; those stay
    None instead of inventing a zero. ``version`` is required because the OTA
    verdict compares it before and after the reboot.
    """

    if not isinstance(payload, Mapping):
        return None
    if payload.get("ok") is False:
        return None
    version = payload.get("version")
    if not isinstance(version, str) or not version:
        return None

    try:
        return BoardStatus(
            online=True,
            version=_text(version, MAX_VERSION_CHARS),
            partition=_text(payload.get("partition"), MAX_PARTITION_CHARS),
            ip=_text(payload.get("ip"), MAX_IP_CHARS),
            heap_free_kb=_optional_int(payload.get("heap_free_kb")),
            psram_free_kb=_optional_int(payload.get("psram_free_kb")),
            rssi_dbm=_optional_int(payload.get("rssi_dbm")),
            uptime_s=_non_negative_int(payload.get("uptime_s")),
            age_s=0,
        )
    except ValidationError:
        logger.warning("board metrics do not fit the device shape; ignoring them")
        return None


def board_configured(config: Settings = settings) -> bool:
    """The poller runs only when both the address and the shared token exist."""

    return bool(config.panel_base_url.strip() and config.panel_token.strip())


class BoardSource:
    """Poll the board's metrics and push images to its ``/update``."""

    def __init__(
        self,
        clock: Clock | None = None,
        *,
        base_url: str | None = None,
        token: str | None = None,
        ca_certfile: str | None = None,
        config: Settings | None = None,
        client: httpx.AsyncClient | None = None,
        sleep: Callable[[float], Awaitable[None]] | None = None,
    ) -> None:
        config = config if config is not None else settings
        self._clock: Clock = clock or StateClock(lambda: app_state.clock)
        base = base_url if base_url is not None else config.panel_base_url
        # A trailing slash would make httpx's base_url merge produce "//api";
        # keep one canonical spelling of the address.
        self._base_url = base.strip().rstrip("/")
        self._token = (token if token is not None else config.panel_token).strip()
        self._ca_certfile = (
            ca_certfile if ca_certfile is not None else config.ca_certfile
        ).strip()
        self._client = client
        self._owns_client = client is None
        self._sleep = sleep or asyncio.sleep
        self._last_ok = False
        self._last_unauthorized = False
        self._failures = 0
        self._last_seen_at: float | None = None
        self._last_sample = BoardStatus()
        # A reboot makes metrics fail for a few seconds; that is expected
        # during an OTA verification, so the failure streak stays quiet.
        self._verifying = False
        # A missing CA with a configured board is a startup misconfiguration;
        # warn once, not on every 5 s poll.
        self._warned_missing_ca = False

    @property
    def base_url(self) -> str:
        return self._base_url

    @property
    def ca_certfile(self) -> str:
        return self._ca_certfile

    @property
    def last_poll_ok(self) -> bool:
        """Whether the most recent poll published a usable sample."""

        return self._last_ok

    def _make_client(self) -> httpx.AsyncClient:
        if self._base_url and not self._ca_certfile and not self._warned_missing_ca:
            # The board presents the local CA; the system store does not trust
            # it, so every poll will fail until CA_CERTFILE is set. Say so
            # once, without echoing the address or the token.
            logger.warning(
                "CA_CERTFILE is empty while PANEL_BASE_URL is set; "
                "the board's local CA is not trusted and the poll will fail"
            )
            self._warned_missing_ca = True
        # An unset CA means the system trust store; the board on the LAN uses
        # the local CA, so production always sets this. httpx deprecated
        # ``verify=<path>``, so the configured CA becomes a context. A missing
        # file raises OSError here, which poll() reports as a failed poll.
        verify: ssl.SSLContext | bool = True
        if self._ca_certfile:
            verify = ssl.create_default_context(cafile=self._ca_certfile)
        return httpx.AsyncClient(
            base_url=self._base_url,
            verify=verify,
            timeout=METRICS_TIMEOUT_S,
            # The request carries the shared panel token to a reserved LAN
            # address: never route it through HTTPS_PROXY/ALL_PROXY or read a
            # .netrc for it.
            trust_env=False,
        )

    def _client_or_create(self) -> httpx.AsyncClient:
        if self._client is None:
            self._client = self._make_client()
        return self._client

    async def aclose(self) -> None:
        """Release the pool; an injected client belongs to its owner."""

        if self._client is not None and self._owns_client:
            await self._client.aclose()
            self._client = None

    def _headers(self, content_length: int | None = None) -> dict[str, str]:
        headers: dict[str, str] = {}
        if self._token:
            headers["X-Panel-Token"] = self._token
        if content_length is not None:
            # The board's handler refuses a body without this (the reboot
            # firmware reads req->content_len before esp_ota_write).
            headers["Content-Length"] = str(content_length)
            headers["Content-Type"] = "application/octet-stream"
        return headers

    def _status(self, now: float) -> BoardStatus:
        if self._last_seen_at is None:
            return BoardStatus(online=False, age_s=None)
        age = max(0, round(now - self._last_seen_at))
        online = self._last_ok and age <= BOARD_TTL_S
        return self._last_sample.model_copy(update={"online": online, "age_s": age})

    def status(self, now: float | Clock | None = None) -> BoardStatus:
        """The last sample with its freshness recomputed at ``now``."""

        current = self._clock.now() if now is None else _seconds(now)
        return self._status(current)

    def _failed(self, now: float, message: str, *args: object) -> BoardStatus:
        self._last_ok = False
        self._failures += 1
        if not self._verifying and (
            self._failures == 1 or self._failures % FAILURE_LOG_EVERY == 0
        ):
            logger.warning(message, *args)
        return self._status(now)

    async def poll(self, now: float | Clock) -> BoardStatus:
        """Fetch ``/api/metrics``; a failure keeps the last sample, offline."""

        current = _seconds(now)
        if not self._base_url:
            return self._failed(
                current, "PANEL_BASE_URL is not configured; keeping the last status"
            )
        if not self._base_url.lower().startswith("https://"):
            # The board serves TLS only; a plain-http URL is a config mistake,
            # not a board failure, and must not be attempted.
            return self._failed(current, "PANEL_BASE_URL is not an https URL")

        try:
            response = await self._client_or_create().get(
                "/api/metrics",
                headers=self._headers(),
                timeout=METRICS_TIMEOUT_S,
            )
        except (httpx.HTTPError, httpx.InvalidURL, OSError) as exc:
            self._last_unauthorized = False
            return self._failed(
                current, "board metrics poll failed: %s", type(exc).__name__
            )

        if response.status_code == 401:
            self._last_unauthorized = True
            return self._failed(current, "board metrics rejected the hub token (401)")
        self._last_unauthorized = False
        if response.status_code != 200:
            return self._failed(
                current, "board metrics failed with status %d", response.status_code
            )

        try:
            payload = response.json()
        except (ValueError, TypeError):
            return self._failed(current, "board metrics body is not valid JSON")

        sample = board_from_payload(payload)
        if sample is None:
            return self._failed(current, "board metrics has no usable sample")

        self._last_sample = sample
        self._last_seen_at = current
        self._last_ok = True
        if self._failures and not self._verifying:
            logger.info("board recovered after %d failed polls", self._failures)
        self._failures = 0
        logger.debug(
            "board: %s on %s, heap %s KiB, psram %s KiB, rssi %s dBm",
            sample.version,
            sample.partition or "?",
            sample.heap_free_kb,
            sample.psram_free_kb,
            sample.rssi_dbm,
        )
        return sample.model_copy(update={"online": True, "age_s": 0})

    async def ota(self, image: bytes) -> OtaResult:
        """Upload one image to ``/update`` and watch the reboot's verdict.

        Raises BoardUnauthorized for a missing/wrong panel token,
        BoardUnavailable when the board cannot be reached before the upload,
        BoardTimeout when the body stops flowing, and BoardRejected when the
        board refuses the image itself.
        """

        if not self._token:
            raise BoardUnauthorized("no panel token is configured")

        before = await self.poll(self._clock.now())
        if not before.online:
            if self._last_unauthorized:
                raise BoardUnauthorized("the board rejected the hub token")
            raise BoardUnavailable("the board is unreachable")

        started = self._clock.now()
        try:
            response = await self._client_or_create().post(
                "/update",
                content=image,
                headers=self._headers(content_length=len(image)),
                # The write scales with the body, but connecting to a board
                # that is off must still fail in the metrics timeout, not
                # after the whole upload budget.
                timeout=httpx.Timeout(
                    ota_upload_timeout(len(image)), connect=METRICS_TIMEOUT_S
                ),
            )
        except (httpx.ReadError, httpx.ReadTimeout, httpx.RemoteProtocolError):
            # The reboot cut the response after the body was written. The
            # metrics watch below is the authority on whether it took.
            pass
        except httpx.WriteTimeout as exc:
            # The body stopped flowing: the board is there but did not take it.
            raise BoardTimeout(f"the upload timed out: {type(exc).__name__}") from None
        except (httpx.HTTPError, httpx.InvalidURL, OSError) as exc:
            raise BoardUnavailable(f"the upload failed: {type(exc).__name__}") from None
        else:
            if response.status_code == 401:
                logger.warning("board rejected the firmware upload with 401")
                raise BoardUnauthorized("the board rejected the hub token")
            if response.status_code >= 400:
                raise BoardRejected(response.status_code)

        return await self._await_boot(before, started)

    async def _await_boot(self, before: BoardStatus, started: float) -> OtaResult:
        """Poll metrics until the board boots another version or partition.

        The two OTA slots alternate, so a rebuilt image with the same version
        string still changes ``partition`` (ota_0 <-> ota_1). Only a board
        whose version *and* partition both stayed the same was rolled back.
        """

        deadline = started + OTA_VERIFY_TIMEOUT_S
        last: BoardStatus | None = None
        self._verifying = True
        try:
            while self._clock.now() < deadline:
                status = await self.poll(self._clock.now())
                if status.online:
                    last = status
                    if (
                        status.version != before.version
                        or status.partition != before.partition
                    ):
                        return OtaResult(
                            status="updated",
                            from_version=before.version,
                            to_version=status.version,
                            waited_s=round(self._clock.now() - started, 1),
                        )
                remaining = deadline - self._clock.now()
                await self._sleep(min(OTA_VERIFY_INTERVAL_S, max(0.0, remaining)))
        finally:
            self._verifying = False

        # Any change returned above, so the window closed with the same version
        # and partition still answering: the new slot failed its pending-verify
        # and the bootloader reverted it. A board that never answered again
        # gives no verdict at all.
        if last is None:
            return OtaResult(
                status="unknown",
                from_version=before.version,
                to_version=None,
                waited_s=round(self._clock.now() - started, 1),
            )
        return OtaResult(
            status="rolled_back",
            from_version=before.version,
            to_version=last.version,
            waited_s=round(self._clock.now() - started, 1),
        )


class BoardPoller:
    """The fixed 5 s metrics loop."""

    def __init__(
        self,
        source: BoardSource,
        interval_s: float = BOARD_POLL_INTERVAL_S,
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
                logger.warning("board poll loop error: %s", type(exc).__name__)
            await self._sleep(self._interval_s)


board_source = BoardSource()

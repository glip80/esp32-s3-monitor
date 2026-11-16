"""``GET /api/v1/device`` and ``POST /api/v1/device/ota``: the board via the hub.

The panel never talks to the board. GET reports the last sample the 5 s poller
published; the OTA route accepts a raw application image, forwards it with an
explicit ``Content-Length`` (the board refuses a chunked body) and reports what
the reboot did.

Every failure uses the contract's error envelope with a fixed message: neither
the panel token nor the board address can reach a response body or a log line.
A board 401 becomes a 502 for the panel, because the panel's own hub token was
valid and the fault is in the hub-to-board configuration.
"""

import logging
import threading

from fastapi import APIRouter, Depends, Request
from fastapi.responses import JSONResponse
from starlette.requests import ClientDisconnect

from ..auth import require_token
from ..sources.board import (
    MAX_OTA_BYTES,
    BoardRejected,
    BoardTimeout,
    BoardUnauthorized,
    BoardUnavailable,
    board_source,
)
from ..state import app_state

logger = logging.getLogger(__name__)

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])

# One update at a time. A threading lock rather than asyncio.Lock because the
# route can run under more than one event loop (tests do) and the check must be
# non-blocking: a second upload is told 409 at once, never queued behind a 60 s
# verification.
_ota_lock = threading.Lock()

# The panel's upload is capped before it is buffered, at exactly the board's own
# slot size: a larger body cannot be a valid image.
MAX_UPLOAD_BYTES = MAX_OTA_BYTES


def _error(status_code: int, code: str, message: str) -> JSONResponse:
    return JSONResponse(
        status_code=status_code,
        content={"ok": False, "error": {"code": code, "message": message}},
    )


class _ImageTooLarge(Exception):
    """The request body exceeds the OTA slot."""


class _EmptyImage(Exception):
    """The request body carries no image."""


async def _read_image(request: Request) -> bytes:
    """Buffer at most one OTA slot of raw bytes.

    The declared length is checked first so an oversized upload is refused
    before it is read; the stream is capped as well because a chunked request
    (or a lying header) has no trustworthy length until it ends.
    """

    declared = request.headers.get("content-length")
    if declared is not None:
        try:
            if int(declared) > MAX_UPLOAD_BYTES:
                raise _ImageTooLarge
        except ValueError:
            pass

    image = bytearray()
    async for chunk in request.stream():
        image.extend(chunk)
        if len(image) > MAX_UPLOAD_BYTES:
            raise _ImageTooLarge
    if not image:
        raise _EmptyImage
    return bytes(image)


@router.get("/device")
def read_device() -> JSONResponse:
    """The last board sample; always 200, like every freshness-carrying card."""

    status = board_source.status(app_state.clock.now())
    return JSONResponse(
        content=status.model_dump(mode="json"),
        headers={"Cache-Control": "no-store"},
    )


@router.post("/device/ota")
async def upload_firmware(request: Request) -> JSONResponse:
    """Forward one raw image and wait for the board to boot it.

    The body is capped at ``MAX_UPLOAD_BYTES`` before it is buffered. The
    request then stays open for the upload plus the boot verification; the
    timeout arithmetic lives in ``app.sources.board`` (``ota_upload_timeout``
    and ``OTA_VERIFY_TIMEOUT_S``), so the caller's timeout must exceed what
    those constants compute. A second upload while one is running is 409
    ``ota_in_progress``.
    """

    if not _ota_lock.acquire(blocking=False):
        return _error(409, "ota_in_progress", "another firmware update is running")
    try:
        return await _ota_response(request)
    finally:
        _ota_lock.release()


async def _ota_response(request: Request) -> JSONResponse:
    try:
        image = await _read_image(request)
    except _ImageTooLarge:
        slot_mib = MAX_UPLOAD_BYTES // (1024 * 1024)
        return _error(
            413, "ota_too_large", f"firmware image is larger than {slot_mib} MiB"
        )
    except _EmptyImage:
        return _error(400, "empty_image", "no firmware image in the body")
    except ClientDisconnect:
        return _error(400, "upload_aborted", "the upload was interrupted")

    try:
        result = await board_source.ota(image)
    except BoardUnauthorized:
        return _error(502, "board_unauthorized", "the board rejected the hub token")
    except BoardTimeout:
        return _error(504, "ota_timeout", "the board did not finish the upload in time")
    except BoardUnavailable:
        return _error(502, "board_unavailable", "the board is unreachable")
    except BoardRejected as exc:
        logger.warning(
            "board rejected the firmware upload with status %d", exc.status_code
        )
        return _error(
            502, "ota_rejected", f"the board rejected the image ({exc.status_code})"
        )

    return JSONResponse(
        content={"ok": True, "ota": result.model_dump(mode="json")},
        headers={"Cache-Control": "no-store"},
    )

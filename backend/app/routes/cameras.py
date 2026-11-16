"""GET /api/v1/cameras/{cam_id}/frame.jpg: one still through the hub.

The panel never talks to the cam-dashboard: the hub checks the id against the
overview it already holds and proxies the JPEG. An unknown id is a 404 and an
upstream failure is a 502 with a fixed message, so no dashboard URL, Basic
header or credential can reach the panel or the log.
"""

from fastapi import APIRouter, Depends
from fastapi.responses import JSONResponse, Response

from ..auth import require_token
from ..sources.cameras import (
    CameraFrameError,
    UnknownCamera,
    camera_source,
)

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])


def _error(status_code: int, code: str, message: str) -> JSONResponse:
    return JSONResponse(
        status_code=status_code,
        content={"ok": False, "error": {"code": code, "message": message}},
    )


@router.get("/cameras/{cam_id}/frame.jpg")
async def read_frame(cam_id: str) -> Response:
    try:
        jpeg = await camera_source.frame(cam_id)
    except UnknownCamera:
        return _error(404, "unknown_camera", "no such camera")
    except CameraFrameError:
        return _error(502, "camera_unavailable", "camera frame unavailable")

    return Response(
        content=jpeg,
        media_type="image/jpeg",
        headers={
            "Content-Length": str(len(jpeg)),
            "Cache-Control": "no-store",
        },
    )

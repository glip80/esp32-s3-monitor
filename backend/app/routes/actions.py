"""POST /api/v1/actions: the panel's one write path.

The UI names only the action ("turn_off", "open_cover"); the domain comes from
the entity id and the pair is checked against the same allowlist the firmware
uses. The service call goes to Home Assistant, the device cache takes an
optimistic value, and the single-entity re-read replaces it with the truth.
"""

import httpx
from fastapi import APIRouter, Depends
from fastapi.responses import JSONResponse
from pydantic import BaseModel, ConfigDict, Field

from ..auth import require_token
from ..sources.ha import ActionRejected, HaActionError, ha_source
from ..state import app_state

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])


class ActionRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")

    entity_id: str = Field(max_length=64)
    service: str = Field(max_length=24)


def _error(status_code: int, code: str, message: str) -> JSONResponse:
    return JSONResponse(
        status_code=status_code,
        content={"ok": False, "error": {"code": code, "message": message}},
    )


@router.post("/actions")
async def perform_action(body: ActionRequest) -> JSONResponse:
    try:
        item = await ha_source.call(body.entity_id, body.service, app_state.clock)
    except ActionRejected:
        return _error(
            422, "invalid_action", "service is not allowed for this entity"
        )
    except HaActionError as exc:
        return _error(502, exc.code, exc.message)
    except httpx.TimeoutException:
        return _error(502, "ha_timeout", "Home Assistant did not answer in time")
    except httpx.HTTPError:
        return _error(502, "ha_unavailable", "Home Assistant call failed")

    return JSONResponse(content={"ok": True, "item": item.model_dump(mode="json")})

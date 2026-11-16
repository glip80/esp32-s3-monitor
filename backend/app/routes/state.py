"""GET /api/v1/state: the document the panel renders.

Always 200: ``online`` and ``age_s`` change with the clock alone, so a 304
would freeze the panel's freshness until the next content revision.
"""

from fastapi import APIRouter, Depends
from fastapi.responses import JSONResponse

from ..auth import require_token
from ..state import app_state, state_builder

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])


@router.get("/state")
def read_state() -> JSONResponse:
    document = state_builder.build(app_state.clock.now())
    return JSONResponse(
        content=document.model_dump(mode="json"),
        headers={"Cache-Control": "no-store"},
    )

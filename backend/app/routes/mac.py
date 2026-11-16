"""GET /api/v1/mac: the Mac performance document, split from the panel state.

Always 200, exactly like the state document: freshness must reach the panel.
"""

from fastapi import APIRouter, Depends
from fastapi.responses import JSONResponse

from ..auth import require_token
from ..state import app_state, mac_builder

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])


@router.get("/mac")
def read_mac() -> JSONResponse:
    document = mac_builder.build(app_state.clock.now())
    return JSONResponse(
        content=document.model_dump(mode="json"),
        headers={"Cache-Control": "no-store"},
    )

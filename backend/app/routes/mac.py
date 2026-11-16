"""GET /api/v1/mac: the Mac performance document, split from the panel state."""

from fastapi import APIRouter, Depends, Request
from fastapi.responses import Response

from ..auth import require_token
from ..cache import cached_document
from ..state import app_state, mac_builder

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])


@router.get("/mac")
def read_mac(request: Request) -> Response:
    document = mac_builder.build(app_state.clock.now())
    return cached_document(request, document)

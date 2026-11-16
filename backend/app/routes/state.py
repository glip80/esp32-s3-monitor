"""GET /api/v1/state: the document the panel renders."""

from fastapi import APIRouter, Depends, Request
from fastapi.responses import Response

from ..auth import require_token
from ..cache import cached_document
from ..state import app_state, state_builder

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])


@router.get("/state")
def read_state(request: Request) -> Response:
    document = state_builder.build(app_state.clock.now())
    return cached_document(request, document)

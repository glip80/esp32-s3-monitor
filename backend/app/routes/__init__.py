"""Panel-facing routes, mounted by :mod:`app.main`.

Every module here builds its router with ``prefix="/api/v1"`` and the bearer
dependency attached to the router, never per route, so a new endpoint cannot
be added without the token gate.
"""

from .actions import router as actions_router
from .mac import router as mac_router
from .state import router as state_router

__all__ = ["actions_router", "mac_router", "state_router"]

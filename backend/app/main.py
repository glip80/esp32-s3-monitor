from fastapi import FastAPI, Request
from fastapi.responses import JSONResponse

from .auth import UnauthorizedError
from .routes import mac_router, state_router

app = FastAPI(
    title="panel-hub",
    docs_url=None,
    redoc_url=None,
    openapi_url=None,
)

UNAUTHORIZED_BODY = {
    "ok": False,
    "error": {"code": "unauthorized", "message": "invalid token"},
}


@app.exception_handler(UnauthorizedError)
async def unauthorized(request: Request, exc: UnauthorizedError) -> JSONResponse:
    """Answer with the contract envelope, not FastAPI's {"detail": ...} wrapper."""

    return JSONResponse(
        status_code=401,
        content=UNAUTHORIZED_BODY,
        headers={"WWW-Authenticate": "Bearer"},
    )


@app.get("/healthz")
def healthz() -> dict:
    return {"ok": True, "sources": {}}


app.include_router(state_router)
app.include_router(mac_router)

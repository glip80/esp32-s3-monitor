from fastapi import Depends, FastAPI

from .auth import require_token

app = FastAPI(title="panel-hub", docs_url=None, redoc_url=None)

# TODO(Task 3): delete this static snapshot once the state assembler lands. It
# exists only so the panels have a schema-valid document to poll meanwhile.
_STATE_EXAMPLE = {
    "api": 1,
    "boot_id": "00000000-0000-4000-8000-000000000000",
    "rev": 0,
    "weather": {
        "valid": False,
        "online": False,
        "age_s": None,
        "temp_c": 0.0,
        "tmax_c": 0.0,
        "tmin_c": 0.0,
        "humidity": 0,
        "wind_kmh": 0.0,
        "code": 0,
        "hourly": [0.0] * 24,
        "label": "HERZLIYA",
    },
    "devices": {
        "valid": False,
        "online": False,
        "age_s": None,
        "total": 0,
        "active_total": 0,
        "items": [],
    },
    "cameras": {"valid": False, "online": False, "age_s": None, "items": []},
    "notices": [],
}


@app.get("/healthz")
def healthz() -> dict:
    return {"ok": True, "sources": {}}


@app.get("/api/v1/state", dependencies=[Depends(require_token)])
def state() -> dict:
    return _STATE_EXAMPLE

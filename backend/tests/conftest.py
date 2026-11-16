"""Test environment: a valid token and no upstream sources before the app loads."""

import os
import tempfile

import pytest

os.environ["BACKEND_TOKEN"] = "test-token"
for _name in (
    "HA_URL",
    "HASS_TOKEN",
    "CAM_URL",
    "CAM_USER",
    "CAM_PASSWORD",
    "MACMON_URL",
    "AI_URL",
    "AI_KEY",
    "PANEL_BASE_URL",
    "PANEL_TOKEN",
    "CA_CERTFILE",
):
    os.environ[_name] = ""

# The AI session store creates its schema on first use. A temp file keeps every
# test (and every lifespan start) away from /data/ai.sqlite3 on the host.
os.environ["AI_DB_PATH"] = os.path.join(
    tempfile.mkdtemp(prefix="panel-hub-ai-"), "ai.sqlite3"
)


@pytest.fixture(autouse=True)
def _empty_app_state():
    """Every test starts from the caches of a fresh process.

    The hub keeps one process-wide ``app_state``; without this, a section one
    test publishes would leak into the next one's "initial" document.
    """

    from app.state import app_state

    app_state.reset()
    yield
    app_state.reset()


@pytest.fixture(autouse=True)
def _no_weather_network(monkeypatch):
    """The weather loop starts on every boot; the suite must not call Open-Meteo.

    Tests that exercise the lifespan install their own fake poller on top of
    this one.
    """

    import asyncio

    import app.main as main

    class _IdlePoller:
        def __init__(self, *args: object, **kwargs: object) -> None:
            pass

        async def run(self) -> None:
            await asyncio.Event().wait()

    monkeypatch.setattr(main, "WeatherPoller", _IdlePoller)


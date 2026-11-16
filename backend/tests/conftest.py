"""Test environment: a valid token and no upstream sources before the app loads."""

import os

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


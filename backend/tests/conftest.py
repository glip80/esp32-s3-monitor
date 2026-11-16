"""Test environment: a valid token and no upstream sources before the app loads."""

import os

os.environ.setdefault("BACKEND_TOKEN", "test-token")
for _name in (
    "HA_URL",
    "HA_TOKEN",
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
    os.environ.setdefault(_name, "")

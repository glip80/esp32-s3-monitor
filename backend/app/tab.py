"""Which dashboard tab the panel is showing, as its last state read said.

The camera stills are the hub's most expensive upstream work — the dashboard
runs one ffmpeg grab per camera — so they are only prefetched while the panel
is on the cameras tab. The panel names the tab with ``X-Panel-Tab`` on its
state and mac polls; an unknown value is ignored and leaves the last tab alone,
because a typo must not switch the prefetch off or on.
"""

TAB_HEADER = "X-Panel-Tab"
DASHBOARD_TAB = "dashboard"
CAMERAS_TAB = "cameras"
TABS = frozenset({DASHBOARD_TAB, "devices", CAMERAS_TAB, "mac", "ai"})


class TabState:
    """The last tab the panel reported, defaulting to the dashboard."""

    def __init__(self) -> None:
        self._last_tab = DASHBOARD_TAB

    @property
    def last_tab(self) -> str:
        return self._last_tab

    @property
    def on_cameras(self) -> bool:
        """Whether the next prefetch tick has work to do."""

        return self._last_tab == CAMERAS_TAB

    def set(self, tab: str | None) -> bool:
        """Record a valid tab hint; return whether it was accepted."""

        if tab is None:
            return False
        candidate = tab.strip().lower()
        if candidate not in TABS:
            return False
        self._last_tab = candidate
        return True

    def reset(self) -> None:
        """Back to the dashboard, as a fresh process starts; tests only."""

        self._last_tab = DASHBOARD_TAB


tab_state = TabState()

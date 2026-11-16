"""Which dashboard tab the panel is showing, as its last state read said.

The camera stills are the hub's most expensive upstream work — the dashboard
runs one ffmpeg grab per camera — so they are only prefetched while the panel
is on the cameras tab. The panel names the tab with ``X-Panel-Tab`` on its
state and mac polls; an unknown value is ignored and leaves the last tab alone,
because a typo must not switch the prefetch off or on.

The hint expires: a panel that dies, loses Wi-Fi or is powered off while on the
cameras tab stops the prefetch after :data:`TAB_FRESH_S` seconds of silence —
four missed 15 s state polls. ``last_tab`` still reports the last hint; only
``on_cameras`` applies the freshness test.
"""

from .clock import Clock, SystemClock

TAB_HEADER = "X-Panel-Tab"
DASHBOARD_TAB = "dashboard"
CAMERAS_TAB = "cameras"
TABS = frozenset({DASHBOARD_TAB, "devices", CAMERAS_TAB, "mac", "ai"})

# Four missed 15 s state polls. A live panel refreshes this every poll, so only
# a panel that went away keeps the expensive tab's prefetch alive this long.
TAB_FRESH_S = 60.0


class TabState:
    """The last tab the panel reported, and when it said so."""

    def __init__(self, clock: Clock | None = None) -> None:
        self._clock: Clock = clock or SystemClock()
        self._last_tab = DASHBOARD_TAB
        self._last_tab_at: float | None = None

    @property
    def last_tab(self) -> str:
        return self._last_tab

    @property
    def last_tab_at(self) -> float | None:
        """When the last accepted hint arrived, or None before the first."""

        return self._last_tab_at

    @property
    def on_cameras(self) -> bool:
        """Whether the last hint is fresh enough to prefetch stills."""

        if self._last_tab != CAMERAS_TAB or self._last_tab_at is None:
            return False
        return self._clock.now() - self._last_tab_at <= TAB_FRESH_S

    def set(self, tab: str | None) -> bool:
        """Record a valid tab hint; return whether it was accepted."""

        if tab is None:
            return False
        candidate = tab.strip().lower()
        if candidate not in TABS:
            return False
        self._last_tab = candidate
        self._last_tab_at = self._clock.now()
        return True

    def reset(self) -> None:
        """Back to the dashboard, as a fresh process starts; tests only."""

        self._last_tab = DASHBOARD_TAB
        self._last_tab_at = None


tab_state = TabState()

"""Helpers shared by the upstream section sources.

The sources deliberately do not share an HTTP client or request builder: their
payloads, retry policy and settings differ. They do share the numeric
sanitizer, the app-state clock and the last-value failure semantics of a
section cache.
"""

import math
from collections.abc import Callable
from typing import Generic, TypeVar

from ..cache import SectionCache
from ..clock import Clock

T = TypeVar("T")


def finite_number(value: object) -> float | None:
    """A finite float, or ``None`` for anything JSON cannot carry.

    ``bool`` is rejected despite being an ``int``; ``NaN`` and the infinities
    would make the FastAPI response invalid JSON, so they normalize to None.
    """

    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    number = float(value)
    return number if math.isfinite(number) else None


class StateClock:
    """Read whichever ``Clock`` the app state currently uses.

    The provider is passed in rather than importing ``app_state`` here: the
    state module never imports the sources, and keeping this module free of
    that import leaves the dependency one-way. A provider also follows a clock
    that a test swaps in after construction.
    """

    def __init__(self, provider: Callable[[], Clock]) -> None:
        self._provider = provider

    def now(self) -> float:
        return self._provider().now()


def clock_for_publish(now: float | Clock, fallback: Clock) -> Clock:
    """The Clock to stamp a publish with.

    ``publish`` takes a Clock, never epoch seconds. A caller (tests do) may
    hand the source a Clock; a float ``now`` means the source's own clock.
    """

    return now if isinstance(now, Clock) else fallback


class CachedSectionSource(Generic[T]):
    """Last-value semantics shared by sources that own one section cache.

    A source sets ``_cache`` and implements ``_empty``; this supplies the
    fallback read and the failure path that marks the source offline while
    keeping the last sample for the panel.
    """

    _cache: SectionCache[T]

    def _empty(self) -> T:
        raise NotImplementedError

    def _last_or_empty(self, now: float | Clock) -> T:
        view = self._cache.view(now)
        return view.value if view.value is not None else self._empty()

    def _keep_last(self, now: float | Clock) -> T:
        """Mark the source offline without clearing its last sample."""

        self._cache.invalidate()
        return self._last_or_empty(now)

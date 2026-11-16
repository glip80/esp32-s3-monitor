"""Section caches: the last value a source published, its age and revision.

A source publishes a whole section into its cache; the cache keeps the last
value even after the source goes away so the panel keeps rendering it, and
tracks how old the value is. The document builders stamp ``valid``/``online``/
``age_s``/``rev`` from the cache view, so those fields never come from a source.

TTL is the backstop for a source that stops answering without saying so; a
source that fails should call :meth:`SectionCache.invalidate` itself.
"""

from dataclasses import dataclass
from typing import Callable, Generic, TypeVar

from .clock import Clock, SystemClock

T = TypeVar("T")

DEFAULT_TTL_S = 900.0


@dataclass(frozen=True)
class SectionView(Generic[T]):
    """One section as the document builder sees it.

    ``valid`` says the last value the source published was usable data;
    ``online`` adds that the source is still considered live and inside its
    TTL. A source that goes away keeps ``valid`` but loses ``online``.
    """

    value: T | None
    valid: bool
    online: bool
    age_s: int | None
    rev: int


class SectionCache(Generic[T]):
    """The last value a source published, with its age and revision."""

    def __init__(
        self,
        ttl_s: float = DEFAULT_TTL_S,
        clock: Clock | None = None,
        on_change: Callable[[], None] | None = None,
    ) -> None:
        self._ttl_s = ttl_s
        self._clock = clock or SystemClock()
        self._on_change = on_change
        self._value: T | None = None
        self._updated_at: float | None = None
        self._valid = False
        self._live = False
        self._rev = 0

    @property
    def rev(self) -> int:
        return self._rev

    def publish(
        self, value: T, clock: Clock | None = None, *, valid: bool = True
    ) -> None:
        """Store a fresh sample and advance the section revision.

        ``valid`` is keyword-only: ``publish(section, False)`` would otherwise
        bind ``False`` to ``clock`` and stamp the sample at epoch 0.
        """

        if clock is not None and not isinstance(clock, Clock):
            raise TypeError("clock must be a Clock; pass valid=<bool> by keyword")
        self._value = value
        self._updated_at = (clock or self._clock).now()
        self._valid = valid
        self._live = True
        self._rev += 1
        self._changed()

    def invalidate(self) -> None:
        """Mark the source offline, keeping the last value for the panel."""

        self._live = False
        self._rev += 1
        self._changed()

    def reset(self) -> None:
        """Forget everything, as a fresh process would; announce nothing."""

        self._value = None
        self._updated_at = None
        self._valid = False
        self._live = False
        self._rev = 0

    def view(self, now: float | Clock) -> SectionView[T]:
        """Snapshot the section at ``now`` (seconds, or a clock to read)."""

        current = _seconds(now)
        age_s: int | None = None
        online = False
        if self._updated_at is not None:
            age = current - self._updated_at
            age_s = max(0, int(round(age)))
            online = self._valid and self._live and age <= self._ttl_s
        return SectionView(
            value=self._value,
            valid=self._valid,
            online=online,
            age_s=age_s,
            rev=self._rev,
        )

    def _changed(self) -> None:
        if self._on_change is not None:
            self._on_change()


def _seconds(now: float | Clock) -> float:
    return now.now() if isinstance(now, Clock) else float(now)

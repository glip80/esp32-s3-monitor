import pytest

from app.cache import SectionCache
from app.clock import FakeClock


def test_publish_and_age():
    clock = FakeClock(1000.0)
    cache = SectionCache[int]()
    cache.publish(7, clock)
    view = cache.view(clock)
    assert view.value == 7
    assert view.valid is True
    assert view.online is True
    assert view.age_s == 0
    clock.advance(30)
    assert cache.view(clock).age_s == 30


def test_invalidate_keeps_last_value():
    clock = FakeClock(1000.0)
    cache = SectionCache[str]()
    cache.publish("last", clock)
    clock.advance(60)
    cache.invalidate()
    view = cache.view(clock)
    assert view.value == "last"
    assert view.valid is True
    assert view.online is False
    assert view.age_s == 60


def test_never_seen_has_null_age():
    clock = FakeClock(1000.0)
    assert SectionCache[int]().view(clock).age_s is None


def test_negative_age_clamps_to_zero():
    clock = FakeClock(1000.0)
    cache = SectionCache[int]()
    cache.publish(1, clock)
    clock.set(900.0)
    assert cache.view(clock).age_s == 0


def test_online_expires_at_the_ttl():
    clock = FakeClock(1000.0)
    cache = SectionCache[int](ttl_s=30.0)
    cache.publish(1, clock)
    clock.advance(30)
    view = cache.view(clock)
    assert view.online is True
    assert view.valid is True
    clock.advance(1)
    stale = cache.view(clock)
    assert stale.online is False
    assert stale.valid is True
    assert stale.value == 1


def test_rev_counts_publishes():
    clock = FakeClock(1000.0)
    cache = SectionCache[int]()
    assert cache.view(clock).rev == 0
    cache.publish(1, clock)
    cache.publish(2, clock)
    assert cache.view(clock).rev == 2
    assert cache.rev == 2


def test_valid_is_keyword_only():
    clock = FakeClock(1000.0)
    cache = SectionCache[int]()

    # A positional boolean must not bind to ``clock`` and stamp epoch 0.
    with pytest.raises(TypeError):
        cache.publish(7, False)  # type: ignore[arg-type]
    assert cache.view(clock).value is None

    cache.publish(7, clock, valid=False)
    view = cache.view(clock)
    assert view.value == 7
    assert view.valid is False
    assert view.online is False
    assert view.age_s == 0

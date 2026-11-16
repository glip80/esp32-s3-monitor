"""The SQLite session store: eight turns per session, seven days of history.

The store opens a fresh connection per call and creates its schema on first
use, so a test asserts the file's contents instead of an object's in-memory
state. ``FakeClock`` makes the retention window exact.
"""

import sqlite3

from app.clock import FakeClock
from app.sessions import (
    MESSAGES_KEPT,
    RETENTION_S,
    TURNS_KEPT,
    SessionStore,
    Turn,
)


def make_store(tmp_path, now: float = 1_000_000.0, name: str = "ai.sqlite3"):
    path = tmp_path / name
    clock = FakeClock(now)
    return SessionStore(path, clock=clock), clock, path


def count_rows(path, table: str) -> int:
    with sqlite3.connect(path) as conn:
        return conn.execute(f"SELECT COUNT(*) FROM {table}").fetchone()[0]


def test_the_store_limits_match_the_plan():
    assert TURNS_KEPT == 8
    assert MESSAGES_KEPT == 16
    assert RETENTION_S == 7 * 24 * 60 * 60


def test_append_then_get_returns_the_turns_oldest_first(tmp_path):
    store, _, _ = make_store(tmp_path)

    store.append("panel", "one", "first")
    store.append("panel", "two", "second")

    assert store.get("panel") == [
        Turn("one", "first"),
        Turn("two", "second"),
    ]


def test_appending_ten_turns_keeps_the_last_eight(tmp_path):
    store, _, path = make_store(tmp_path)

    for index in range(10):
        store.append("panel", f"user {index}", f"assistant {index}")

    turns = store.get("panel")
    assert len(turns) == TURNS_KEPT
    assert turns[0] == Turn("user 2", "assistant 2")
    assert turns[-1] == Turn("user 9", "assistant 9")
    assert count_rows(path, "messages") == MESSAGES_KEPT


def test_append_writes_the_session_and_both_messages_together(tmp_path):
    store, _, path = make_store(tmp_path, now=1234.5)

    store.append("panel", "hello", "hi")

    with sqlite3.connect(path) as conn:
        sessions = conn.execute(
            "SELECT session_id, updated_at FROM sessions"
        ).fetchall()
        messages = conn.execute(
            "SELECT role, content, created_at FROM messages ORDER BY id"
        ).fetchall()

    assert sessions == [("panel", 1234.5)]
    assert messages == [
        ("user", "hello", 1234.5),
        ("assistant", "hi", 1234.5),
    ]


def test_prune_removes_rows_older_than_seven_days(tmp_path):
    store, clock, path = make_store(tmp_path)
    store.append("panel", "old question", "old answer")

    clock.advance(RETENTION_S + 1)

    assert store.prune() == 2
    assert count_rows(path, "messages") == 0
    assert count_rows(path, "sessions") == 0


def test_prune_accepts_an_explicit_now(tmp_path):
    store, clock, _ = make_store(tmp_path)
    store.append("panel", "old", "old answer")

    assert store.prune(clock.now() + RETENTION_S + 1) == 2
    assert store.get("panel") == []


def test_prune_keeps_a_turn_inside_the_window(tmp_path):
    store, clock, _ = make_store(tmp_path)
    store.append("panel", "old", "old answer")
    clock.advance(RETENTION_S + 1)
    store.append("panel", "new", "new answer")

    store.prune()

    assert store.get("panel") == [Turn("new", "new answer")]


def test_get_prunes_the_session_on_read(tmp_path):
    store, clock, path = make_store(tmp_path)
    store.append("panel", "hello", "hi")

    clock.advance(RETENTION_S + 1)

    assert store.get("panel") == []
    assert count_rows(path, "messages") == 0


def test_clear_removes_only_that_session(tmp_path):
    store, _, _ = make_store(tmp_path)
    store.append("panel", "hello", "hi")
    store.append("other", "keep", "me")

    store.clear("panel")

    assert store.get("panel") == []
    assert store.get("other") == [Turn("keep", "me")]


def test_reopening_the_file_preserves_the_last_eight(tmp_path):
    store, _, path = make_store(tmp_path)
    for index in range(10):
        store.append("panel", f"user {index}", f"assistant {index}")

    # The same clock the appends used: a real clock would see 1970-era rows
    # and prune them, which is the retention policy working, not a lost file.
    reopened = SessionStore(path, clock=FakeClock(1_000_000.0))

    turns = reopened.get("panel")
    assert len(turns) == TURNS_KEPT
    assert turns[0] == Turn("user 2", "assistant 2")
    assert turns[-1] == Turn("user 9", "assistant 9")


def test_the_schema_is_created_on_first_use(tmp_path):
    store, _, path = make_store(tmp_path)
    assert path.exists() is False

    assert store.get("panel") == []

    assert path.exists() is True
    with sqlite3.connect(path) as conn:
        tables = {
            row[0]
            for row in conn.execute(
                "SELECT name FROM sqlite_master WHERE type = 'table'"
            )
        }
    assert {"sessions", "messages"} <= tables


def test_sessions_do_not_mix(tmp_path):
    store, _, _ = make_store(tmp_path)
    store.append("panel", "panel question", "panel answer")
    store.append("desk", "desk question", "desk answer")

    assert store.get("panel") == [Turn("panel question", "panel answer")]
    assert store.get("desk") == [Turn("desk question", "desk answer")]


def test_an_unknown_session_is_empty(tmp_path):
    store, _, _ = make_store(tmp_path)

    assert store.get("nobody") == []


def test_append_uses_the_store_clock_for_expiry(tmp_path):
    store, clock, path = make_store(tmp_path, now=50.0)
    store.append("panel", "hello", "hi")

    clock.advance(RETENTION_S + 0.5)

    assert store.prune() == 2
    with sqlite3.connect(path) as conn:
        assert conn.execute("SELECT COUNT(*) FROM messages").fetchone()[0] == 0

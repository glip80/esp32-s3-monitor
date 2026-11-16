"""The panel's chat history in one SQLite file.

The panel holds one conversation; the hub keeps its last eight turns so a
reboot can restore the transcript, and drops anything older than seven days on
every read and at startup. ``append`` writes the user and assistant messages,
the session row and the trim in one transaction, so a turn is never half
stored.

Each operation opens its own short-lived connection. That keeps the store
usable from the event loop and from FastAPI's threadpool without sharing a
``sqlite3.Connection`` across threads, and it makes the file the only state a
test has to inspect.
"""

import sqlite3
from collections.abc import Iterator
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path

from .clock import Clock, SystemClock
from .settings import settings

TURNS_KEPT = 8
MESSAGES_KEPT = TURNS_KEPT * 2
RETENTION_S = 7 * 24 * 60 * 60

SCHEMA = """
CREATE TABLE IF NOT EXISTS sessions (
    session_id TEXT PRIMARY KEY,
    updated_at REAL NOT NULL
);
CREATE TABLE IF NOT EXISTS messages (
    id INTEGER PRIMARY KEY,
    session_id TEXT NOT NULL,
    role TEXT NOT NULL,
    content TEXT NOT NULL,
    created_at REAL NOT NULL
);
CREATE INDEX IF NOT EXISTS messages_by_session ON messages(session_id, id);
CREATE INDEX IF NOT EXISTS messages_by_age ON messages(created_at);
"""


@dataclass(frozen=True, slots=True)
class Turn:
    """One user prompt and the reply it got."""

    user: str
    assistant: str


class SessionStore:
    """Eight turns per session, seven days of history, one transaction each."""

    def __init__(self, path: str | Path, clock: Clock | None = None) -> None:
        self._path = str(path)
        self._clock = clock or SystemClock()

    @property
    def path(self) -> str:
        return self._path

    @contextmanager
    def _connection(self) -> Iterator[sqlite3.Connection]:
        """Open the file, creating its parent and schema on first use."""

        if self._path not in ("", ":memory:"):
            Path(self._path).expanduser().parent.mkdir(parents=True, exist_ok=True)
        connection = sqlite3.connect(self._path, timeout=5.0)
        connection.row_factory = sqlite3.Row
        try:
            connection.executescript(SCHEMA)
            yield connection
        finally:
            connection.close()

    def append(self, session_id: str, user: str, assistant: str) -> None:
        """Store one turn and trim the session to its last eight turns."""

        now = self._clock.now()
        with self._connection() as connection, connection:
            connection.execute(
                "INSERT INTO sessions (session_id, updated_at) VALUES (?, ?) "
                "ON CONFLICT(session_id) DO UPDATE SET updated_at = excluded.updated_at",
                (session_id, now),
            )
            connection.execute(
                "INSERT INTO messages (session_id, role, content, created_at) "
                "VALUES (?, ?, ?, ?)",
                (session_id, "user", user, now),
            )
            connection.execute(
                "INSERT INTO messages (session_id, role, content, created_at) "
                "VALUES (?, ?, ?, ?)",
                (session_id, "assistant", assistant, now),
            )
            connection.execute(
                "DELETE FROM messages WHERE session_id = ? AND id NOT IN ("
                "SELECT id FROM messages WHERE session_id = ? "
                "ORDER BY id DESC LIMIT ?)",
                (session_id, session_id, MESSAGES_KEPT),
            )

    def get(self, session_id: str) -> list[Turn]:
        """The last eight complete turns, oldest first; prunes expired rows."""

        now = self._clock.now()
        with self._connection() as connection, connection:
            self._prune(connection, now)
            rows = connection.execute(
                "SELECT role, content FROM messages WHERE session_id = ? "
                "ORDER BY id DESC LIMIT ?",
                (session_id, MESSAGES_KEPT),
            ).fetchall()

        turns: list[Turn] = []
        pending_user: str | None = None
        for row in reversed(rows):
            role = row["role"]
            if role == "user":
                pending_user = row["content"]
            elif role == "assistant" and pending_user is not None:
                turns.append(Turn(pending_user, row["content"]))
                pending_user = None
        return turns[-TURNS_KEPT:]

    def clear(self, session_id: str) -> None:
        """Forget one conversation completely."""

        with self._connection() as connection, connection:
            connection.execute(
                "DELETE FROM messages WHERE session_id = ?", (session_id,)
            )
            connection.execute(
                "DELETE FROM sessions WHERE session_id = ?", (session_id,)
            )

    def prune(self, now: float | Clock | None = None) -> int:
        """Delete rows older than seven days; returns the messages deleted."""

        if isinstance(now, Clock):
            current = now.now()
        elif now is not None:
            current = float(now)
        else:
            current = self._clock.now()

        with self._connection() as connection, connection:
            return self._prune(connection, current)

    @staticmethod
    def _prune(connection: sqlite3.Connection, now: float) -> int:
        cutoff = now - RETENTION_S
        deleted = connection.execute(
            "DELETE FROM messages WHERE created_at < ?", (cutoff,)
        ).rowcount
        connection.execute("DELETE FROM sessions WHERE updated_at < ?", (cutoff,))
        return deleted


session_store = SessionStore(settings.ai_db_path)

"""The AI tab's relay and its session document.

``POST /api/v1/ai/chat`` streams the normalized oMLX events as SSE, cancels the
upstream read when the panel disconnects, and stores the finished turn. The
session is one conversation (the panel has one), returned by GET and dropped by
DELETE. Every route sits behind the router's bearer dependency.

A dead store never breaks the chat stream: the reply has already reached the
panel by the time ``append`` runs, so a failed write is a log line, not an
error. GET and DELETE answer 503 with the contract's error envelope instead.
"""

import logging
import sqlite3
from collections.abc import AsyncIterator

from fastapi import APIRouter, Depends, Response
from fastapi.responses import JSONResponse, StreamingResponse
from pydantic import BaseModel, ConfigDict, Field

from ..auth import require_token
from ..sessions import Turn, session_store
from ..sources.ai import AiStream, AiUnavailable, ai_source

logger = logging.getLogger(__name__)

router = APIRouter(prefix="/api/v1", dependencies=[Depends(require_token)])

# The panel has one chat; the store keys turns by this id.
PANEL_SESSION_ID = "panel"

SSE_HEADERS = {
    "Cache-Control": "no-store",
    "X-Accel-Buffering": "no",
}


class ChatRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")

    text: str = Field(min_length=1, max_length=2000)


def _error(status_code: int, code: str, message: str) -> JSONResponse:
    return JSONResponse(
        status_code=status_code,
        content={"ok": False, "error": {"code": code, "message": message}},
    )


def _remember(text: str, reply: str) -> None:
    """Store the finished turn; a storage failure must not cut the stream."""

    try:
        session_store.append(PANEL_SESSION_ID, text, reply)
    except (sqlite3.Error, OSError) as exc:
        logger.warning("ai session append failed: %s", type(exc).__name__)


def _history() -> list[Turn]:
    """The stored transcript to replay; a read failure is an empty history."""

    try:
        return session_store.get(PANEL_SESSION_ID)
    except (sqlite3.Error, OSError) as exc:
        logger.warning("ai history read failed: %s", type(exc).__name__)
        return []


async def _sse_events(stream: AiStream, text: str) -> AsyncIterator[str]:
    """Forward each event and, only on ``done``, store the turn once.

    The reply is persisted when ``done`` is seen, before the panel is told the
    turn ended. An ``error`` event is a cut turn: it closes the stream with no
    store write, so a truncated answer never enters the transcript.
    ``finally`` closes the upstream response, so a panel that goes away
    mid-answer stops the oMLX request too.
    """

    parts: list[str] = []
    try:
        async for event in stream:
            if event.kind == "delta":
                parts.append(event.value)
            elif event.kind == "done":
                reply = "".join(parts)
                if reply:
                    _remember(text, reply)
            yield event.to_sse()
    finally:
        await stream.aclose()


def _turn_document(turn: Turn) -> dict[str, str]:
    return {"user": turn.user, "assistant": turn.assistant}


@router.post("/ai/chat")
async def chat(body: ChatRequest) -> Response:
    try:
        stream = ai_source.stream(body.text, PANEL_SESSION_ID, _history())
        await stream.start()
    except AiUnavailable:
        return _error(503, "ai_unavailable", "oMLX is unreachable")

    return StreamingResponse(
        _sse_events(stream, body.text),
        media_type="text/event-stream",
        headers=SSE_HEADERS,
    )


@router.get("/ai/session")
def read_session() -> JSONResponse:
    try:
        turns = session_store.get(PANEL_SESSION_ID)
    except (sqlite3.Error, OSError):
        return _error(503, "ai_store_unavailable", "session store unavailable")

    return JSONResponse(
        content={"ok": True, "turns": [_turn_document(turn) for turn in turns]},
        headers={"Cache-Control": "no-store"},
    )


@router.delete("/ai/session")
def clear_session() -> JSONResponse:
    try:
        session_store.clear(PANEL_SESSION_ID)
    except (sqlite3.Error, OSError):
        return _error(503, "ai_store_unavailable", "session store unavailable")

    return JSONResponse(content={"ok": True})

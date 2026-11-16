"""The oMLX relay: request shape, normalized SSE and the hub's 503 path.

Every upstream request is served by ``httpx.MockTransport``: no test reaches
oMLX and none needs a real key. ``fixtures/omlx.sse`` is a stream captured from
oMLX, with the reply tag split across two chunks and reasoning_content before
the answer, which is exactly what the normalizer has to survive.
"""

import asyncio
import json
import logging
import pathlib
from collections.abc import AsyncIterator

import httpx
import pytest
from fastapi.testclient import TestClient

from app.clock import FakeClock
from app.main import app
from app.routes import ai as ai_route
from app.sessions import SessionStore, Turn
from app.sources import ai as ai_module
from app.sources.ai import (
    AI_DEADLINE_S,
    EMOTIONS,
    AiEvent,
    AiSource,
    AiUnavailable,
)

FIXTURE = pathlib.Path(__file__).parent / "fixtures" / "omlx.sse"
URL = "http://omlx.test:8088"
KEY = "test-omlx-key-not-a-secret"
AUTH = {"Authorization": "Bearer test-token"}
SSE_HEADERS = {"content-type": "text/event-stream"}

client = TestClient(app)


def make_source(handler, **overrides) -> AiSource:
    """A source wired to the mock transport, with every setting explicit."""

    values = {
        "url": URL,
        "key": KEY,
        "model": "test-model",
        "persona": "Pixl, the test panel",
        "max_tokens": 120,
        "temperature": 0.7,
        "client": httpx.AsyncClient(transport=httpx.MockTransport(handler)),
    }
    values.update(overrides)
    return AiSource(**values)


def sse(chunks: list[str]) -> bytes:
    """An OpenAI-shaped stream carrying one content chunk per string."""

    lines = [
        "data: "
        + json.dumps(
            {"choices": [{"index": 0, "delta": {"content": chunk}}]},
        )
        for chunk in chunks
    ]
    lines.append("data: [DONE]")
    return ("\n\n".join(lines) + "\n\n").encode()


def run_stream(
    handler,
    text: str = "Tell me about the ocean",
    history: list[Turn] | None = None,
    **overrides,
):
    """Collect every normalized event; close the client the source owns."""

    async def go():
        source = make_source(handler, **overrides)
        try:
            return [
                event
                async for event in source.stream(
                    text, "panel", history if history is not None else []
                )
            ]
        finally:
            await source.aclose()

    return asyncio.run(go())


def kinds(events: list[AiEvent]) -> list[str]:
    return [event.kind for event in events]


def test_the_captured_stream_normalizes_to_emotion_two_deltas_and_done():
    events = run_stream(
        lambda request: httpx.Response(
            200, content=FIXTURE.read_bytes(), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "delta", "done"]
    assert events[0].value == "curious"
    assert events[1].value == "The ocean "
    assert events[2].value == "covers 70%."
    assert "".join(event.value for event in events if event.kind == "delta") == (
        "The ocean covers 70%."
    )
    # reasoning_content is dropped, never mixed into a delta.
    assert all("asks about the ocean" not in event.value for event in events)
    assert all("answer briefly" not in event.value for event in events)
    # The tag itself is never visible, even though it arrived in two pieces.
    assert all(not event.value.startswith("[") for event in events)


def test_the_request_carries_the_hub_contract():
    seen: dict = {}

    def handler(request: httpx.Request) -> httpx.Response:
        seen["url"] = str(request.url)
        seen["auth"] = request.headers.get("authorization")
        seen["body"] = json.loads(request.content)
        return httpx.Response(200, content=sse(["[neutral] Hi"]), headers=SSE_HEADERS)

    run_stream(
        handler,
        text="What is the sea?",
        history=[Turn("earlier question", "earlier answer")],
    )

    assert seen["url"] == f"{URL}/v1/chat/completions"
    assert seen["auth"] == f"Bearer {KEY}"
    body = seen["body"]
    assert body["model"] == "test-model"
    assert body["stream"] is True
    assert body["max_tokens"] == 120
    assert body["temperature"] == 0.7
    assert body["chat_template_kwargs"] == {"enable_thinking": False}
    messages = body["messages"]
    assert [message["role"] for message in messages] == [
        "system",
        "user",
        "assistant",
        "user",
    ]
    assert "Pixl, the test panel" in messages[0]["content"]
    assert "emotion tag" in messages[0]["content"]
    assert messages[1] == {"role": "user", "content": "earlier question"}
    assert messages[2] == {"role": "assistant", "content": "earlier answer"}
    assert messages[3]["content"] == "What is the sea?"
    # The new prompt is the last message and is not duplicated into history.
    assert [message["content"] for message in messages].count("What is the sea?") == 1


def test_a_nine_turn_history_replays_only_the_last_eight():
    seen: dict = {}
    history = [Turn(f"question {index}", f"answer {index}") for index in range(9)]

    def handler(request: httpx.Request) -> httpx.Response:
        seen["body"] = json.loads(request.content)
        return httpx.Response(200, content=sse(["[neutral] ok"]), headers=SSE_HEADERS)

    run_stream(handler, text="next question", history=history)

    messages = seen["body"]["messages"]
    assert len(messages) == 1 + 2 * 8 + 1
    assert messages[0]["role"] == "system"
    assert messages[1] == {"role": "user", "content": "question 1"}
    assert messages[2] == {"role": "assistant", "content": "answer 1"}
    assert messages[-2] == {"role": "assistant", "content": "answer 8"}
    assert messages[-1] == {"role": "user", "content": "next question"}
    assert all("question 0" not in message["content"] for message in messages)
    assert all("answer 0" not in message["content"] for message in messages)


def test_a_reply_without_a_tag_defaults_to_neutral():
    events = run_stream(
        lambda request: httpx.Response(
            200, content=sse(["Hello there"]), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "done"]
    assert events[0].value == "neutral"
    assert events[1].value == "Hello there"


def test_a_malformed_chunk_is_skipped_without_crashing():
    body = (
        b'data: {"choices":\n\n'
        b"data: not json at all\n\n"
        b'data: {"choices":[]}\n\n'
        b'data: {"choices":[{"delta":{"content":"[happy] Fine"}}]}\n\n'
        b"data: [DONE]\n\n"
    )
    events = run_stream(
        lambda request: httpx.Response(200, content=body, headers=SSE_HEADERS)
    )

    assert kinds(events) == ["emotion", "delta", "done"]
    assert events[0].value == "happy"
    assert events[1].value == "Fine"


def test_an_unknown_tag_becomes_neutral_and_is_stripped():
    events = run_stream(
        lambda request: httpx.Response(
            200, content=sse(["[excited] Hi"]), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "done"]
    assert events[0].value == "neutral"
    assert events[1].value == "Hi"


def test_a_tagless_reply_strips_its_leading_whitespace():
    events = run_stream(
        lambda request: httpx.Response(
            200, content=sse(["   Hello there"]), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "done"]
    assert events[0].value == "neutral"
    assert events[1].value == "Hello there"


def test_a_sixteen_character_tag_body_is_still_a_tag():
    events = run_stream(
        lambda request: httpx.Response(
            200, content=sse(["[abcdefghijklmnop] Hi"]), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "done"]
    assert events[0].value == "neutral"
    assert events[1].value == "Hi"


def test_a_seventeen_character_bracket_run_is_text():
    events = run_stream(
        lambda request: httpx.Response(
            200, content=sse(["[abcdefghijklmnopq] Hi"]), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "done"]
    assert events[0].value == "neutral"
    assert events[1].value == "[abcdefghijklmnopq] Hi"


def test_an_empty_reply_still_settles_neutral_and_done():
    body = b'data: {"choices":[{"delta":{}}]}\n\ndata: [DONE]\n\n'
    events = run_stream(
        lambda request: httpx.Response(200, content=body, headers=SSE_HEADERS)
    )

    assert kinds(events) == ["emotion", "done"]
    assert events[0].value == "neutral"


def test_a_cut_before_the_tag_closes_settles_neutral_and_keeps_the_text():
    events = run_stream(
        lambda request: httpx.Response(
            200, content=sse(["[sur"]), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "done"]
    assert events[0].value == "neutral"
    assert events[1].value == "[sur"


def test_a_trailing_slash_on_the_ai_url_does_not_double():
    seen: dict = {}

    def handler(request: httpx.Request) -> httpx.Response:
        seen["url"] = str(request.url)
        return httpx.Response(200, content=sse(["Hi"]), headers=SSE_HEADERS)

    run_stream(handler, url=URL + "/")
    assert seen["url"] == f"{URL}/v1/chat/completions"


def test_no_key_sends_no_authorization_header():
    seen: dict = {}

    def handler(request: httpx.Request) -> httpx.Response:
        seen["auth"] = request.headers.get("authorization")
        return httpx.Response(200, content=sse(["Hi"]), headers=SSE_HEADERS)

    run_stream(handler, key="")
    assert seen["auth"] is None


def test_a_connect_error_is_unavailable_and_hides_the_key():
    def handler(request: httpx.Request) -> httpx.Response:
        raise httpx.ConnectError("connection refused", request=request)

    async def go() -> AiUnavailable:
        source = make_source(handler)
        try:
            with pytest.raises(AiUnavailable) as caught:
                await source.stream("hi", "panel", []).start()
            return caught.value
        finally:
            await source.aclose()

    error = asyncio.run(go())
    assert KEY not in str(error)
    assert KEY not in repr(error)
    assert error.__cause__ is None
    assert error.__suppress_context__ is True


def test_a_non_200_is_unavailable_and_keeps_the_body_out():
    def handler(request: httpx.Request) -> httpx.Response:
        return httpx.Response(500, text=f"upstream says {KEY}")

    async def go() -> AiUnavailable:
        source = make_source(handler)
        try:
            with pytest.raises(AiUnavailable) as caught:
                await source.stream("hi", "panel", []).start()
            return caught.value
        finally:
            await source.aclose()

    error = asyncio.run(go())
    assert "500" in str(error)
    assert KEY not in str(error)
    assert "upstream says" not in str(error)


def test_a_hub_without_an_ai_url_is_unavailable():
    source = make_source(lambda request: httpx.Response(200), url="")

    try:
        with pytest.raises(AiUnavailable):
            source.stream("hi", "panel", [])
    finally:
        asyncio.run(source.aclose())


def test_an_ai_url_without_a_scheme_is_unavailable():
    source = make_source(lambda request: httpx.Response(200), url="omlx.test:8088")

    try:
        with pytest.raises(AiUnavailable):
            source.stream("hi", "panel", [])
    finally:
        asyncio.run(source.aclose())


def test_the_deadline_stays_below_the_panel_socket_timeout():
    assert AI_DEADLINE_S == 50.0
    assert AI_DEADLINE_S < 60.0


def test_the_emotion_vocabulary_matches_the_panel():
    assert EMOTIONS == {
        "neutral",
        "happy",
        "curious",
        "sad",
        "angry",
        "surprised",
        "sleepy",
    }


def test_events_serialize_to_the_panel_protocol():
    assert AiEvent.emotion("curious").to_sse() == 'data: {"emotion":"curious"}\n\n'
    assert AiEvent.delta("Hi").to_sse() == 'data: {"delta":"Hi"}\n\n'
    assert AiEvent.error("upstream").to_sse() == 'data: {"error":"upstream"}\n\n'
    assert AiEvent.done().to_sse() == "data: [DONE]\n\n"


def test_the_stream_is_an_async_iterator():
    source = make_source(
        lambda request: httpx.Response(
            200, content=sse(["[happy] Hi"]), headers=SSE_HEADERS
        )
    )

    async def go() -> None:
        stream = source.stream("hi", "panel", [])
        try:
            assert isinstance(stream, AsyncIterator)
            assert await anext(stream) == AiEvent.emotion("happy")
            assert await anext(stream) == AiEvent.delta("Hi")
            assert await anext(stream) == AiEvent.done()
            with pytest.raises(StopAsyncIteration):
                await anext(stream)
        finally:
            await source.aclose()

    asyncio.run(go())


class _EndlessStream(httpx.AsyncByteStream):
    """One content chunk, then a read that only a close can break."""

    def __init__(self) -> None:
        self.closed = False

    async def __aiter__(self):
        yield b'data: {"choices":[{"delta":{"content":"[happy] Hi"}}]}\n\n'
        await asyncio.Event().wait()

    async def aclose(self) -> None:
        self.closed = True


def test_closing_the_stream_cancels_the_upstream_request():
    tracked = _EndlessStream()

    async def go() -> AiEvent:
        source = make_source(
            lambda request: httpx.Response(
                200, stream=tracked, headers=SSE_HEADERS
            )
        )
        try:
            stream = source.stream("hi", "panel", [])
            await stream.start()
            iterator = stream.__aiter__()
            first = await anext(iterator)
            await iterator.aclose()
            return first
        finally:
            await source.aclose()

    assert asyncio.run(go()) == AiEvent.emotion("happy")
    assert tracked.closed is True


class _BreakAfterOneChunk(httpx.AsyncByteStream):
    """One content chunk, then the transport reports a read failure."""

    async def __aiter__(self):
        yield b'data: {"choices":[{"delta":{"content":"[neutral] partial"}}]}\n\n'
        raise httpx.ReadError("connection reset")

    async def aclose(self) -> None:
        pass


def test_a_mid_stream_break_yields_partial_deltas_then_an_error():
    events = run_stream(
        lambda request: httpx.Response(
            200, stream=_BreakAfterOneChunk(), headers=SSE_HEADERS
        )
    )

    assert kinds(events) == ["emotion", "delta", "error"]
    assert events[0].value == "neutral"
    assert events[1].value == "partial"
    assert events[2] == AiEvent.error("upstream")
    assert "done" not in kinds(events)


class _SlowStream(httpx.AsyncByteStream):
    """A stream that keeps sending, so only the wall clock can stop it."""

    def __init__(self) -> None:
        self.closed = False

    async def __aiter__(self):
        for _ in range(200):
            yield b'data: {"choices":[{"delta":{"content":"x"}}]}\n\n'
            await asyncio.sleep(0.01)

    async def aclose(self) -> None:
        self.closed = True


def test_a_wall_clock_deadline_ends_the_turn_with_an_error(monkeypatch):
    tracked = _SlowStream()

    async def go() -> list[AiEvent]:
        source = make_source(
            lambda request: httpx.Response(
                200, stream=tracked, headers=SSE_HEADERS
            )
        )
        try:
            stream = source.stream("hi", "panel", [])
            await stream.start()
            # start() fixed the transport timeout at the real deadline; shorten
            # only the wall-clock guard so this test isolates that path.
            monkeypatch.setattr(ai_module, "AI_DEADLINE_S", 0.05)
            return [event async for event in stream]
        finally:
            await source.aclose()

    events = asyncio.run(go())

    assert events[0] == AiEvent.emotion("neutral")
    assert any(event.kind == "delta" for event in events)
    assert events[-1] == AiEvent.error("upstream")
    assert "done" not in kinds(events)
    assert tracked.closed is True


class _EndlessSourceStream:
    """A stand-in for AiStream that never ends by itself."""

    def __init__(self) -> None:
        self.closed = False

    async def __aiter__(self):
        yield AiEvent.emotion("neutral")
        yield AiEvent.delta("Hi")
        await asyncio.Event().wait()

    async def aclose(self) -> None:
        self.closed = True


def test_the_route_stream_closes_the_upstream_when_the_panel_leaves():
    fake = _EndlessSourceStream()

    async def go() -> None:
        iterator = ai_route._sse_events(fake, "hello")
        assert await anext(iterator) == 'data: {"emotion":"neutral"}\n\n'
        assert await anext(iterator) == 'data: {"delta":"Hi"}\n\n'
        await iterator.aclose()

    asyncio.run(go())
    assert fake.closed is True


@pytest.fixture
def store(tmp_path) -> SessionStore:
    return SessionStore(tmp_path / "ai.sqlite3", clock=FakeClock(1_000_000.0))


@pytest.fixture
def wire(monkeypatch, store):
    """Point the route at a mock oMLX and the temp session store."""

    sources: list[AiSource] = []

    def wire(handler, **overrides) -> AiSource:
        source = make_source(handler, **overrides)
        sources.append(source)
        monkeypatch.setattr(ai_route, "ai_source", source)
        monkeypatch.setattr(ai_route, "session_store", store)
        return source

    yield wire
    for source in sources:
        asyncio.run(source.aclose())


def test_chat_streams_the_normalized_events_and_stores_the_turn(wire, store):
    wire(
        lambda request: httpx.Response(
            200, content=FIXTURE.read_bytes(), headers=SSE_HEADERS
        )
    )

    response = client.post(
        "/api/v1/ai/chat",
        json={"text": "Tell me about the ocean"},
        headers=AUTH,
    )

    assert response.status_code == 200
    assert response.headers["content-type"].startswith("text/event-stream")
    assert response.headers["cache-control"] == "no-store"
    assert response.text == (
        'data: {"emotion":"curious"}\n\n'
        'data: {"delta":"The ocean "}\n\n'
        'data: {"delta":"covers 70%."}\n\n'
        "data: [DONE]\n\n"
    )
    assert store.get("panel") == [
        Turn("Tell me about the ocean", "The ocean covers 70%.")
    ]


def test_the_route_replays_the_last_eight_stored_turns(wire, store):
    for index in range(9):
        store.append("panel", f"question {index}", f"answer {index}")
    seen: dict = {}

    def handler(request: httpx.Request) -> httpx.Response:
        seen["body"] = json.loads(request.content)
        return httpx.Response(200, content=sse(["[neutral] ok"]), headers=SSE_HEADERS)

    wire(handler)
    response = client.post("/api/v1/ai/chat", json={"text": "next"}, headers=AUTH)

    assert response.status_code == 200
    messages = seen["body"]["messages"]
    assert len(messages) == 1 + 2 * 8 + 1
    assert messages[0]["role"] == "system"
    assert messages[1] == {"role": "user", "content": "question 1"}
    assert messages[2] == {"role": "assistant", "content": "answer 1"}
    assert messages[-1] == {"role": "user", "content": "next"}
    assert all("question 0" not in message["content"] for message in messages)


def test_a_cut_turn_shows_the_error_and_is_not_stored(wire, store):
    wire(
        lambda request: httpx.Response(
            200, stream=_BreakAfterOneChunk(), headers=SSE_HEADERS
        )
    )

    response = client.post("/api/v1/ai/chat", json={"text": "hi"}, headers=AUTH)

    assert response.status_code == 200
    assert response.text == (
        'data: {"emotion":"neutral"}\n\n'
        'data: {"delta":"partial"}\n\n'
        'data: {"error":"upstream"}\n\n'
    )
    assert "[DONE]" not in response.text
    assert store.get("panel") == []


def test_a_history_read_failure_uses_an_empty_transcript(
    monkeypatch, tmp_path, caplog
):
    seen: dict = {}

    def handler(request: httpx.Request) -> httpx.Response:
        seen["body"] = json.loads(request.content)
        return httpx.Response(200, content=sse(["[neutral] Hi"]), headers=SSE_HEADERS)

    source = make_source(handler)
    monkeypatch.setattr(ai_route, "ai_source", source)
    monkeypatch.setattr(ai_route, "session_store", SessionStore(tmp_path))
    try:
        with caplog.at_level(logging.WARNING, logger="app.routes.ai"):
            response = client.post(
                "/api/v1/ai/chat", json={"text": "hi"}, headers=AUTH
            )
    finally:
        asyncio.run(source.aclose())

    assert response.status_code == 200
    assert [message["role"] for message in seen["body"]["messages"]] == [
        "system",
        "user",
    ]
    assert any(
        "ai history read failed" in record.getMessage() for record in caplog.records
    )


def test_chat_answers_503_when_omlx_is_down(wire):
    def handler(request: httpx.Request) -> httpx.Response:
        raise httpx.ConnectError("connection refused", request=request)

    wire(handler)
    response = client.post("/api/v1/ai/chat", json={"text": "hi"}, headers=AUTH)

    assert response.status_code == 503
    assert response.json() == {
        "ok": False,
        "error": {"code": "ai_unavailable", "message": "oMLX is unreachable"},
    }


def test_chat_answers_503_without_an_ai_url(wire):
    wire(lambda request: httpx.Response(200), url="")
    response = client.post("/api/v1/ai/chat", json={"text": "hi"}, headers=AUTH)

    assert response.status_code == 503
    assert response.json()["error"]["code"] == "ai_unavailable"


def test_chat_rejects_an_empty_or_extra_field_prompt(wire):
    wire(lambda request: httpx.Response(200, content=sse(["Hi"]), headers=SSE_HEADERS))

    assert client.post("/api/v1/ai/chat", json={"text": ""}, headers=AUTH).status_code == 422
    assert (
        client.post(
            "/api/v1/ai/chat", json={"text": "hi", "model": "x"}, headers=AUTH
        ).status_code
        == 422
    )


def test_the_ai_routes_need_the_token():
    assert client.post("/api/v1/ai/chat", json={"text": "hi"}).status_code == 401
    assert client.get("/api/v1/ai/session").status_code == 401
    assert client.delete("/api/v1/ai/session").status_code == 401


def test_the_session_route_returns_and_clears_the_turns(monkeypatch, store):
    store.append("panel", "hello", "hi")
    monkeypatch.setattr(ai_route, "session_store", store)

    got = client.get("/api/v1/ai/session", headers=AUTH)
    assert got.status_code == 200
    assert got.json() == {
        "ok": True,
        "turns": [{"user": "hello", "assistant": "hi"}],
    }

    cleared = client.delete("/api/v1/ai/session", headers=AUTH)
    assert cleared.status_code == 200
    assert cleared.json() == {"ok": True}
    assert client.get("/api/v1/ai/session", headers=AUTH).json()["turns"] == []


def test_the_session_route_answers_503_when_the_store_is_unusable(
    monkeypatch, tmp_path
):
    monkeypatch.setattr(ai_route, "session_store", SessionStore(tmp_path))

    response = client.get("/api/v1/ai/session", headers=AUTH)

    assert response.status_code == 503
    assert response.json()["error"]["code"] == "ai_store_unavailable"


def test_the_key_never_reaches_a_log_line(caplog):
    events = run_stream(
        lambda request: httpx.Response(
            200, content=FIXTURE.read_bytes(), headers=SSE_HEADERS
        )
    )
    assert events

    def fail(request: httpx.Request) -> httpx.Response:
        raise httpx.ConnectError("connection refused", request=request)

    async def go() -> None:
        source = make_source(fail)
        with pytest.raises(AiUnavailable):
            await source.stream("hi", "panel", []).start()
        await source.aclose()

    with caplog.at_level(logging.DEBUG, logger="app.sources.ai"):
        asyncio.run(go())

    assert KEY not in caplog.text
    assert all(KEY not in record.getMessage() for record in caplog.records)

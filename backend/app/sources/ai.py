"""The oMLX relay: one streaming chat completion, normalized for the panel.

oMLX speaks the OpenAI SSE dialect. The panel should not have to: it gets one
``{"emotion": "..."}`` line, then ``{"delta": "..."}`` lines, then ``[DONE]``.
The emotion tag is parsed from the *accumulated* text, because the model can
split ``[curious]`` across chunks; nothing is emitted until the tag is settled,
so a partial ``[cur`` never flashes on the panel.

The relay owns one ``httpx.AsyncClient`` and gives up after 50 s, below the
panel's 60 s socket timeout. The key is only ever placed in the request's
Authorization header: it is not logged, not echoed in an error message and not
part of the request body.
"""

import asyncio
import json
import logging
from collections.abc import AsyncIterator, Mapping, Sequence
from dataclasses import dataclass
from typing import Literal

import httpx

from ..sessions import TURNS_KEPT, Turn
from ..settings import Settings, settings

logger = logging.getLogger(__name__)

# The hub gives up before the panel's 60 s socket timeout, so the panel always
# learns that the turn ended instead of timing out on its own.
AI_DEADLINE_S = 50.0

# A tag body is at most this long; a longer bracket run is ordinary text.
MAX_TAG_SCAN = 16

DEFAULT_PERSONA = "Pixl, the face on a 7-inch home instrument panel"

EMOTIONS = frozenset(
    {"neutral", "happy", "curious", "sad", "angry", "surprised", "sleepy"}
)

_SYSTEM_TEMPLATE = (
    "You are {persona}. Answer in at most two short sentences, under 240 "
    "characters. Start every reply with exactly one emotion tag from this "
    "list: [neutral] [happy] [curious] [sad] [angry] [surprised] [sleepy], "
    "then a space, then the reply. Never explain or repeat the tag."
)


def system_prompt(persona: str) -> str:
    """The one system message every turn carries; the persona is a phrase."""

    return _SYSTEM_TEMPLATE.format(persona=persona.strip() or DEFAULT_PERSONA)


@dataclass(frozen=True, slots=True)
class AiEvent:
    """One normalized event of a chat turn."""

    kind: Literal["emotion", "delta", "done", "error"]
    value: str = ""

    @classmethod
    def emotion(cls, value: str) -> "AiEvent":
        return cls("emotion", value)

    @classmethod
    def delta(cls, value: str) -> "AiEvent":
        return cls("delta", value)

    @classmethod
    def done(cls) -> "AiEvent":
        return cls("done")

    @classmethod
    def error(cls, code: str) -> "AiEvent":
        return cls("error", code)

    def to_sse(self) -> str:
        """The wire form: a data-only SSE line, then a blank separator."""

        if self.kind == "done":
            return "data: [DONE]\n\n"
        payload = json.dumps(
            {self.kind: self.value}, ensure_ascii=False, separators=(",", ":")
        )
        return f"data: {payload}\n\n"


class AiUnavailable(Exception):
    """oMLX could not be reached, is not configured, or refused the request."""


def _sse_payload(line: str) -> str | None:
    """The payload of a ``data:`` line, or None for comments and other fields."""

    if not line or line.startswith(":"):
        return None
    if not line.startswith("data:"):
        return None
    payload = line[5:].strip()
    return payload or None


def _delta_content(payload: str) -> str | None:
    """``choices[0].delta.content`` from one chunk, or None when it has none.

    ``reasoning_content`` is simply not read: a chunk that only carries
    reasoning yields None and never reaches the panel. A malformed chunk is a
    None too, so one bad line cannot end the turn.
    """

    try:
        chunk = json.loads(payload)
    except ValueError:
        return None
    choices = chunk.get("choices") if isinstance(chunk, Mapping) else None
    if not isinstance(choices, list) or not choices:
        return None
    first = choices[0]
    if not isinstance(first, Mapping):
        return None
    delta = first.get("delta")
    if not isinstance(delta, Mapping):
        return None
    content = delta.get("content")
    if not isinstance(content, str) or not content:
        return None
    return content


class _Normalizer:
    """Settles the leading emotion tag once, then passes deltas through."""

    def __init__(self) -> None:
        self._pending = ""
        self._settled = False
        self.chars = 0

    def feed(self, piece: str) -> list[AiEvent]:
        if self._settled:
            self.chars += len(piece)
            return [AiEvent.delta(piece)]
        self._pending += piece
        return self._settle()

    def finish(self) -> list[AiEvent]:
        """Settle a stream that ended before (or without) a closed tag."""

        if self._settled:
            return []
        if self._pending.strip():
            return self._decide("neutral", self._pending)
        self._settled = True
        self._pending = ""
        return [AiEvent.emotion("neutral")]

    def _settle(self) -> list[AiEvent]:
        text = self._pending
        start = 0
        while start < len(text) and text[start] in " \n\t\r":
            start += 1
        if start == len(text):
            return []  # nothing to judge yet
        if text[start] != "[":
            return self._decide("neutral", text)

        close = text.find("]", start + 1, start + 2 + MAX_TAG_SCAN)
        if close < 0:
            if len(text) - start - 1 > MAX_TAG_SCAN:
                # More than a tag body without a close: this is text.
                return self._decide("neutral", text)
            return []  # the tag may still be arriving

        tag = text[start + 1 : close].strip().lower()
        if not tag or not all(character.isalpha() or character == "_" for character in tag):
            return self._decide("neutral", text)

        rest = close + 1
        while rest < len(text) and text[rest] in " \n\t\r":
            rest += 1
        emotion = tag if tag in EMOTIONS else "neutral"
        self._settled = True
        self._pending = ""
        events = [AiEvent.emotion(emotion)]
        tail = text[rest:]
        if tail:
            self.chars += len(tail)
            events.append(AiEvent.delta(tail))
        return events

    def _decide(self, emotion: str, text: str) -> list[AiEvent]:
        self._settled = True
        self._pending = ""
        # A tag-less reply can start with the whitespace that would have
        # preceded a tag; strip it exactly as _settle strips before '['.
        text = text.lstrip(" \n\t\r")
        events = [AiEvent.emotion(emotion)]
        if text:
            self.chars += len(text)
            events.append(AiEvent.delta(text))
        return events


class AiStream:
    """One upstream chat completion, normalized to :class:`AiEvent`.

    ``start`` connects before any event is read, so the route can answer 503
    while the response headers are still unsent. ``aclose`` cancels the
    upstream read; the route calls it from its ``finally`` when the panel
    disconnects.
    """

    def __init__(
        self,
        client: httpx.AsyncClient,
        url: str,
        headers: Mapping[str, str],
        body: Mapping[str, object],
        session_id: str,
    ) -> None:
        self._client = client
        self._url = url
        self._headers = dict(headers)
        self._body = dict(body)
        self._session_id = session_id
        self._response: httpx.Response | None = None
        self._iterator: AsyncIterator[AiEvent] | None = None
        self._closed = False

    async def start(self) -> "AiStream":
        """Open the upstream stream; a failure is an :class:`AiUnavailable`."""

        if self._response is not None:
            return self
        try:
            request = self._client.build_request(
                "POST", self._url, json=self._body, headers=self._headers
            )
            request.extensions["timeout"] = httpx.Timeout(AI_DEADLINE_S).as_dict()
            response = await self._client.send(request, stream=True)
        except (httpx.HTTPError, httpx.InvalidURL, ValueError):
            raise AiUnavailable("oMLX request failed") from None

        if response.status_code != 200:
            await response.aclose()
            raise AiUnavailable(f"oMLX answered {response.status_code}")

        self._response = response
        return self

    async def aclose(self) -> None:
        """Drop the upstream response (and the socket it holds), if any."""

        self._closed = True
        iterator, self._iterator = self._iterator, None
        if iterator is not None:
            await iterator.aclose()
        await self._close_response()

    async def _close_response(self) -> None:
        response, self._response = self._response, None
        if response is not None:
            await response.aclose()

    def __aiter__(self) -> "AiStream":
        return self

    async def __anext__(self) -> AiEvent:
        if self._closed:
            raise StopAsyncIteration
        if self._iterator is None:
            if self._response is None:
                await self.start()
            self._iterator = self._iter_events()
        return await self._iterator.__anext__()

    async def _iter_events(self) -> AsyncIterator[AiEvent]:
        if self._response is None:
            await self.start()
        response = self._response
        assert response is not None
        normalizer = _Normalizer()
        broke = False

        try:
            try:
                async with asyncio.timeout(AI_DEADLINE_S):
                    async for line in response.aiter_lines():
                        payload = _sse_payload(line)
                        if payload is None:
                            continue
                        if payload == "[DONE]":
                            break
                        piece = _delta_content(payload)
                        if piece is None:
                            continue
                        for event in normalizer.feed(piece):
                            yield event
            except TimeoutError:
                # The transport timeout is the second guard; this catches a
                # stream that trickles past the wall-clock deadline.
                logger.warning(
                    "oMLX stream exceeded the %g s deadline", AI_DEADLINE_S
                )
                broke = True
            except (httpx.HTTPError, httpx.StreamError, ValueError) as exc:
                # The headers are long gone; end the turn with what arrived
                # and tell the panel it was cut, instead of raising through
                # the response.
                logger.warning("oMLX stream broke: %s", type(exc).__name__)
                broke = True

            for event in normalizer.finish():
                yield event
            if broke:
                yield AiEvent.error("upstream")
                return
            yield AiEvent.done()
            logger.debug(
                "ai: session %s streamed %d chars",
                self._session_id,
                normalizer.chars,
            )
        finally:
            await self._close_response()


class AiSource:
    """The process-wide oMLX client and its stream factory."""

    def __init__(
        self,
        *,
        url: str | None = None,
        key: str | None = None,
        model: str | None = None,
        persona: str | None = None,
        max_tokens: int | None = None,
        temperature: float | None = None,
        config: Settings | None = None,
        client: httpx.AsyncClient | None = None,
    ) -> None:
        config = config if config is not None else settings
        self._url = (url if url is not None else config.ai_url).strip().rstrip("/")
        self._key = key if key is not None else config.ai_key
        self._model = model if model is not None else config.ai_model
        self._persona = persona if persona is not None else config.ai_persona
        self._max_tokens = (
            max_tokens if max_tokens is not None else config.ai_max_tokens
        )
        self._temperature = (
            temperature if temperature is not None else config.ai_temperature
        )
        self._client = client
        self._owns_client = client is None

    @property
    def url(self) -> str:
        """The configured base URL, without a trailing slash (may be empty)."""

        return self._url

    def _client_or_create(self) -> httpx.AsyncClient:
        if self._client is None:
            self._client = httpx.AsyncClient(timeout=AI_DEADLINE_S)
        return self._client

    async def aclose(self) -> None:
        """Release the connection pool; an injected client belongs to its owner."""

        if self._client is not None and self._owns_client:
            await self._client.aclose()
            self._client = None

    def _headers(self) -> dict[str, str]:
        headers = {"Accept": "text/event-stream"}
        if self._key.strip():
            headers["Authorization"] = f"Bearer {self._key.strip()}"
        return headers

    def _body(self, text: str, history: Sequence[Turn]) -> dict[str, object]:
        messages: list[dict[str, str]] = [
            {"role": "system", "content": system_prompt(self._persona)}
        ]
        for turn in list(history)[-TURNS_KEPT:]:
            messages.append({"role": "user", "content": turn.user})
            messages.append({"role": "assistant", "content": turn.assistant})
        messages.append({"role": "user", "content": text})
        return {
            "model": self._model,
            "messages": messages,
            "max_tokens": self._max_tokens,
            "temperature": self._temperature,
            "stream": True,
            "chat_template_kwargs": {"enable_thinking": False},
        }

    def stream(self, text: str, session_id: str, history: Sequence[Turn]) -> AiStream:
        """Start a chat turn; nothing is sent until ``start()`` runs.

        ``history`` is the stored transcript (at most eight turns); it becomes
        user/assistant pairs between the system prompt and the new text.
        ``session_id`` names the turn in debug logs only.
        """

        if not self._url:
            raise AiUnavailable("oMLX is not configured")
        if not self._url.lower().startswith(("http://", "https://")):
            raise AiUnavailable("oMLX URL is not an http(s) URL")
        return AiStream(
            self._client_or_create(),
            f"{self._url}/v1/chat/completions",
            self._headers(),
            self._body(text, history),
            session_id,
        )


def ai_configured(config: Settings = settings) -> bool:
    """Whether the hub has an oMLX base URL to relay to."""

    return bool(config.ai_url.strip())


ai_source = AiSource()

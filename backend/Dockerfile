# syntax=docker/dockerfile:1

FROM python:3.12-slim AS builder

COPY --from=ghcr.io/astral-sh/uv:0.13.7 /uv /uvx /bin/

ENV UV_COMPILE_BYTECODE=1 \
    UV_LINK_MODE=copy \
    UV_PYTHON_DOWNLOADS=never

WORKDIR /app

COPY pyproject.toml uv.lock ./
RUN uv sync --frozen --no-dev

COPY app ./app


FROM python:3.12-slim AS runtime

ENV PYTHONDONTWRITEBYTECODE=1 \
    PYTHONUNBUFFERED=1 \
    PATH="/app/.venv/bin:$PATH"

RUN apt-get update \
    && apt-get install -y --no-install-recommends tzdata \
    && rm -rf /var/lib/apt/lists/*

RUN groupadd --system --gid 10001 panel \
    && useradd --system --uid 10001 --gid panel --home-dir /app --shell /usr/sbin/nologin panel \
    && mkdir -p /data \
    && chown panel:panel /data

WORKDIR /app

COPY --from=builder --chown=panel:panel /app /app

USER panel

EXPOSE 8097

# TLS is mandatory: the panels present BACKEND_TOKEN, and the hub's leaf comes
# from `make certs` (mounted read-only at /certs by compose).
CMD ["uvicorn", "app.main:app", "--host", "0.0.0.0", "--port", "8097", "--ssl-keyfile", "/certs/hub.key", "--ssl-certfile", "/certs/hub.crt"]

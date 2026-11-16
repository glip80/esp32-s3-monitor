#!/usr/bin/env bash
# TLS smoke test: the hub must serve HTTPS with the local CA on 8097 and the
# same port must refuse plain HTTP. Certs come from `make certs`.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
cd "$ROOT"

make certs
cd backend

# The test token, no upstream Home Assistant token, no macmon poll, no
# cam-dashboard poll, no board poll and no weather poll for this process only:
# the smoke must not need egress or a real board.
export BACKEND_TOKEN=test-token
export HASS_TOKEN=
export MACMON_URL=
export CAM_URL=
export PANEL_BASE_URL=
export PANEL_TOKEN=
export WEATHER_ENABLED=false

log=$(mktemp "${TMPDIR:-/tmp}/panel-hub-tls.XXXXXX")
uv run uvicorn app.main:app --host 127.0.0.1 --port 8097 \
  --ssl-keyfile certs/hub.key --ssl-certfile certs/hub.crt >"$log" 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; rm -f "$log"' EXIT

https() {
  curl --fail --silent --show-error --cacert certs/ca.crt \
    --resolve ap-mini.local:8097:127.0.0.1 https://ap-mini.local:8097/healthz
}

# uvicorn needs a moment to bind; give up as soon as it dies instead of waiting.
ready=0
for _ in $(seq 1 40); do
  if https >/dev/null 2>&1; then
    ready=1
    break
  fi
  if ! kill -0 "$pid" 2>/dev/null; then
    echo "uvicorn exited before serving HTTPS:" >&2
    cat "$log" >&2
    exit 1
  fi
  sleep 0.25
done
if [ "$ready" != 1 ]; then
  echo "HTTPS did not answer within 10s:" >&2
  cat "$log" >&2
  exit 1
fi

echo "HTTPS: $(https)"

# The TLS listener must not answer plain HTTP at all: any status, even 4xx/5xx,
# would mean the port spoke HTTP.
plain_status=$(curl --silent --max-time 2 --output /dev/null \
    --write-out '%{http_code}' http://127.0.0.1:8097/healthz || true)
if [ -n "$plain_status" ] && [ "$plain_status" != "000" ]; then
    echo "plain HTTP unexpectedly answered with $plain_status" >&2
    exit 1
fi

echo "TLS smoke passed: HTTPS served, plain HTTP refused"

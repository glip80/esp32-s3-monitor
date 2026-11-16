#!/bin/sh
# macmon installer.
#
# Copies the daemon out of the repo into Application Support (so deleting a
# worktree does not break the service) and runs it as a per-user LaunchAgent.
# No sudo anywhere.
set -eu

LABEL=local.macmon
PORT=${MACMON_PORT:-9100}
DEST="$HOME/Library/Application Support/macmon"
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
LOG="$HOME/Library/Logs/macmon.log"
SRC="$(cd "$(dirname "$0")" && pwd)/macmon.py"
DOMAIN="gui/$(id -u)"

pick_python() {
    for candidate in /opt/homebrew/bin/python3 /usr/local/bin/python3 /usr/bin/python3; do
        if [ -x "$candidate" ]; then
            printf '%s' "$candidate"
            return 0
        fi
    done
    command -v python3 || true
}

lan_ip() {
    ipconfig getifaddr en1 2>/dev/null || ipconfig getifaddr en0 2>/dev/null || echo "127.0.0.1"
}

case "${1:-install}" in
install)
    PY=$(pick_python)
    if [ -z "$PY" ]; then
        echo "macmon: no python3 found" >&2
        exit 1
    fi

    mkdir -p "$DEST" "$(dirname "$PLIST")"
    install -m 0755 "$SRC" "$DEST/macmon.py"

    cat >"$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key><string>$LABEL</string>
    <key>ProgramArguments</key>
    <array>
        <string>$PY</string>
        <string>$DEST/macmon.py</string>
        <string>--port</string><string>$PORT</string>
        <string>--host</string><string>0.0.0.0</string>
    </array>
    <key>RunAtLoad</key><true/>
    <key>KeepAlive</key><true/>
    <key>ProcessType</key><string>Background</string>
    <key>EnvironmentVariables</key>
    <dict>
        <key>PATH</key><string>/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin</string>
    </dict>
    <key>StandardOutPath</key><string>$LOG</string>
    <key>StandardErrorPath</key><string>$LOG</string>
</dict>
</plist>
EOF

    launchctl bootout "$DOMAIN/$LABEL" 2>/dev/null || true
    # bootout returns before the job is gone; bootstrapping into the gap fails
    # with a bare EIO, so wait for the label to disappear and retry once.
    i=0
    while [ $i -lt 20 ] && launchctl print "$DOMAIN/$LABEL" >/dev/null 2>&1; do
        i=$((i + 1))
        sleep 0.2
    done
    launchctl bootstrap "$DOMAIN" "$PLIST" 2>/dev/null || {
        sleep 1
        launchctl bootstrap "$DOMAIN" "$PLIST"
    }

    sleep 2
    echo "macmon installed as $LABEL"
    echo "  endpoint  http://$(lan_ip):$PORT/metrics.json"
    echo "  log       $LOG"
    if curl -fsS --max-time 3 "http://127.0.0.1:$PORT/metrics.json" >/dev/null 2>&1; then
        echo "  status    answering"
    else
        echo "  status    not answering yet - see the log"
    fi
    ;;
status)
    launchctl print "$DOMAIN/$LABEL" 2>/dev/null | grep -E "state|pid|path" | sed 's/^/  /' || echo "  not loaded"
    if curl -fsS --max-time 3 "http://127.0.0.1:$PORT/metrics.json" >/dev/null 2>&1; then
        echo "  endpoint  http://$(lan_ip):$PORT/metrics.json answers"
    else
        echo "  endpoint  not answering"
    fi
    ;;
uninstall)
    launchctl bootout "$DOMAIN/$LABEL" 2>/dev/null || true
    rm -f "$PLIST"
    echo "macmon uninstalled (the copy in $DEST is left in place)"
    ;;
ip)
    lan_ip
    ;;
*)
    echo "usage: $0 [install|status|uninstall|ip]" >&2
    exit 2
    ;;
esac

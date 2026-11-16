#!/usr/bin/env python3
"""macmon -- macOS performance endpoint for the ESP32-S3 panel.

Serves one JSON document on http://0.0.0.0:9100/metrics.json that the board
polls every couple of seconds.  Everything is stdlib, and nothing needs root:

  * CPU (total and per core), GPU, core frequencies, CPU/GPU temperature, fan
    RPM and package power come from `macmon pipe`, which reads Apple's IOReport
    counters without sudo.  If macmon is missing those fields are simply absent
    and the panel shows "--" for them.
  * Memory breakdown is read from `vm_stat` page counts, swap from
    `sysctl vm.swapusage`, uptime from `kern.boottime`.
  * Network rates come from `netstat -ibn` counters, differentiated between
    samples.
  * Disk use comes from `statvfs` on the data volume.
  * The process table is the instantaneous CPU view from `top`, sampled in its
    own thread so a slow sample never delays a request.

The endpoint is deliberately a cache: sampling happens on a fixed tick and a
request only serialises the last sample, so the board's 2 s poll never waits on
`top`.

It has no authentication and listens on every interface by default, because the
panel on the LAN is the only client. Bind `--host 127.0.0.1` if the network is
not trusted.
"""

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DEFAULT_PORT = 9100
DEFAULT_INTERVAL = 2.0
PROC_LIMIT = 8
PROC_INTERVAL = 3.0
MIB = 1024.0
GIB = 1024.0 * 1024.0 * 1024.0


# ---------------------------------------------------------------------------
# Small process helpers
# ---------------------------------------------------------------------------
def run(cmd, timeout=5.0):
    """Run a command and return stdout, or "" when it fails."""
    try:
        out = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            timeout=timeout,
            check=False,
        )
        return out.stdout.decode("utf-8", "replace")
    except (OSError, subprocess.SubprocessError):
        return ""


MACMON_CANDIDATES = (
    "/opt/homebrew/bin/macmon",
    "/usr/local/bin/macmon",
    "/opt/local/bin/macmon",
    "/usr/bin/macmon",
)


def find_macmon():
    """Absolute path of macmon, because launchd gives us a minimal PATH."""
    for path in MACMON_CANDIDATES:
        if os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    return shutil.which("macmon")


def pct(value):
    """macmon reports some ratios as 0..1 and calls the field "_pct"."""
    if value is None:
        return None
    value = float(value)
    return value * 100.0 if value <= 1.5 else value


# ---------------------------------------------------------------------------
# macmon pipe reader
# ---------------------------------------------------------------------------
class MacmonPipe(threading.Thread):
    """Keeps the newest `macmon pipe` sample; restarts the child when it dies."""

    def __init__(self):
        super().__init__(daemon=True, name="macmon-pipe")
        self._sample = None
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._proc = None
        self._binary = find_macmon()
        self.available = self._binary is not None

    def latest(self):
        with self._lock:
            return self._sample

    def stop(self):
        self._stop.set()
        if self._proc is not None:
            try:
                self._proc.kill()
            except OSError:
                pass

    def run(self):
        if not self.available:
            return
        while not self._stop.is_set():
            try:
                self._proc = subprocess.Popen(
                    [self._binary, "pipe", "-i", "1000"],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.DEVNULL,
                    text=True,
                    bufsize=1,
                )
            except OSError:
                return
            for line in self._proc.stdout:
                if not line.startswith("{"):
                    continue
                try:
                    sample = json.loads(line)
                except ValueError:
                    continue
                with self._lock:
                    self._sample = sample
                if self._stop.is_set():
                    break
            try:
                self._proc.wait(timeout=2)
            except (OSError, subprocess.SubprocessError):
                self._proc.kill()
            if self._stop.is_set():
                break
            time.sleep(2)


# ---------------------------------------------------------------------------
# Process table
# ---------------------------------------------------------------------------
PROC_ROW = re.compile(r"^\s*(\d+)\s+(\S+)\s+([\d.]+)\s+([\d.]+)([KMG]?)[-+]?\s*$")


def parse_top(text):
    """Return (rows, total) from a `top -l 2` sample, using the last table."""
    rows = []
    total = None
    for line in text.splitlines():
        m = re.match(r"^Processes:\s+(\d+)\s+total", line)
        if m:
            total = int(m.group(1))
            continue
        m = PROC_ROW.match(line)
        if m and len(rows) < PROC_LIMIT * 2:
            scale = {"K": 1.0, "M": 1024.0, "G": 1024.0 * 1024.0, "": 1.0}[m.group(5)]
            rows.append(
                {
                    "pid": int(m.group(1)),
                    "name": m.group(2)[:20],
                    "cpu": float(m.group(3)),
                    "mem_kb": int(float(m.group(4)) * scale),
                }
            )
    if total is None:
        return None, None
    return rows[-PROC_LIMIT:], total


class Procs(threading.Thread):
    """Samples `top` on its own cadence and keeps the newest CPU-sorted rows."""

    def __init__(self):
        super().__init__(daemon=True, name="procs")
        self.rows = []
        self.total = 0
        self._lock = threading.Lock()
        self._stop = threading.Event()

    def snapshot(self):
        with self._lock:
            return list(self.rows), self.total

    def stop(self):
        self._stop.set()

    def run(self):
        while not self._stop.is_set():
            started = time.monotonic()
            text = run(
                [
                    "top",
                    "-l",
                    "2",
                    "-s",
                    "1",
                    "-n",
                    str(PROC_LIMIT),
                    "-o",
                    "cpu",
                    "-stats",
                    "pid,command,cpu,mem",
                ],
                timeout=12,
            )
            rows, total = parse_top(text)
            if rows:
                with self._lock:
                    self.rows, self.total = rows, total
            # top takes a couple of seconds; waiting the full interval after it
            # would put the table 6 s behind the panel.
            elapsed = time.monotonic() - started
            self._stop.wait(max(0.2, PROC_INTERVAL - elapsed))


# ---------------------------------------------------------------------------
# Sampler
# ---------------------------------------------------------------------------
def read_memory():
    """Memory breakdown in KiB from vm_stat page counts."""
    out = run(["vm_stat"])
    page = 4096
    m = re.search(r"page size of (\d+) bytes", out)
    if m:
        page = int(m.group(1))

    pages = {}
    for line in out.splitlines():
        m = re.match(r"^([A-Za-z][^:]*):\s+(\d+)\.\s*$", line)
        if m:
            pages[m.group(1).strip()] = int(m.group(2))

    def kb(name):
        return pages.get(name, 0) * page / 1024.0

    wired = kb("Pages wired down")
    compressed = kb("Pages occupied by compressor")
    active = kb("Pages active")
    free = kb("Pages free") + kb("Pages speculative")
    inactive = kb("Pages inactive")

    total = 0
    for line in run(["sysctl", "-n", "hw.memsize"]).splitlines():
        try:
            total = int(line.strip()) // 1024
        except ValueError:
            pass

    if total == 0:
        total = int(free + inactive + active + wired)

    # Segment split that adds up to `used`: active / inactive (file cache) /
    # wired / compressed.  Activity Monitor calls the first two App + Cached.
    app = max(0.0, active)
    # Activity Monitor's "Memory Used" leaves file cache (inactive) out of the
    # used figure: app + wired + compressed.  The panel draws the cache as its
    # own segment, so the bar still adds up to the total.
    used = max(0.0, active + wired + compressed)

    swap_total = swap_used = 0.0
    m = re.search(
        r"total = ([\d.]+)M\s+used = ([\d.]+)M",
        run(["sysctl", "-n", "vm.swapusage"]),
    )
    if m:
        swap_total = float(m.group(1)) * 1024.0
        swap_used = float(m.group(2)) * 1024.0

    return {
        "total_kb": int(total),
        "used_kb": int(used),
        "app_kb": int(app),
        "wired_kb": int(wired),
        "cached_kb": int(inactive),
        "compressed_kb": int(compressed),
        "free_kb": int(free),
        "swap_total_kb": int(swap_total),
        "swap_used_kb": int(swap_used),
    }


def default_interface():
    out = run(["route", "-n", "get", "default"])
    m = re.search(r"^\s*interface:\s+(\S+)", out, re.M)
    return m.group(1) if m else "en0"


def net_counters(iface):
    """Cumulative (rx_bytes, tx_bytes) for one interface, or None."""
    out = run(["netstat", "-ibn"])
    best = None
    for line in out.splitlines():
        parts = line.split()
        if len(parts) < 10 or parts[0] != iface:
            continue
        if not parts[2].startswith("<Link"):
            continue
        try:
            rx, tx = int(parts[6]), int(parts[9])
        except (ValueError, IndexError):
            continue
        best = (rx, tx)
        break
    if best is None:
        for line in out.splitlines():
            parts = line.split()
            if len(parts) < 10 or parts[0] != iface:
                continue
            try:
                rx, tx = int(parts[6]), int(parts[9])
            except (ValueError, IndexError):
                continue
            best = (rx, tx)
            break
    return best


def disk_usage():
    path = "/System/Volumes/Data"
    if not os.path.isdir(path):
        path = "/"
    try:
        st = os.statvfs(path)
    except OSError:
        return {"total_kb": 0, "free_kb": 0}
    total = st.f_blocks * st.f_frsize / 1024.0
    free = st.f_bavail * st.f_frsize / 1024.0
    return {"total_kb": int(total), "free_kb": int(free)}


def uptime_s():
    out = run(["sysctl", "-n", "kern.boottime"])
    m = re.search(r"sec = (\d+)", out)
    if not m:
        return 0
    return max(0, int(time.time()) - int(m.group(1)))


def host_name():
    name = run(["scutil", "--get", "ComputerName"]).strip()
    if name:
        return name
    return os.uname().nodename.split(".")[0]


def os_version():
    version = run(["sw_vers", "-productVersion"]).strip()
    return ("macOS " + version) if version else os.uname().sysname


class Sampler(threading.Thread):
    def __init__(self, interval, macmon_pipe, procs):
        super().__init__(daemon=True, name="sampler")
        self.interval = interval
        self.macmon = macmon_pipe
        self.procs = procs
        self._lock = threading.Lock()
        self._body = b"{}"
        self._stop = threading.Event()

        self.host = host_name()
        self.os = os_version()
        self.iface = default_interface()
        self._last_net = None
        self._last_net_t = None

    def stop(self):
        self._stop.set()

    def body(self):
        with self._lock:
            return self._body

    def _net(self):
        now = time.monotonic()
        counters = net_counters(self.iface)
        rx_bps = tx_bps = 0.0
        if counters is not None:
            if self._last_net is not None and self._last_net_t is not None:
                dt = max(1e-3, now - self._last_net_t)
                rx_bps = max(0.0, (counters[0] - self._last_net[0]) / dt)
                tx_bps = max(0.0, (counters[1] - self._last_net[1]) / dt)
            self._last_net = counters
            self._last_net_t = now
        return {"iface": self.iface, "rx_bps": int(rx_bps), "tx_bps": int(tx_bps)}

    def tick(self):
        """Collect one sample and publish it as the served body."""
        sample = self.macmon.latest() or {}
        cores_pct, cores_mhz = [], []
        for cluster in ("pcpu_cores", "ecpu_cores"):
            for core in sample.get(cluster) or []:
                cores_pct.append(round(pct(core.get("active_ratio")) or 0.0, 1))
                cores_mhz.append(int(core.get("freq_mhz") or 0))

        temp = sample.get("temp") or {}
        fans = sample.get("fans") or [{}]
        memory = sample.get("memory") or {}
        rows, total_procs = self.procs.snapshot()

        doc = {
            "ok": True,
            "host": self.host,
            "os": self.os,
            "interval": self.interval,
            "updated": round(time.time(), 3),
            "uptime_s": uptime_s(),
            "load": [round(v, 2) for v in os.getloadavg()],
            "cpu": round(pct(sample.get("cpu_usage_pct")) or 0.0, 1),
            "cores": cores_pct,
            "core_mhz": cores_mhz,
            "p_count": len(sample.get("pcpu_cores") or []),
            "gpu": round(pct(sample.get("gpu_active_ratio")) or 0.0, 1),
            "gpu_mhz": int(sample.get("gpu_freq_mhz") or 0),
            "gpu_temp": round(float(temp.get("gpu_temp_avg") or 0.0), 1),
            "cpu_temp": round(float(temp.get("cpu_temp_avg") or 0.0), 1),
            "fan_rpm": int(fans[0].get("rpm") or 0) if fans else 0,
            "pkg_w": round(float(sample.get("all_power") or 0.0), 1),
            "mem": read_memory(),
            "disk": disk_usage(),
            "net": self._net(),
            "procs": rows,
            "proc_total": total_procs or 0,
        }
        if memory.get("pressure_percent") is not None:
            doc["mem"]["pressure"] = int(memory["pressure_percent"])

        body = json.dumps(doc, separators=(",", ":")).encode()
        with self._lock:
            self._body = body

    def run(self):
        while not self._stop.is_set():
            started = time.monotonic()
            self.tick()
            elapsed = time.monotonic() - started
            self._stop.wait(max(0.2, self.interval - elapsed))


# ---------------------------------------------------------------------------
# HTTP
# ---------------------------------------------------------------------------
class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "macmon"
    sampler = None

    def log_message(self, fmt, *args):  # keep launchd logs quiet
        pass

    def _send(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self):
        path = self.path.split("?")[0]
        if path in ("/metrics.json", "/json"):
            self._send(200, self.sampler.body(), "application/json")
            return
        if path == "/":
            self._send(200, PAGE, "text/html; charset=utf-8")
            return
        if path == "/healthz":
            self._send(200, b"ok", "text/plain")
            return
        self._send(404, b"not found", "text/plain")


PAGE = b"""<!doctype html>
<meta charset="utf-8"><title>macmon</title>
<style>
 body{background:#0b0d11;color:#e6edf3;font:13px ui-monospace,Menlo,monospace;padding:16px}
 pre{white-space:pre-wrap;line-height:1.45}
 h1{font-size:14px;color:#4c9aff;font-weight:600}
</style>
<h1>macmon /metrics.json</h1><pre id="p">loading...</pre>
<script>
async function tick(){
  try{const r=await fetch('/metrics.json');const j=await r.json();
    document.getElementById('p').textContent=JSON.stringify(j,null,2);}
  catch(e){document.getElementById('p').textContent='offline: '+e;}
}
tick();setInterval(tick,2000);
</script>
"""


def main(argv=None):
    ap = argparse.ArgumentParser(description="macOS metrics endpoint for the ESP32 panel")
    ap.add_argument("-p", "--port", type=int, default=DEFAULT_PORT)
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("-i", "--interval", type=float, default=DEFAULT_INTERVAL)
    ap.add_argument("--once", action="store_true", help="print one sample and exit")
    args = ap.parse_args(argv)

    macmon_pipe = MacmonPipe()
    procs = Procs()
    sampler = Sampler(args.interval, macmon_pipe, procs)

    if args.once:
        macmon_pipe.start()
        procs.start()
        # let both children produce a first sample, then take one tick
        time.sleep(2.5)
        sampler.tick()
        sys.stdout.write(sampler.body().decode() + "\n")
        macmon_pipe.stop()
        procs.stop()
        return 0

    if not macmon_pipe.available:
        sys.stderr.write("macmon not found: CPU/GPU/temperature fields will be empty\n")

    macmon_pipe.start()
    procs.start()
    sampler.start()

    handler = type("BoundHandler", (Handler,), {"sampler": sampler})
    httpd = ThreadingHTTPServer((args.host, args.port), handler)
    httpd.daemon_threads = True

    stop = threading.Event()

    def request_stop(*_):
        # Only set the flag here: BaseServer.shutdown() blocks until
        # serve_forever() returns, so it cannot be called from a signal handler
        # running on the thread that is inside serve_forever().
        stop.set()

    signal.signal(signal.SIGTERM, request_stop)
    signal.signal(signal.SIGINT, request_stop)

    server = threading.Thread(
        target=httpd.serve_forever,
        kwargs={"poll_interval": 0.5},
        name="http",
        daemon=True,
    )
    server.start()

    print("macmon serving http://%s:%d/metrics.json (interval %.1fs)" % (args.host, args.port, args.interval))
    try:
        while not stop.wait(0.5):
            pass
    finally:
        macmon_pipe.stop()
        procs.stop()
        sampler.stop()
        httpd.shutdown()
        server.join(timeout=2)
    return 0


if __name__ == "__main__":
    sys.exit(main())

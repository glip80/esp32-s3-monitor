#!/usr/bin/env python3
"""Decode a framebuffer thumbnail captured from the serial console into a PNG.

The firmware prints, after boot:

    THUMB-BEGIN <cols> <rows>
    THUMB <base64 chunk>
    ...                         (one line per chunk, RGB888, row-major)
    THUMB-END

Usage:
    python decode_thumb.py boot.log out.png [--scale 5]

Needs no third-party packages: PNG is written with zlib from the stdlib.
"""
import argparse
import base64
import re
import struct
import sys
import zlib


def parse(text):
    lines = text.splitlines()
    start = next(i for i, l in enumerate(lines) if l.startswith("THUMB-BEGIN"))
    cols, rows = map(int, lines[start].split()[1:4])
    chunks = []
    for line in lines[start + 1:]:
        if line.startswith("THUMB-END"):
            break
        m = re.search(r"THUMB ([A-Za-z0-9+/=]+)", line)
        if m:
            chunks.append(m.group(1))
    payload = "".join(chunks)
    payload += "=" * (-len(payload) % 4)
    raw = base64.b64decode(payload)
    need = cols * rows * 3
    if len(raw) < need:
        # A dropped console line costs a few pixels at the very end; pad rather
        # than refuse, and say so.
        print(f"warning: {need - len(raw)} byte(s) missing, padding", file=sys.stderr)
        raw = raw.ljust(need, b"\0")
    return cols, rows, raw[:need]


def upscale(cols, rows, raw, scale):
    w, h = cols * scale, rows * scale
    out = bytearray(w * h * 3)
    for y in range(h):
        sy = y // scale
        row = sy * cols * 3
        for x in range(w):
            src = row + (x // scale) * 3
            dst = (y * w + x) * 3
            out[dst:dst + 3] = raw[src:src + 3]
    return w, h, bytes(out)


def write_png(path, w, h, rgb):
    def chunk(tag, data):
        body = struct.pack(">I", len(data)) + tag + data
        return body + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    scanlines = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    header = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", header))
        f.write(chunk(b"IDAT", zlib.compress(scanlines)))
        f.write(chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("log")
    ap.add_argument("png")
    ap.add_argument("--scale", type=int, default=5, help="nearest-neighbour upscale")
    args = ap.parse_args()

    with open(args.log, "rb") as f:
        text = f.read().decode("utf-8", "replace")
    cols, rows, raw = parse(text)
    w, h, big = upscale(cols, rows, raw, args.scale)
    write_png(args.png, w, h, big)
    print(f"{cols}x{rows} -> {args.png} ({w}x{h})")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""check_layout -- assert the partition table is legal and the image fits.

The table in `partitions.csv` is the single source of truth for every offset on
this board. A wrong number there is not a build error: ESP-IDF writes the table,
the bootloader trusts it, and the failure shows up later as an OTA that
overwrites the other slot or a partition that runs past the end of the flash.
This checker makes that class of mistake a host-side gate, with no ESP-IDF
build and no board:

  python3 tools/check_layout.py            report only (exit 0)
  python3 tools/check_layout.py --assert   exit 1 when any check fails

Without `--assert` a failing verdict is still printed but the exit status stays
0; `--assert` is what turns it into the gate. A missing image is a failing
verdict in both modes, because the fit cannot be checked without it.

The input is the CSV and `build/esp32_s3_monitor.bin` from a completed
`make build`. One JSON line goes to stdout, so a later task can consume it:

  {"slot_kb":7680,"app_bytes":1745584,"fill_pct":22.2,
   "end":"0x2000000","flash":"0x2000000","verdict":"pass"}

Checks (all are assertions under `--assert`):

  * every offset and size is 4 KiB aligned, and every app partition is also
    64 KiB aligned (the bootloader maps apps on a 64 KiB boundary);
  * partitions are contiguous -- no overlap, no stray gap where the next
    should start. The 64 KiB pad in front of an app partition (here
    0x12000 -> 0x20000) is the only legal gap;
  * exactly two app partitions, `ota_0` and `ota_1`, with equal sizes, and
    `ota_1.offset == ota_0.offset + ota_0.size`;
  * an `otadata` (data/ota) partition exists;
  * a `storage` partition, when present, is data and ends inside the module
    (the 32 MB end rule below already forces the tail to be covered);
  * the last partition ends exactly at the flash size;
  * the app image fills no more than 75 % of a slot.

Offsets may be left blank, as ESP-IDF allows: the first is placed at 0x9000
(after the partition table) and each later one starts where the previous ends.
"""

import argparse
import json
import pathlib
import sys

REPO = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_CSV = REPO / "partitions.csv"
DEFAULT_BIN = REPO / "build" / "esp32_s3_monitor.bin"
DEFAULT_FLASH = 0x2000000  # the 32 MB octal part fitted to this module

ALIGN = 0x1000
APP_ALIGN = 0x10000  # esp_partition app entries map on a 64 KiB boundary
FIRST_OFFSET = 0x9000  # one sector after the 0x8000 partition table
FILL_LIMIT = 0.75


class LayoutError(Exception):
    """The CSV itself cannot be read."""


class Partition:
    def __init__(self, name, ptype, subtype, offset, size, flags):
        self.name = name
        self.type = ptype.lower()
        self.subtype = subtype.lower()
        self.offset = offset
        self.size = size
        self.flags = flags

    @property
    def end(self):
        return self.offset + self.size


def parse_number(text):
    """Accept `0x780000`, `7680`, and ESP-IDF's `1K` / `1M` suffixes."""
    cleaned = text.strip().upper()
    scale = 1
    if cleaned.endswith("K"):
        scale = 1024
        cleaned = cleaned[:-1]
    elif cleaned.endswith("M"):
        scale = 1024 * 1024
        cleaned = cleaned[:-1]
    try:
        return int(cleaned, 0) * scale
    except ValueError as exc:
        raise LayoutError(f"cannot parse number {text!r}") from exc


def parse_csv(path):
    partitions = []
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise LayoutError(f"cannot read {path}: {exc}") from exc

    for lineno, raw in enumerate(lines, 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 5:
            raise LayoutError(f"{path}:{lineno}: expected at least 5 fields")
        name, ptype, subtype, offset_text, size_text = fields[:5]
        flags = fields[5] if len(fields) > 5 else ""
        if not name or not ptype or not subtype or not size_text:
            raise LayoutError(f"{path}:{lineno}: name, type, subtype and size are required")

        size = parse_number(size_text)
        if size <= 0:
            raise LayoutError(f"{path}:{lineno}: {name}: size must be positive")
        if offset_text:
            offset = parse_number(offset_text)
        elif partitions:
            offset = partitions[-1].end
            if ptype.lower() == "app":
                offset = (offset + APP_ALIGN - 1) & ~(APP_ALIGN - 1)
        else:
            offset = 0x9000  # first partition after the 0x8000 partition table
        partitions.append(Partition(name, ptype, subtype, offset, size, flags))

    if not partitions:
        raise LayoutError(f"{path}: no partitions found")
    return partitions


def check(partitions, flash, app_bytes):
    errors = []

    def fail(message):
        errors.append(message)

    # Names must be unique; the bootloader and `esp_partition_find_first` both
    # address a partition by name.
    names = {}
    for part in partitions:
        if part.name in names:
            fail(f"{part.name}: duplicate partition name")
        names[part.name] = part

    # 4 KiB alignment, offset and size: the flash sector is the smallest unit
    # an app/data partition can start on or cover. The app slots need one more
    # bit: the bootloader maps an app on a 64 KiB boundary, so an app partition
    # that is only 4 KiB aligned would fail to boot.
    for part in partitions:
        if part.offset % ALIGN:
            fail(f"{part.name}: offset 0x{part.offset:x} is not 4 KiB aligned")
        if part.size % ALIGN:
            fail(f"{part.name}: size 0x{part.size:x} is not 4 KiB aligned")
        if part.type == "app" and part.offset % APP_ALIGN:
            fail(
                f"{part.name}: app offset 0x{part.offset:x} is not 64 KiB aligned"
            )

    if partitions[0].offset < FIRST_OFFSET:
        fail(
            f"{partitions[0].name}: offset 0x{partitions[0].offset:x} runs into "
            f"the partition table at 0x8000"
        )

    # Contiguity: every partition starts where the previous one ended, except
    # that an app partition starts on the next 64 KiB boundary. That pad is the
    # only legal gap; anything else is a wasted hole or a stale offset.
    previous = None
    for part in partitions:
        if previous is not None:
            expected = previous.end
            if part.type == "app":
                expected = (expected + APP_ALIGN - 1) & ~(APP_ALIGN - 1)
            if part.offset < previous.end:
                fail(
                    f"{part.name}: offset 0x{part.offset:x} overlaps {previous.name}, "
                    f"which ends at 0x{previous.end:x}"
                )
            elif part.offset != expected:
                fail(
                    f"{part.name}: offset 0x{part.offset:x} leaves a "
                    f"{part.offset - previous.end} byte gap after {previous.name} "
                    f"(ends 0x{previous.end:x}, next start 0x{expected:x})"
                )
        previous = part

    # Two app slots, equal size, ota_1 immediately after ota_0.
    apps = [part for part in partitions if part.type == "app"]
    if len(apps) != 2:
        fail(f"expected two app partitions, found {len(apps)}: "
             + ", ".join(part.name for part in apps))
    else:
        ota_0 = names.get("ota_0")
        ota_1 = names.get("ota_1")
        if ota_0 is None or ota_1 is None:
            fail("app partitions must be named ota_0 and ota_1")
        else:
            if ota_0.subtype != "ota_0" or ota_1.subtype != "ota_1":
                fail("ota_0/ota_1 must carry the ota_0/ota_1 subtypes")
            if ota_0.size != ota_1.size:
                fail(
                    f"OTA slots differ: ota_0 0x{ota_0.size:x} bytes, "
                    f"ota_1 0x{ota_1.size:x} bytes"
                )
            if ota_1.offset != ota_0.offset + ota_0.size:
                fail(
                    f"ota_1: offset 0x{ota_1.offset:x} != ota_0.offset + ota_0.size "
                    f"(0x{ota_0.offset + ota_0.size:x})"
                )

    # otadata decides which slot boots.
    if not any(part.type == "data" and part.subtype == "ota" for part in partitions):
        fail("no otadata partition (data/ota): the bootloader cannot choose a slot")

    # The reserved storage tail must fit inside the module; it is not mounted
    # by the firmware, but an out-of-range end would still corrupt a slot.
    # The end check below names the partition, so it covers storage too.
    storage = names.get("storage")
    if storage is not None and storage.type != "data":
        fail(f"storage: type is {storage.type!r}, expected data")

    # The table must cover the module exactly: a shorter table silently
    # discards flash, a longer one runs past the chip.
    last = partitions[-1]
    if last.end != flash:
        fail(
            f"{last.name}: table ends at 0x{last.end:x}, flash size is 0x{flash:x} "
            f"({'short by' if last.end < flash else 'past the end by'} "
            f"{abs(flash - last.end)} bytes)"
        )
    for part in partitions[:-1]:
        if part.end > flash:
            fail(f"{part.name}: ends at 0x{part.end:x}, past flash 0x{flash:x}")

    # The image must fit the slot with room to grow. `bin_size` is recorded,
    # not asserted; the 75 % ceiling is the assertion.
    slot = names.get("ota_0")
    slot_size = slot.size if slot is not None else 0
    if slot_size and app_bytes > slot_size:
        fail(
            f"app image {app_bytes} bytes does not fit the {slot_size} byte slot"
        )
    elif slot_size and app_bytes / slot_size > FILL_LIMIT:
        fail(
            f"app image fills {app_bytes / slot_size * 100:.1f} % of the slot "
            f"({app_bytes} of {slot_size} bytes), over the 75 % limit"
        )

    return errors, slot_size


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Assert the partition table is legal and the app image fits."
    )
    parser.add_argument(
        "--assert",
        dest="gate",
        action="store_true",
        help="exit 1 when a check fails (the make layout-check gate)",
    )
    parser.add_argument("--csv", type=pathlib.Path, default=DEFAULT_CSV,
                        help=f"partition table CSV (default: {DEFAULT_CSV})")
    parser.add_argument("--bin", type=pathlib.Path, default=DEFAULT_BIN,
                        help=f"app image from make build (default: {DEFAULT_BIN})")
    parser.add_argument("--flash", type=lambda value: int(value, 0),
                        default=DEFAULT_FLASH,
                        help=f"flash size in bytes (default: 0x{DEFAULT_FLASH:x})")
    args = parser.parse_args(argv)

    try:
        partitions = parse_csv(args.csv)
    except LayoutError as exc:
        print(f"check_layout: {exc}", file=sys.stderr)
        return 2

    if args.bin.exists():
        app_bytes = args.bin.stat().st_size
    else:
        app_bytes = 0
        missing_bin = f"app image {args.bin} not found: run make build first"
    errors, slot_size = check(partitions, args.flash, app_bytes)
    if not args.bin.exists():
        errors.insert(0, missing_bin)

    result = {
        "slot_kb": slot_size // 1024,
        "app_bytes": app_bytes,
        "fill_pct": round(app_bytes / slot_size * 100, 1) if slot_size else 0.0,
        "end": f"0x{partitions[-1].end:x}",
        "flash": f"0x{args.flash:x}",
        "verdict": "fail" if errors else "pass",
    }
    if errors:
        result["errors"] = errors
    print(json.dumps(result, separators=(",", ":")))

    return 1 if errors and args.gate else 0


if __name__ == "__main__":
    sys.exit(main())

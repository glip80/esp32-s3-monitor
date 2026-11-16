#!/usr/bin/env python3
"""check_layout -- assert the partition table is legal and the image fits.

The table in `partitions.csv` is the single source of truth for every offset on
this board. A wrong number there is not a build error: ESP-IDF writes the table,
the bootloader trusts it, and the failure shows up later as an OTA that
overwrites the other slot or a partition that runs past the end of the flash.
This checker makes that class of mistake a host-side gate, with no ESP-IDF
build and no board:

  python3 tools/check_layout.py            report; exits 1 on any error
  python3 tools/check_layout.py --assert   the same gate, kept for make/plan
  python3 tools/check_layout.py --self-test  run the committed fixtures

A failing verdict exits 1 with or without `--assert`, so a CI or script step
cannot pass silently on `"verdict":"fail"`. `--assert` is retained because it is
the interface `make layout-check` and the plan name.

The input is the CSV and `build/esp32_s3_monitor.bin` from a completed
`make build`. One JSON line goes to stdout, so a later task can consume it:

  {"slot_kb":7680,"app_bytes":1745584,"fill_pct":22.2,
   "end":"0x2000000","flash":"0x2000000","verdict":"pass"}

`warnings` (for example a stale image) do not fail the gate; `errors` do.

Checks (all are assertions):

  * the flash size is 4 KiB aligned and one of the known module sizes
    (4/8/16/32/64 MB), and is at least the highest partition end;
  * the first partition starts at 0x9000, the first offset after the 0x1000
    partition table at 0x8000 (FIRST_OFFSET assumes that table offset and size);
  * every offset and size is 4 KiB aligned, and every app partition is also
    64 KiB aligned (the bootloader maps apps on a 64 KiB boundary);
  * partitions are contiguous -- no overlap, no stray gap where the next
    should start. The pad in front of an app partition (here 0x12000 -> 0x20000,
    56 KiB / 0xE000) is the only legal gap;
  * exactly two app partitions, `ota_0` and `ota_1`, with equal sizes, and
    `ota_1.offset == ota_0.offset + ota_0.size`;
  * `otadata` exists, is data/ota, and is exactly 0x2000 (8 KiB);
  * `storage` exists and is data/spiffs; it must end inside the module (the
    32 MB end rule below already forces the tail to be covered);
  * the last partition ends exactly at the flash size;
  * the app image fills no more than 75 % of a slot.

Offsets may be left blank, as ESP-IDF allows: the first is placed at 0x9000
(after the partition table) and each later one starts where the previous ends
(an app partition is aligned up to 64 KiB).
"""

import argparse
import contextlib
import io
import json
import os
import pathlib
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parent.parent
DEFAULT_CSV = REPO / "partitions.csv"
DEFAULT_BIN = REPO / "build" / "esp32_s3_monitor.bin"
DEFAULT_FLASH = 0x2000000  # the 32 MB octal part fitted to this module
FIXTURES = REPO / "tools" / "layout_fixtures"
NOMINAL_APP_BYTES = 1_745_584  # the 1.6.0 image, for fixture checks

ALIGN = 0x1000
APP_ALIGN = 0x10000  # esp_partition app entries map on a 64 KiB boundary
# FIRST_OFFSET assumes the partition table is written at 0x8000 with 0x1000
# reserved for it (CONFIG_PARTITION_TABLE_OFFSET=0x8000, table size 0xC00
# rounded to one sector). Change both if the table offset ever moves.
FIRST_OFFSET = 0x9000
OTADATA_SIZE = 0x2000
KNOWN_FLASH = (0x400000, 0x800000, 0x1000000, 0x2000000, 0x4000000)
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
            offset = FIRST_OFFSET
        partitions.append(Partition(name, ptype, subtype, offset, size, flags))

    if not partitions:
        raise LayoutError(f"{path}: no partitions found")
    return partitions


def check(partitions, flash, app_bytes):
    errors = []

    def fail(message):
        errors.append(message)

    # The flash argument is a real module, not an arbitrary number: an
    # aligned known size that can hold every partition. This is what stops
    # `--flash 0x820000` from waving a short table through.
    if flash % ALIGN:
        fail(f"flash size 0x{flash:x} is not 4 KiB aligned")
    if flash not in KNOWN_FLASH:
        fail(f"flash size 0x{flash:x} is not a known module size (4/8/16/32/64 MB)")
    highest = max(partitions, key=lambda part: part.end)
    if flash < highest.end:
        fail(
            f"flash size 0x{flash:x} is smaller than {highest.name}, "
            f"which ends at 0x{highest.end:x}"
        )

    # Names must be unique; the bootloader and `esp_partition_find_first` both
    # address a partition by name.
    names = {}
    for part in partitions:
        if part.name in names:
            fail(f"{part.name}: duplicate partition name")
        names[part.name] = part

    # The first partition starts one sector after the table. A whole-table
    # shift (+0x1000) otherwise keeps every relative check intact and would
    # silently move the app slots.
    first = partitions[0]
    if first.offset != FIRST_OFFSET:
        fail(
            f"{first.name}: first partition offset 0x{first.offset:x}, "
            f"expected 0x{FIRST_OFFSET:x} (the 0x1000 partition table sits at 0x8000)"
        )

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
                gap = part.offset - previous.end
                fail(
                    f"{part.name}: partition offset 0x{part.offset:x} after "
                    f"{previous.name} (ends 0x{previous.end:x}) leaves a {gap} byte "
                    f"gap; expected start 0x{expected:x}"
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

    # otadata decides which slot boots; the fixed 8 KiB keeps the two-entry
    # sector shape the bootloader expects.
    otadata = names.get("otadata")
    if otadata is None:
        fail("no otadata partition (need data/ota named 'otadata')")
    else:
        if otadata.type != "data" or otadata.subtype != "ota":
            fail(
                f"otadata: type/subtype {otadata.type}/{otadata.subtype}, "
                f"expected data/ota"
            )
        if otadata.size != OTADATA_SIZE:
            fail(
                f"otadata: size 0x{otadata.size:x}, expected "
                f"0x{OTADATA_SIZE:x} (8 KiB)"
            )

    # storage is reserved but part of the table contract: deleting it (and
    # growing a slot into the tail) or retyping it would break the layout the
    # docs and the next task depend on.
    storage = names.get("storage")
    if storage is None:
        fail("no storage partition (need data/spiffs named 'storage')")
    else:
        if storage.type != "data":
            fail(f"storage: type '{storage.type}', expected 'data'")
        if storage.subtype != "spiffs":
            fail(f"storage: subtype '{storage.subtype}', expected 'spiffs'")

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

    # The image must fit the slot with room to grow. `app_bytes` is recorded,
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


def evaluate(csv_path, bin_path, flash):
    """Build the JSON result for one table and image."""
    partitions = parse_csv(csv_path)
    warnings = []
    errors = []

    if bin_path.exists():
        stat = bin_path.stat()
        app_bytes = stat.st_size
        if stat.st_mtime < csv_path.stat().st_mtime:
            warnings.append(
                f"app image {bin_path} is older than {csv_path.name}; "
                f"run make build to refresh app_bytes and fill_pct"
            )
    else:
        app_bytes = 0
        errors.append(f"app image {bin_path} not found: run make build first")

    table_errors, slot_size = check(partitions, flash, app_bytes)
    errors.extend(table_errors)

    result = {
        "slot_kb": slot_size // 1024,
        "app_bytes": app_bytes,
        "fill_pct": round(app_bytes / slot_size * 100, 1) if slot_size else 0.0,
        "end": f"0x{partitions[-1].end:x}",
        "flash": f"0x{flash:x}",
        "verdict": "fail" if errors else "pass",
    }
    if warnings:
        result["warnings"] = warnings
    if errors:
        result["errors"] = errors
    return result


# Each fixture must fail, and every expected fragment must appear in the
# concatenated errors. The files live in tools/layout_fixtures/.
FIXTURE_CASES = (
    ("bad-overlap.csv", ("overlaps ota_0",)),
    ("bad-gap.csv", ("expected start 0xf20000",)),
    ("bad-align.csv", ("not 4 KiB aligned",)),
    ("bad-unequal.csv", ("OTA slots differ",)),
    ("bad-no-otadata.csv", ("no otadata partition",)),
    ("bad-storage-absent.csv", ("no storage partition",)),
    ("bad-storage-renamed.csv", ("no storage partition",)),
    ("bad-storage-retyped.csv", ("expected 'spiffs'",)),
    ("bad-storage-past-end.csv", ("past the end",)),
    ("bad-leading-offset.csv", ("expected 0x9000",)),
    ("bad-malformed.csv", ("expected at least 5 fields",)),
)


def run_self_test():
    passed = 0
    failed = 0

    def case(label, ok, detail=""):
        nonlocal passed, failed
        if ok:
            passed += 1
            print(f"ok   {label}")
        else:
            failed += 1
            print(f"FAIL {label}" + (f": {detail}" if detail else ""))

    # The committed table is the pass case.
    try:
        partitions = parse_csv(DEFAULT_CSV)
        errors, _ = check(partitions, DEFAULT_FLASH, NOMINAL_APP_BYTES)
        case("partitions.csv passes", not errors, "; ".join(errors))
    except LayoutError as exc:
        case("partitions.csv passes", False, str(exc))

    # One fixture per negative rule.
    for fixture, expected in FIXTURE_CASES:
        path = FIXTURES / fixture
        try:
            partitions = parse_csv(path)
            errors, _ = check(partitions, DEFAULT_FLASH, NOMINAL_APP_BYTES)
            detail = "; ".join(errors)
        except LayoutError as exc:
            errors = [str(exc)]
            detail = str(exc)
        ok = bool(errors) and all(fragment in detail for fragment in expected)
        case(fixture, ok, detail or "expected a failure, got a pass")

    # A 1.6 MB image in the fixture's 2 MiB slot is 76.3 % full: the >75 %
    # rule, not the does-not-fit rule.
    with tempfile.TemporaryDirectory() as tmp:
        big = pathlib.Path(tmp) / "app.bin"
        with open(big, "wb") as handle:
            handle.truncate(1_600_000)
        try:
            partitions = parse_csv(FIXTURES / "bad-fill.csv")
            errors, _ = check(partitions, DEFAULT_FLASH, big.stat().st_size)
            detail = "; ".join(errors)
        except LayoutError as exc:
            errors = [str(exc)]
            detail = str(exc)
        case(
            "bad-fill.csv (1.6 MB image)",
            any("over the 75 % limit" in error for error in errors),
            detail or "expected the 75 % rule to fire",
        )

    # Flash validation: misaligned, unknown, and smaller than the table.
    try:
        partitions = parse_csv(DEFAULT_CSV)
        for flash, fragment in (
            (0x2001, "not 4 KiB aligned"),
            (0x820000, "not a known module size"),
            (0x1000000, "smaller than"),
        ):
            errors, _ = check(partitions, flash, NOMINAL_APP_BYTES)
            case(
                f"flash 0x{flash:x} rejected",
                any(fragment in error for error in errors),
                "; ".join(errors) or "expected a flash error",
            )
    except LayoutError as exc:
        case("flash validation", False, str(exc))

    # A stale image is a warning, not an error.
    with tempfile.TemporaryDirectory() as tmp:
        image = pathlib.Path(tmp) / "app.bin"
        with open(image, "wb") as handle:
            handle.truncate(NOMINAL_APP_BYTES)
        old = DEFAULT_CSV.stat().st_mtime - 3600
        os.utime(image, (old, old))
        try:
            result = evaluate(DEFAULT_CSV, image, DEFAULT_FLASH)
            ok = bool(result.get("warnings")) and "errors" not in result
            case("stale image warns", ok, json.dumps(result))
        except LayoutError as exc:
            case("stale image warns", False, str(exc))

    # Report mode (no --assert) must exit 1 on a bad table.
    with tempfile.TemporaryDirectory() as tmp:
        image = pathlib.Path(tmp) / "app.bin"
        with open(image, "wb") as handle:
            handle.truncate(NOMINAL_APP_BYTES)
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = main([
                "--csv", str(FIXTURES / "bad-overlap.csv"),
                "--bin", str(image),
            ])
        payload = output.getvalue().strip()
        case(
            "report mode exits 1",
            code == 1 and '"verdict":"fail"' in payload,
            f"exit={code} {payload}",
        )

    total = passed + failed
    print(f"self-test: {passed}/{total} checks passed")
    return 0 if failed == 0 else 1


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Assert the partition table is legal and the app image fits."
    )
    parser.add_argument(
        "--assert",
        dest="gate",
        action="store_true",
        help="the make layout-check flag; a failing verdict exits 1 either way",
    )
    parser.add_argument(
        "--self-test",
        action="store_true",
        help="run the committed negative fixtures and exit (no build, no board)",
    )
    parser.add_argument("--csv", type=pathlib.Path, default=DEFAULT_CSV,
                        help=f"partition table CSV (default: {DEFAULT_CSV})")
    parser.add_argument("--bin", type=pathlib.Path, default=DEFAULT_BIN,
                        help=f"app image from make build (default: {DEFAULT_BIN})")
    parser.add_argument("--flash", type=lambda value: int(value, 0),
                        default=DEFAULT_FLASH,
                        help="flash size: a 4/8/16/32/64 MB module "
                             f"(default: 0x{DEFAULT_FLASH:x})")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()

    try:
        result = evaluate(args.csv, args.bin, args.flash)
    except LayoutError as exc:
        print(f"check_layout: {exc}", file=sys.stderr)
        return 2

    print(json.dumps(result, separators=(",", ":")))
    return 1 if "errors" in result else 0


if __name__ == "__main__":
    sys.exit(main())

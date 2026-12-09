#!/usr/bin/env python3
"""Compare warm-cache ZIP reading, raw file I/O, and CRC-32."""

import argparse
import os
from pathlib import Path
import random
import shlex
import statistics
import subprocess
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[1]
MIB = 1024 * 1024
ENTRY_SIZE = 8 * MIB
STORE_SIZE = 128 * MIB
TINY_COUNT = 10_000
TINY_SIZE = 88


def fixtures(directory):
    rng = random.Random(4242)
    with zipfile.ZipFile(directory / "literal.zip", "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        archive.writestr("payload", bytes(rng.randrange(16) + 32 for _ in range(ENTRY_SIZE)))
    with zipfile.ZipFile(directory / "match.zip", "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        archive.writestr("payload", rng.randbytes(1024) * (ENTRY_SIZE // 1024))

    block = rng.randbytes(MIB)
    with zipfile.ZipFile(directory / "store.zip", "w") as archive:
        with archive.open("payload", "w") as entry, (directory / "store.raw").open("wb") as raw:
            for _ in range(STORE_SIZE // len(block)):
                entry.write(block)
                raw.write(block)

    with zipfile.ZipFile(directory / "tiny.zip", "w", zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for i in range(TINY_COUNT):
            payload = (f"row {i:05} value=small\n" * 4).encode()
            archive.writestr(f"logs/{i // 100:04}/item-{i:05}.txt", payload)


def compile_harness(binary, source):
    cc = shlex.split(os.environ.get("CC", "cc"))
    flags = shlex.split(os.environ.get("CFLAGS", "-O2 -Wall -Wextra -std=c99"))
    command = [*cc, *flags, "-o", str(binary), str(ROOT / "test" / "bench_read.c")]
    if source is None:
        pkg_flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "libzip"], text=True)
        command.extend(["-DBENCHMARK_LIBZIP", *shlex.split(pkg_flags)])
    else:
        command.extend(["-I", str(source / "src/include"), "-I", str(source / "src/lib"),
                        str(source / "src/lib/otezip.c")])
    subprocess.run(command, check=True)


def measure(binary, mode, path, runs, expected):
    output = subprocess.check_output([binary, mode, path, str(runs)], text=True)
    samples = []
    for row in output.splitlines():
        count, seconds = row.split()
        if int(count) != expected:
            raise RuntimeError(f"{path.name} returned {count} bytes, expected {expected}")
        samples.append(float(seconds))
    if len(samples) != runs:
        raise RuntimeError(f"{path.name} returned {len(samples)} samples, expected {runs}")
    return statistics.median(samples)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, help="another OTEZIP source checkout to build and compare")
    parser.add_argument("--libzip", action="store_true", help="compare against libzip from pkg-config")
    parser.add_argument("--runs", type=int, default=5, help="timed runs after one warm-up per workload")
    args = parser.parse_args()
    if not 1 <= args.runs <= 1000:
        parser.error("--runs must be between 1 and 1000")

    with tempfile.TemporaryDirectory(prefix="otezip-bench-") as tmp:
        directory = Path(tmp)
        builds = {"OTEZIP": ROOT}
        if args.baseline:
            builds["baseline"] = args.baseline.resolve()
        if args.libzip:
            builds["libzip"] = None
        binaries = {}
        for name, source in builds.items():
            binary = directory / name.lower()
            compile_harness(binary, source)
            binaries[name] = binary
        fixtures(directory)

        print(f"Median of {args.runs} warm-cache runs, 64 KiB reads")
        for label, filename, size in [
            ("Literal-heavy DEFLATE", "literal.zip", ENTRY_SIZE),
            ("Match-heavy DEFLATE", "match.zip", ENTRY_SIZE),
            ("STORE", "store.zip", STORE_SIZE),
            ("10,000 tiny entries", "tiny.zip", TINY_COUNT * TINY_SIZE),
        ]:
            for name, binary in binaries.items():
                sec = measure(binary, "archive", directory / filename, args.runs, size)
                print(f"{label:23} {name:8} {size / MIB / sec:8.1f} MiB/s  {sec * 1000:8.2f} ms")

        for mode, label in [("io", "Raw positional I/O"), ("crc", "CRC-32 (resident data)")]:
            for name, binary in binaries.items():
                if builds[name] is not None:
                    sec = measure(binary, mode, directory / "store.raw", args.runs, STORE_SIZE)
                    print(f"{label:23} {name:8} {STORE_SIZE / MIB / sec:8.1f} MiB/s  {sec * 1000:8.2f} ms")


if __name__ == "__main__":
    main()

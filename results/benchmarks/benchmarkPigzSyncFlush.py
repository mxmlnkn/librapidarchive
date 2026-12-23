#!/usr/bin/env python3
"""Test whether pigz's block structure or sync-flush markers affect rapidgzip decoding."""

import argparse
import csv
import json
import os
import re
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path


VARIANTS = [
    ("gzip -6", ["gzip", "-6", "-c"]),
    ("pigz -6 -p 1", ["pigz", "-6", "-p", "1", "-c"]),
    ("pigz -6", ["pigz", "-6", "-c"]),
    ("pigz -6 -b 32", ["pigz", "-6", "-b", "32", "-c"]),
    ("pigz -6 -b 512", ["pigz", "-6", "-b", "512", "-c"]),
    ("pigz -6 -b 1024", ["pigz", "-6", "-b", "1024", "-c"]),
]


def analyzeBlockStats(rapidgzip, path):
    try:
        result = subprocess.run(
            [str(rapidgzip), "--analyze", "--analyze-features", "block-stats", str(path)],
            capture_output=True,
            text=True,
            timeout=120,
        )
    except Exception as error:
        return {}, str(error)
    output = result.stdout + result.stderr
    marker = "== Deflate Block Compression Types =="
    if marker not in output:
        return {}, output[-1000:]
    section = output.split(marker, 1)[1]
    stats = {}
    for name, count in re.findall(r"^\s*([^:\n]+?)\s*:\s*(\d+)\s*$", section, flags=re.MULTILINE):
        stats[name.strip()] = int(count)
    return stats, ""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True, help="Uncompressed input file")
    parser.add_argument("--rapidgzip", type=Path, default=Path("build/src/tools/rapidgzip"))
    parser.add_argument("--output-dir", type=Path, default=Path("tmp/pigz-sync-flush"))
    parser.add_argument("--threads", type=int, default=min(16, len(os.sched_getaffinity(0))))
    parser.add_argument("--repetitions", type=int, default=5)
    parser.add_argument("--rebuild", action="store_true", help="Recreate compressed files")
    args = parser.parse_args()

    if not args.input.is_file():
        sys.exit(f"Input file does not exist: {args.input}")
    if not args.rapidgzip.is_file():
        sys.exit(f"rapidgzip binary does not exist: {args.rapidgzip}")

    inputSize = args.input.stat().st_size
    args.output_dir.mkdir(parents=True, exist_ok=True)
    compressedFiles = {}
    for name, command in VARIANTS:
        path = args.output_dir / (re.sub(r"[^A-Za-z0-9]+", "-", name).strip("-") + ".gz")
        if args.rebuild or not path.is_file():
            with path.open("wb") as outputFile:
                subprocess.run(
                    [*command, str(args.input)],
                    stdout=outputFile,
                    stderr=subprocess.DEVNULL,
                    check=True,
                )
        compressedFiles[name] = path

    blockStats = {}
    for name, path in compressedFiles.items():
        stats, error = analyzeBlockStats(args.rapidgzip, path)
        if error:
            print(f"Block analysis failed for {name}: {error}")
        blockStats[name] = stats

    allowedCpus = sorted(os.sched_getaffinity(0))[: max(1, args.threads)]

    def pin():
        os.sched_setaffinity(0, allowedCpus)

    timings = {name: [] for name in compressedFiles}

    def measure(name):
        command = [str(args.rapidgzip), "-P", str(args.threads), "-d", "-o", "/dev/null", str(compressedFiles[name])]
        start = time.perf_counter()
        subprocess.run(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, preexec_fn=pin, check=True)
        return time.perf_counter() - start

    for name in compressedFiles:
        measure(name)

    names = list(compressedFiles.keys())
    for repetition in range(args.repetitions):
        order = names if repetition % 2 == 0 else list(reversed(names))
        for name in order:
            timings[name].append(measure(name))

    rows = []
    for name in names:
        path = compressedFiles[name]
        seconds = timings[name]
        median = statistics.median(seconds)
        bandwidth = inputSize / median / 1e9
        rows.append(
            {
                "variant": name,
                "compressed_bytes": path.stat().st_size,
                "ratio": round(inputSize / path.stat().st_size, 4),
                "median_s": round(median, 5),
                "min_s": round(min(seconds), 5),
                "max_s": round(max(seconds), 5),
                "bandwidth_GBps": round(bandwidth, 3),
                "block_stats": blockStats[name],
            }
        )

    print(
        f"\nInput: {args.input} ({inputSize / 1e6:.1f} MB), "
        f"rapidgzip -P {args.threads}, {args.repetitions} repetitions\n"
    )
    header = f"{'variant':<18} {'ratio':>7} {'time/s':>9} {'GB/s':>8} {'blocks':>8}  stats"
    print(header)
    print("-" * len(header))
    for row in rows:
        stats = row["block_stats"]
        blockCount = sum(value for key, value in stats.items() if "Uncompressed" not in key and "Empty" not in key)
        print(
            f"{row['variant']:<18} {row['ratio']:>7.4f} {row['median_s']:>9.5f} "
            f"{row['bandwidth_GBps']:>8.3f} {blockCount:>8}  {stats}"
        )

    with (args.output_dir / "results.json").open("w", encoding="utf-8") as outputFile:
        json.dump(rows, outputFile, indent=2)
    with (args.output_dir / "results.csv").open("w", encoding="utf-8", newline="") as outputFile:
        writer = csv.DictWriter(outputFile, fieldnames=["variant", "compressed_bytes", "ratio", "median_s", "min_s", "max_s", "bandwidth_GBps"])
        writer.writeheader()
        for row in rows:
            writer.writerow({key: row[key] for key in writer.fieldnames})


if __name__ == "__main__":
    main()

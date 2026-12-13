#!/usr/bin/env python3
"""Static chunk-spacing sweep.

For every dataset and parallelization this runs rapidgzip with a fixed ``--chunk-size`` and the
adaptive schedule disabled (``--max-decompressed-chunk-size`` set very large). It records
throughput and peak RSS, so the optimal encoded spacing can be found as a function of compression
ratio and ``-P``.

The resulting CSV is the input for ``fit_chunk_spacing.py``.

Example
-------
    python3 results/benchmarks/chunk-spacing/benchmark_chunk_spacing.py \
        --dataset Silesia=test-files/chunk-spacing/silesia.tar.gz \
        --spacings 256,512,1024,2048,4096,8192,16384 \
        --parallelizations 2,4,8,12 --reps 2 \
        --output-csv results/benchmarks/chunk-spacing/data/sweep.csv
"""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import os
import platform
import re
import resource
import shutil
import subprocess
import sys
import time
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
STAT_PATTERN = re.compile(r"^\s*(.*?)\s*:\s*(.*)$")
NUMBER_PATTERN = re.compile(r"[-+]?\d[\d']*(?:\.\d+)?")


def default_binary() -> Path:
    """Find a built rapidgzip without assuming a build directory name."""
    root = SCRIPT_DIR.parent.parent.parent
    candidates = [
        root / "build/src/tools/rapidgzip",
        Path.cwd() / "src/tools/rapidgzip",
        Path.cwd() / "rapidgzip",
    ]
    for candidate in candidates:
        if candidate.exists():
            return candidate
    found = shutil.which("rapidgzip")
    return Path(found) if found else candidates[0]


def discover_datasets() -> dict[str, Path]:
    """Fallback discovery of small test corpora when no --dataset is given."""
    datasets: dict[str, Path] = {}
    root = SCRIPT_DIR.parent.parent.parent
    for candidate_root in (root / "test-files", Path.cwd() / "test-files", root.parent / "test-files"):
        if not candidate_root.is_dir():
            continue
        for path in sorted(candidate_root.rglob("*.gz")):
            name = path.name[:-3] if path.name.endswith(".gz") else path.stem
            datasets.setdefault(name, path)
    return datasets


def number(stats: dict[str, str], key: str, default: float = 0.0) -> float:
    match = NUMBER_PATTERN.search(stats.get(key, ""))
    if not match:
        return default
    try:
        return float(match.group(0).replace("'", ""))
    except ValueError:
        return default


def parse_stats(stderr: str) -> dict[str, str]:
    stats: dict[str, str] = {}
    for line in stderr.splitlines():
        match = STAT_PATTERN.match(line)
        if match:
            stats[match.group(1).strip()] = match.group(2).strip()
    return stats


def system_info(binary: Path, label: str, taskset: str | None) -> dict:
    info: dict = {
        "label": label,
        "hostname": platform.node(),
        "date": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "platform": platform.platform(),
        "python": platform.python_version(),
        "nproc": os.cpu_count(),
        "taskset": taskset,
        "binary": str(binary),
    }
    try:
        info["binary_sha256"] = hashlib.sha256(binary.read_bytes()).hexdigest()
    except OSError:
        info["binary_sha256"] = None
    try:
        version = subprocess.run([str(binary), "--version"], capture_output=True, text=True, timeout=20)
        info["binary_version"] = version.stdout.strip() or version.stderr.strip()
    except Exception as exc:  # noqa: BLE001
        info["binary_version"] = f"error: {exc}"
    return info


FIELDS = [
    "label",
    "host",
    "dataset",
    "path",
    "ratio",
    "parallelization",
    "spacing_kib",
    "effective_spacing_kib",
    "effective_chunks",
    "decoded_chunks",
    "early_stops",
    "rep",
    "wall_s",
    "throughput_gbs",
    "peak_rss_mib",
    "total_bytes",
    "compressed_bytes",
    "marker_pct",
    "rc",
    "timestamp",
]


def effective_spacing_kib(compressed_bytes: int, parallelization: int, requested_kib: int) -> float:
    """Mirror ParallelGzipReader's small-file chunk-size reduction exactly.

    See src/rapidgzip/ParallelGzipReader.hpp: when ``P * chunkSize > compressedSize`` the reader
    lowers the chunk size to ``max(512 KiB, ceil(compressedSize / P / 512 KiB) * 512 KiB)``. The
    requested spacing is therefore not what was measured for small files or high P. The effective
    value is what the plots and analysis must use.
    """
    chunk = max(8, requested_kib) * 1024
    if compressed_bytes and parallelization > 0 and chunk * parallelization > compressed_bytes:
        per_p = -(-compressed_bytes // parallelization)  # ceilDiv(compressed, P)
        chunk = max(512 * 1024, -(-per_p // (512 * 1024)) * (512 * 1024))
    return chunk / 1024.0


def run_one(
    binary: Path, path: Path, args: argparse.Namespace, parallelization: int, spacing_kib: int
) -> tuple[float, float, float, dict[str, str], int]:
    cmd = [
        str(binary),
        "-d",
        "-o",
        "/dev/null",
        "-P",
        str(parallelization),
        "--chunk-size",
        str(spacing_kib),
        "--max-decompressed-chunk-size",
        args.max_decompressed_chunk_size,
        "-v",
    ]
    cmd += args.extra_args
    cmd.append(str(path))
    if args.taskset:
        cmd = ["taskset", "-c", args.taskset] + cmd
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.monotonic()
    proc = subprocess.run(cmd, env=os.environ, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    wall = time.monotonic() - start
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    return (
        wall,
        after.ru_utime - before.ru_utime,
        after.ru_stime - before.ru_stime,
        parse_stats(proc.stderr),
        proc.returncode,
    )


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--binary", type=Path, default=default_binary())
    ap.add_argument(
        "--dataset",
        action="append",
        default=None,
        help="name=path (repeatable); defaults to datasets discovered under test-files/",
    )
    ap.add_argument(
        "--dataset-dir", type=Path, default=None, help="add every file in this directory matching --dataset-glob"
    )
    ap.add_argument("--dataset-glob", default="*.gz", help="glob used with --dataset-dir (default: *.gz)")
    ap.add_argument("--dataset-prefix", default="", help="prefix for dataset names discovered via --dataset-dir")
    ap.add_argument("--max-datasets", type=int, default=0, help="keep the N smallest discovered datasets")
    ap.add_argument(
        "--spacings", default="256,512,1024,2048,4096,8192,16384,32768", help="encoded chunk spacing in KiB"
    )
    ap.add_argument("--parallelizations", default="2,4,8,12")
    ap.add_argument("--reps", type=int, default=2)
    ap.add_argument("--warmup", type=int, default=1)
    ap.add_argument(
        "--max-decompressed-chunk-size",
        default="18446744073709551615",
        help="uint64 max disables the adaptive schedule so the spacing stays fixed",
    )
    ap.add_argument("--output-csv", type=Path, default=SCRIPT_DIR / "data" / "sweep.csv")
    ap.add_argument("--label", default=platform.node())
    ap.add_argument("--taskset", default=None)
    ap.add_argument(
        "--min-chunks-per-p",
        type=float,
        default=2.0,
        help="warn when compressed/effective_spacing is below this multiple of P",
    )
    ap.add_argument(
        "--skip-low-chunks",
        action="store_true",
        help="skip cells with fewer than --min-chunks-per-p * P effective chunks",
    )
    ap.add_argument("--budget-seconds", type=float, default=0.0)
    ap.add_argument("--extra-args", nargs=argparse.REMAINDER, default=[])
    args = ap.parse_args()

    if not args.binary.exists():
        raise SystemExit(f"binary not found: {args.binary}")
    if args.dataset:
        datasets = {}
        for item in args.dataset:
            if "=" not in item:
                raise SystemExit(f"--dataset must be name=path, got {item!r}")
            name, path = item.split("=", 1)
            datasets[name] = Path(path)
        datasets = {name: path for name, path in datasets.items() if path.exists()}
    elif args.dataset_dir:
        datasets = {}
    else:
        datasets = discover_datasets()
    if args.dataset_dir:
        if not args.dataset_dir.is_dir():
            raise SystemExit(f"--dataset-dir not found: {args.dataset_dir}")
        for path in sorted(args.dataset_dir.glob(args.dataset_glob)):
            if path.is_file():
                name = path.name[:-3] if path.name.endswith(".gz") else path.stem
                datasets[args.dataset_prefix + name] = path
    if args.max_datasets > 0 and len(datasets) > args.max_datasets:
        datasets = dict(sorted(datasets.items(), key=lambda item: item[1].stat().st_size)[: args.max_datasets])
    if not datasets:
        print("no datasets found; pass --dataset name=path", file=sys.stderr)
        return 0
    spacings = [int(x) for x in args.spacings.split(",") if x.strip()]
    parallelizations = [int(x) for x in args.parallelizations.split(",") if x.strip()]

    args.output_csv.parent.mkdir(parents=True, exist_ok=True)
    info_path = args.output_csv.with_suffix(".system-info.json")
    info_path.write_text(json.dumps(system_info(args.binary, args.label, args.taskset), indent=2) + "\n")

    done: set[tuple] = set()
    exists = args.output_csv.exists()
    if exists:
        with args.output_csv.open() as f:
            for row in csv.DictReader(f):
                done.add((row["dataset"], row["parallelization"], row["spacing_kib"], row["rep"]))
    out = args.output_csv.open("a", newline="")
    writer = csv.DictWriter(out, fieldnames=FIELDS, lineterminator="\n")
    if not exists:
        writer.writeheader()
        out.flush()

    print("datasets: " + ", ".join(f"{n}={p}" for n, p in datasets.items()), flush=True)
    print(f"spacings: {spacings}, P: {parallelizations}, reps: {args.reps}", flush=True)
    started = time.monotonic()
    runs = 0
    stopped = False
    for dataset, path in datasets.items():
        compressed = path.stat().st_size
        for p in parallelizations:
            group_started = time.monotonic()
            for _ in range(max(0, args.warmup)):
                run_one(args.binary, path, args, p, spacings[0])
            for spacing in spacings:
                for rep in range(args.reps):
                    key = (dataset, str(p), str(spacing), str(rep))
                    if key in done:
                        continue
                    wall, cpu_user, cpu_sys, stats, rc = run_one(args.binary, path, args, p, spacing)
                    runs += 1
                    effective = effective_spacing_kib(compressed, p, spacing)
                    chunks = compressed / (effective * 1024) if effective else 0
                    if abs(effective - spacing) > 1e-9:
                        print(
                            f"note: {dataset} P={p} requested {spacing} KiB -> "
                            f"effective {effective:g} KiB (compressed {compressed/2**20:.1f} MiB)",
                            flush=True,
                        )
                    if chunks < args.min_chunks_per_p * p:
                        message = (
                            f"{dataset} P={p} spacing={spacing} KiB gives only "
                            f"{chunks:.1f} effective chunks, below "
                            f"{args.min_chunks_per_p:g}*P={args.min_chunks_per_p * p:g}"
                        )
                        if args.skip_low_chunks:
                            print(f"skip: {message}", flush=True)
                            continue
                        print(f"WARNING: {message}; the sweep is confounded by too few chunks", flush=True)
                    total = number(stats, "Total decompressed bytes")
                    marker_bytes = number(stats, "Replaced marker symbol buffers")
                    row = {
                        "label": args.label,
                        "host": platform.node(),
                        "dataset": dataset,
                        "path": str(path),
                        "ratio": f"{(total / compressed) if compressed else 0.0:.6f}",
                        "parallelization": str(p),
                        "spacing_kib": str(spacing),
                        "effective_spacing_kib": f"{effective:.6f}",
                        "effective_chunks": f"{(compressed / (effective * 1024)) if effective else 0:.2f}",
                        "decoded_chunks": str(int(number(stats, "Decoded chunks"))),
                        "early_stops": str(int(number(stats, "Chunks exceeding max. compression ratio"))),
                        "rep": str(rep),
                        "wall_s": f"{wall:.6f}",
                        "throughput_gbs": f"{(total / wall / 1e9) if wall > 0 else 0.0:.6f}",
                        "peak_rss_mib": f"{number(stats, 'Peak resident size') / 2**20:.3f}",
                        "total_bytes": f"{total:.0f}",
                        "compressed_bytes": str(compressed),
                        "marker_pct": f"{(marker_bytes / total * 100.0) if total > 0 else 0.0:.4f}",
                        "rc": str(rc),
                        "timestamp": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                    }
                    writer.writerow(row)
                    out.flush()
                    done.add(key)
                    if rc != 0:
                        print(f"WARNING: {dataset} P={p} spacing={spacing} rc={rc}", flush=True)
                group_time = time.monotonic() - group_started
                elapsed = time.monotonic() - started
                print(f"{dataset} P={p}: {group_time:.1f}s, elapsed={elapsed/60:.1f}min", flush=True)
                if args.budget_seconds > 0 and elapsed + group_time * 1.1 > args.budget_seconds:
                    stopped = True
                    print(f"budget reached: elapsed={elapsed/3600:.2f}h", flush=True)
                    break
            if stopped:
                break
        if stopped:
            break
    out.close()
    summary = {
        "output_csv": str(args.output_csv),
        "datasets": {k: str(v) for k, v in datasets.items()},
        "spacings_kib": spacings,
        "parallelizations": parallelizations,
        "reps": args.reps,
        "runs": runs,
        "elapsed_seconds": time.monotonic() - started,
        "budget_seconds": args.budget_seconds,
        "stopped_for_budget": stopped,
        "system_info": str(info_path),
    }
    args.output_csv.with_suffix(".summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(json.dumps(summary, indent=2), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Plot throughput and peak RSS against the fixed encoded chunk spacing.

Reads the CSV produced by ``benchmark_chunk_spacing.py`` and draws one figure per metric with one
line per ``-P``.

Example
-------
    python3 results/benchmarks/chunk-spacing/fit_chunk_spacing.py \\
        --csv results/benchmarks/chunk-spacing/data/real-off-2026-12-13-*.csv \\
        --out-dir results/benchmarks/chunk-spacing/plots --prefix real-off-2026-12-13
"""

from __future__ import annotations

import argparse
import csv
import math
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

P_MARKERS = ["o", "s", "^", "D", "v", "P", "X", "*"]


def _float(row: dict, key: str, default: float = 0.0) -> float:
    value = row.get(key)
    if value in (None, ""):
        return default
    try:
        return float(value)
    except ValueError:
        return default


def load(paths: list[Path], spacing_column: str = "effective_spacing_kib") -> tuple[dict, dict, dict, dict]:
    tp: dict[tuple, list[float]] = defaultdict(list)
    rss: dict[tuple, list[float]] = defaultdict(list)
    ratios: dict[str, float] = {}
    sizes: dict[str, int] = {}
    for path in paths:
        with path.open(newline="") as f:
            for row in csv.DictReader(f):
                dataset = row.get("dataset", path.stem)
                try:
                    p = int(row["parallelization"])
                    raw = row.get(spacing_column)
                    if raw in (None, ""):
                        raw = row["spacing_kib"]
                    spacing = float(raw)
                except (KeyError, ValueError):
                    continue
                ratio_value = _float(row, "ratio")
                if ratio_value > 0:
                    ratios[dataset] = ratio_value
                compressed = _float(row, "compressed_bytes")
                if compressed > 0:
                    sizes[dataset] = int(compressed)
                tp[(dataset, p, spacing)].append(_float(row, "throughput_gbs"))
                rss_value = _float(row, "peak_rss_mib")
                if rss_value > 0:
                    rss[(dataset, p, spacing)].append(rss_value)
    tp = {k: float(np.median(v)) for k, v in tp.items() if v}
    rss = {k: float(np.median(v)) for k, v in rss.items() if v}
    return tp, rss, ratios, sizes


def plot_curves(tp: dict, rss: dict, ratios: dict, sizes: dict, out_dir: Path, prefix: str, dpi: int):
    datasets = sorted({k[0] for k in tp})
    ps = sorted({k[1] for k in tp})
    if not datasets:
        return

    ncols = 2 if len(datasets) > 3 else max(1, len(datasets))
    nrows = math.ceil(len(datasets) / ncols)
    fig, axes = plt.subplots(nrows, ncols, figsize=(5.0 * ncols, 4.2 * nrows), constrained_layout=True, squeeze=False)
    axes = axes.ravel()
    for ax, dataset in zip(axes, datasets):
        for i, p in enumerate(ps):
            points = sorted((k[2], tp[k]) for k in tp if k[0] == dataset and k[1] == p)
            if not points:
                continue
            x = [pt[0] for pt in points]
            y = [pt[1] for pt in points]
            ax.plot(
                x,
                y,
                marker=P_MARKERS[i % len(P_MARKERS)],
                markersize=7,
                linewidth=2.0,
                markeredgecolor="white",
                markeredgewidth=0.5,
                label=f"P={p}",
            )
            best = max(points, key=lambda pt: pt[1])
            ax.plot(
                best[0],
                best[1],
                marker="*",
                markersize=18,
                color="red",
                markeredgecolor="white",
                markeredgewidth=0.6,
                zorder=6,
            )
            ax.axvline(best[0], color="red", alpha=0.18, linewidth=1.0, zorder=1)
        ax.set_xscale("log", base=2)
        ax.set_xlabel("effective encoded chunk spacing (KiB)")
        ax.set_ylabel("throughput (GB/s)")
        size_text = f", {sizes[dataset] / 2**30:.1f} GiB gz" if dataset in sizes else ""
        ax.set_title(f"{dataset} (ratio {ratios.get(dataset, 0):.1f}{size_text})", fontsize=9)
        ax.grid(True, which="both", alpha=0.25)
        ax.legend(fontsize=7)
    for ax in axes[len(datasets) :]:
        ax.axis("off")
    fig.suptitle("Throughput vs fixed chunk spacing (star = best)")
    out_dir.mkdir(parents=True, exist_ok=True)
    for ext in ("png", "pdf", "svg"):
        fig.savefig(out_dir / f"{prefix}-throughput-vs-spacing-off.{ext}", dpi=dpi)
    plt.close(fig)

    ncols = 2 if len(datasets) > 3 else max(1, len(datasets))
    nrows = math.ceil(len(datasets) / ncols)
    fig, axes = plt.subplots(nrows, ncols, figsize=(5.0 * ncols, 4.2 * nrows), constrained_layout=True, squeeze=False)
    axes = axes.ravel()
    for ax, dataset in zip(axes, datasets):
        for i, p in enumerate(ps):
            points = sorted((k[2], rss[k]) for k in rss if k[0] == dataset and k[1] == p)
            if not points:
                continue
            x = [pt[0] for pt in points]
            y = [pt[1] for pt in points]
            ax.plot(
                x,
                y,
                marker=P_MARKERS[i % len(P_MARKERS)],
                markersize=7,
                linewidth=2.0,
                markeredgecolor="white",
                markeredgewidth=0.5,
                label=f"P={p}",
            )
            tp_points = [(k[2], tp[k]) for k in tp if k[0] == dataset and k[1] == p]
            if tp_points:
                best_spacing = max(tp_points, key=lambda pt: pt[1])[0]
                matching = [(sx, sy) for sx, sy in zip(x, y) if abs(math.log(sx) - math.log(best_spacing)) < 1e-6]
                if matching:
                    ax.plot(
                        matching[0][0],
                        matching[0][1],
                        marker="*",
                        markersize=18,
                        color="red",
                        markeredgecolor="white",
                        markeredgewidth=0.6,
                        zorder=6,
                    )
        ax.set_xscale("log", base=2)
        ax.set_xlabel("effective encoded chunk spacing (KiB)")
        ax.set_ylabel("peak RSS (MiB, log)")
        ax.set_yscale("log")
        size_text = f" ({sizes[dataset] / 2**30:.1f} GiB gz)" if dataset in sizes else ""
        ax.set_title(f"{dataset}{size_text}", fontsize=9)
        ax.grid(True, which="both", alpha=0.25)
        ax.legend(fontsize=7)
    for ax in axes[len(datasets) :]:
        ax.axis("off")
    fig.suptitle("Peak RSS vs fixed chunk spacing")
    for ext in ("png", "pdf", "svg"):
        fig.savefig(out_dir / f"{prefix}-rss-vs-spacing-off.{ext}", dpi=dpi)
    plt.close(fig)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--csv", nargs="+", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, default=Path(__file__).resolve().parent / "plots")
    ap.add_argument("--prefix", default="sweep")
    ap.add_argument("--dpi", type=int, default=200)
    ap.add_argument(
        "--spacing-column",
        default="effective_spacing_kib",
        help="column to use for the x axis (default: effective_spacing_kib)",
    )
    args = ap.parse_args()
    tp, rss, ratios, sizes = load(args.csv, args.spacing_column)
    if not tp:
        raise SystemExit("no rows found")
    print(f"datasets: {sorted(ratios)}; ratios: " + ", ".join(f"{k}={v:.2f}" for k, v in sorted(ratios.items())))
    plot_curves(tp, rss, ratios, sizes, args.out_dir, args.prefix, args.dpi)
    print(f"wrote plots under {args.out_dir} with prefix {args.prefix}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

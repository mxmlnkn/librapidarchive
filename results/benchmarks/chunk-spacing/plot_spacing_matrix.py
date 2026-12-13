#!/usr/bin/env python3
"""Matrix and peak-matrix plots of the synthetic chunk-spacing sweep.

The synthetic corpus is named ``m<match-length>p<marker-prob>.gz`` (for example ``m03p000.gz``
for match length 3 and marker probability 0). For every parallelization ``P`` this draws one
figure per metric (throughput and peak RSS). Each panel is one marker probability, the x axis is
the *effective* encoded spacing (log scale), the y axis is the measured compression ratio and the
color is the metric.

The color maps are sequential and monotonic (viridis: dark to bright) so the values stay readable.
A red star marks the measured throughput peak of each compression-ratio row. Capped cells
(``effective != requested`` because the file was too small) are excluded from the peak search and
reported in the console.

``--peak-matrix`` additionally draws the peak spacing as a matrix over compression ratio (rows)
and marker probability (columns), which is the compact summary of the surface.

Example
-------
    python3 results/benchmarks/chunk-spacing/plot_spacing_matrix.py \
        --csv results/benchmarks/chunk-spacing/data/synth-2026-12-13.csv \
        --out-dir results/benchmarks/chunk-spacing/plots --peak-matrix
"""

from __future__ import annotations

import argparse
import csv
import math
import re
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.colors import LogNorm

NAME_RE = re.compile(r"m(?P<match>\d+)p(?P<prob>\d+)$")
CMAP = "viridis"


def parse_name(dataset: str) -> tuple[int, float] | None:
    match = NAME_RE.search(dataset)
    if not match:
        return None
    return int(match.group("match")), int(match.group("prob")) / 100.0


def _float(value, default: float = 0.0) -> float:
    try:
        return float(value)
    except (TypeError, ValueError):
        return default


def load(paths: list[Path], spacing_column: str, min_chunks_per_p: float):
    # (dataset, P, effective_spacing) -> metric lists
    tp: dict[tuple, list[float]] = defaultdict(list)
    rss: dict[tuple, list[float]] = defaultdict(list)
    ratio: dict[tuple, float] = {}
    confounded: dict[tuple, bool] = {}
    compressed: dict[tuple, int] = {}
    for path in paths:
        with path.open(newline="") as f:
            for row in csv.DictReader(f):
                match = parse_name(row.get("dataset", ""))
                if match is None:
                    continue
                try:
                    p = int(row["parallelization"])
                    requested = float(row.get("spacing_kib", "0") or 0)
                    raw = row.get(spacing_column)
                    if raw in (None, ""):
                        raw = row.get("spacing_kib", "0")
                    effective = float(raw)
                except (KeyError, ValueError):
                    continue
                key = (row["dataset"], p, effective)
                tp[key].append(_float(row.get("throughput_gbs")))
                rss_value = _float(row.get("peak_rss_mib"))
                if rss_value > 0:
                    rss[key].append(rss_value)
                ratio[key] = _float(row.get("ratio"))
                compressed[key] = int(_float(row.get("compressed_bytes")))
                confounded[key] = confounded.get(key, False) or abs(effective - requested) > 1e-9

    # A cell is only usable when the reader did not cap the spacing and the file still has enough
    # chunks. Dropping it from the plots avoids off-grid tails and a fake peak from tail work.
    def valid(key: tuple) -> bool:
        if confounded.get(key, False):
            return False
        c = compressed.get(key, 0)
        effective = key[2]
        return bool(c) and effective > 0 and (c / (effective * 1024) >= min_chunks_per_p * key[1])

    tp = {k: float(np.median(v)) for k, v in tp.items() if v and valid(k)}
    rss = {k: float(np.median(v)) for k, v in rss.items() if v and valid(k)}
    return tp, rss, ratio, confounded, compressed


def draw(metric: str, values: dict, ratio: dict, confounded: dict, ps: list[int], out_dir: Path, dpi: int):
    datasets = sorted({k[0] for k in values})
    info = {name: parse_name(name) for name in datasets}
    probs = sorted({round(info[name][1], 4) for name in datasets if info[name]})
    # Use three columns for six marker probabilities to keep the grid compact.
    ncols = 3 if len(probs) <= 6 else 4
    nrows = math.ceil(len(probs) / ncols)
    all_values = list(values.values())
    if not all_values:
        return
    if metric == "rss":
        norm = LogNorm(vmin=max(1.0, min(all_values)), vmax=max(all_values))
        cbar_label = "peak RSS (MiB, log color)"
    else:
        norm = None
        cbar_label = "throughput (GB/s)"
    cmap = CMAP

    for p in ps:
        fig, axes = plt.subplots(
            nrows,
            ncols,
            figsize=(4.2 * ncols, 3.6 * nrows),
            constrained_layout=True,
            squeeze=False,
            sharex=True,
            sharey=True,
        )
        sc = None
        for idx, prob in enumerate(probs):
            ax = axes[idx // ncols][idx % ncols]
            xs, ys, cs, flagged = [], [], [], []
            for name in datasets:
                if not info[name] or round(info[name][1], 4) != prob:
                    continue
                for (d, pp, effective), value in values.items():
                    if d != name or pp != p:
                        continue
                    xs.append(effective)
                    ys.append(ratio.get((d, pp, effective), info[name][0]))
                    cs.append(value)
            if xs:
                sc = ax.scatter(xs, ys, c=cs, cmap=cmap, norm=norm, s=130, edgecolors="white", linewidths=0.6, zorder=3)
                # Mark the throughput peak of every compression-ratio row with a star.
                if metric == "throughput":
                    rows: dict[float, list[tuple[float, float]]] = defaultdict(list)
                    for x, y, c in zip(xs, ys, cs):
                        rows[round(y, 4)].append((x, c))
                    peak_x = [max(points, key=lambda pt: pt[1])[0] for points in rows.values()]
                    peak_y = list(rows.keys())
                    ax.scatter(
                        peak_x,
                        peak_y,
                        marker="*",
                        s=240,
                        c="red",
                        edgecolors="white",
                        linewidths=0.7,
                        zorder=5,
                        label="measured peak",
                    )
            ax.set_xscale("log", base=2)
            ax.set_title(f"marker p={prob:g}", fontsize=10)
            ax.grid(True, which="both", alpha=0.2)
            ax.tick_params(labelsize=8)
        for idx in range(len(probs), nrows * ncols):
            axes[idx // ncols][idx % ncols].axis("off")
        for ax in axes[-1, :]:
            ax.set_xlabel("effective spacing (KiB)", fontsize=9)
        for ax in axes[:, 0]:
            ax.set_ylabel("compression ratio", fontsize=9)
        if sc is not None:
            cbar = fig.colorbar(sc, ax=axes, shrink=0.75, pad=0.01)
            cbar.set_label(cbar_label, fontsize=9)
            cbar.ax.tick_params(labelsize=8)
        fig.suptitle(f"Synthetic {metric} matrix, P={p} (red star = throughput peak per ratio)", fontsize=13)
        out_dir.mkdir(parents=True, exist_ok=True)
        for ext in ("png", "pdf", "svg"):
            fig.savefig(out_dir / f"synth-P{p}-{metric}-matrix.{ext}", dpi=dpi)
        plt.close(fig)


def draw_peak_matrix(tp: dict, ratio: dict, confounded: dict, ps: list[int], out_dir: Path, dpi: int):
    """Peak effective spacing over (compression ratio, marker probability) per P."""
    datasets = sorted({k[0] for k in tp})
    info = {name: parse_name(name) for name in datasets}
    probs = sorted({round(info[name][1], 4) for name in datasets if info[name]})
    matches = sorted({info[name][0] for name in datasets if info[name]})
    # One row per match length (i.e., per compression ratio). The ratio is identical for all p.
    match_ratio: dict[int, float] = {}
    for name in datasets:
        if not info[name]:
            continue
        for (d, _p, _s), _v in tp.items():
            if d == name:
                match_ratio[info[name][0]] = ratio[(d, _p, _s)]
                break

    for p in ps:
        grid = np.full((len(matches), len(probs)), np.nan)
        for i, match in enumerate(matches):
            for j, prob in enumerate(probs):
                names = [n for n in datasets if info[n] and info[n][0] == match and round(info[n][1], 4) == prob]
                if not names:
                    continue
                name = names[0]
                points = [(s, v) for (d, pp, s), v in tp.items() if d == name and pp == p]
                if points:
                    grid[i, j] = max(points, key=lambda pt: pt[1])[0]
        if np.all(np.isnan(grid)):
            continue
        fig, ax = plt.subplots(figsize=(1.5 * len(probs) + 3.0, 0.42 * len(matches) + 2.0), constrained_layout=True)
        cmap = plt.get_cmap(CMAP).copy()
        cmap.set_bad("0.85")
        norm = LogNorm(vmin=np.nanmin(grid), vmax=np.nanmax(grid))
        im = ax.imshow(grid, aspect="auto", cmap=cmap, norm=norm)
        ax.set_xticks(range(len(probs)))
        ax.set_xticklabels([f"{x:g}" for x in probs])
        ax.set_yticks(range(len(matches)))
        ax.set_yticklabels([f"m{m:02d} (r={match_ratio.get(m, 0):.1f})" for m in matches], fontsize=8)
        ax.set_xlabel("marker probability")
        ax.set_ylabel("match length (compression ratio)")
        ax.set_title(f"Peak effective chunk spacing (KiB), P={p}")
        for i in range(len(matches)):
            for j in range(len(probs)):
                value = grid[i, j]
                if np.isfinite(value):
                    ax.text(
                        j,
                        i,
                        f"{value:g}",
                        ha="center",
                        va="center",
                        fontsize=7,
                        color="white" if value < 0.45 * np.nanmax(grid) else "black",
                    )
        cbar = fig.colorbar(im, ax=ax, shrink=0.85, pad=0.02)
        cbar.set_label("peak effective spacing (KiB, log color)", fontsize=9)
        cbar.ax.tick_params(labelsize=8)
        out_dir.mkdir(parents=True, exist_ok=True)
        for ext in ("png", "pdf", "svg"):
            fig.savefig(out_dir / f"synth-P{p}-peak-spacing-matrix.{ext}", dpi=dpi)
        plt.close(fig)


def draw_ratio_fits(tp: dict, ratio: dict, ps: list[int], out_dir: Path, dpi: int):
    """Peak spacing vs compression ratio, one line and power-law fit per marker probability."""
    datasets = sorted({k[0] for k in tp})
    info = {name: parse_name(name) for name in datasets}
    probs = sorted({round(info[name][1], 4) for name in datasets if info[name]})
    cmap = plt.get_cmap("viridis")
    for p in ps:
        fig, ax = plt.subplots(figsize=(7.0, 4.8), constrained_layout=True)
        for i, prob in enumerate(probs):
            xs, ys, censored_x, censored_y = [], [], [], []
            for name in datasets:
                if not info[name] or round(info[name][1], 4) != prob:
                    continue
                spacings = [s for (d, pp, s) in tp if d == name and pp == p]
                if not spacings:
                    continue
                points = [(s, tp[(name, p, s)]) for s in spacings]
                r = next(ratio[(d, pp, s)] for (d, pp, s) in tp if d == name and pp == p)
                peak = max(points, key=lambda pt: pt[1])
                if peak[0] == max(spacings):
                    censored_x.append(r)
                    censored_y.append(peak[0])
                else:
                    xs.append(r)
                    ys.append(peak[0])
            if not xs and not censored_x:
                continue
            color = cmap(i / max(1, len(probs) - 1))
            ax.plot(
                xs,
                ys,
                marker="o",
                markersize=6,
                linewidth=1.6,
                color=color,
                markeredgecolor="white",
                markeredgewidth=0.5,
                label=f"p={prob:g}",
            )
            if censored_x:
                ax.scatter(
                    censored_x,
                    censored_y,
                    marker="o",
                    s=52,
                    facecolors="none",
                    edgecolors=color,
                    linewidths=1.4,
                    zorder=4,
                )
            if len(xs) >= 3:
                coeff = np.polyfit(np.log(xs), np.log(ys), 1)
                x_fit = np.geomspace(min(xs), max(xs), 64)
                ax.plot(x_fit, np.exp(np.polyval(coeff, np.log(x_fit))), "--", linewidth=1.1, color=color, alpha=0.8)
                ax.annotate(
                    f"b={coeff[0]:.2f}",
                    (xs[-1], ys[-1]),
                    textcoords="offset points",
                    xytext=(4, 4),
                    fontsize=7,
                    color=color,
                )
        ax.set_xscale("log")
        ax.set_yscale("log", base=2)
        ax.set_xlabel("compression ratio")
        ax.set_ylabel("peak effective spacing (KiB)")
        ax.set_title(f"Peak spacing vs compression ratio, P={p} (dashed = power-law fit)")
        ax.grid(True, which="both", alpha=0.25)
        ax.legend(fontsize=8, title="marker p (open = file-limited peak)")
        out_dir.mkdir(parents=True, exist_ok=True)
        for ext in ("png", "pdf", "svg"):
            fig.savefig(out_dir / f"synth-P{p}-ratio-fit.{ext}", dpi=dpi)
        plt.close(fig)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--csv", nargs="+", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, default=Path(__file__).resolve().parent / "plots" / "matrix")
    ap.add_argument("--metrics", default="throughput,rss")
    ap.add_argument("--parallelizations", default="", help="default: all present")
    ap.add_argument("--spacing-column", default="effective_spacing_kib")
    ap.add_argument(
        "--min-chunks-per-p",
        type=float,
        default=2.0,
        help="drop cells with fewer than this multiple of P effective chunks",
    )
    ap.add_argument("--peak-matrix", action="store_true", help="also draw peak spacing over ratio x marker probability")
    ap.add_argument("--dpi", type=int, default=200)
    args = ap.parse_args()

    tp, rss, ratio, confounded, compressed = load(args.csv, args.spacing_column, args.min_chunks_per_p)
    if not tp:
        raise SystemExit("no synthetic rows found")
    ps = sorted({k[1] for k in tp})
    if args.parallelizations:
        wanted = {int(x) for x in args.parallelizations.split(",") if x.strip()}
        ps = [p for p in ps if p in wanted]
    print(
        f"datasets: {len({k[0] for k in tp})}, P: {ps}, "
        f"capped cells: {sum(1 for v in confounded.values() if v)}/{len(confounded)}"
    )
    for metric in [m.strip() for m in args.metrics.split(",") if m.strip()]:
        values = tp if metric == "throughput" else rss
        draw(metric, values, ratio, confounded, ps, args.out_dir, args.dpi)
    if args.peak_matrix:
        draw_peak_matrix(tp, ratio, confounded, ps, args.out_dir, args.dpi)
        draw_ratio_fits(tp, ratio, ps, args.out_dir, args.dpi)
    print(f"wrote plots under {args.out_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

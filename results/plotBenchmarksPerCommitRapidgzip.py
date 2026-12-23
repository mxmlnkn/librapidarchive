import argparse
from collections import defaultdict
from pathlib import Path
import shutil
import subprocess

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from git import Repo

DATA_SIZE_BYTES = 92624717312  # 256 copies of the uncompressed SRR22403185_2 FASTQ.
DATA_PATTERN = "result-commits-fastq-P128"
DEFAULT_BENCHMARK_DIR = Path(__file__).resolve().parent / "benchmarks" / "rapidgzip-v0.17.0-2026-12"
DEFAULT_OUTPUT_NAME = "benchmark-commits-per-commit-fastq-P128"
PNG_MAX_WIDTH = 1600
GREEN = "#009900"
PURPLE = "#aa00cc"
BG_COLOR = "#ffffff"
TEXT_COLOR = "#222222"
GRID_COLOR = "#d8d8d8"


def loadCommitData(dataPath):
    commits = {}
    failed = []
    for line in dataPath.read_text().splitlines():
        tokens = line.split()
        if len(tokens) < 2:
            continue
        samples = np.array([float(value) for value in tokens[1:]])
        if not np.any(samples > 0):
            failed.append(tokens[0])
            continue
        commits[tokens[0]] = {
            "commit": tokens[0],
            "samples": samples,
            "mean": float(np.mean(samples)),
            "minimum": float(np.min(samples)),
            "maximum": float(np.max(samples)),
        }
    return commits, failed


def orderCommits(repo, commits, tagsByCommit):
    commitHashes = set(commits)
    mainlineOrder = []
    for index, commit in enumerate(repo.iter_commits("HEAD", topo_order=True, reverse=True)):
        if commit.hexsha in commitHashes:
            mainlineOrder.append(commit.hexsha)
    for previous, current in zip(mainlineOrder, mainlineOrder[1:]):
        if not repo.is_ancestor(previous, current):
            raise RuntimeError(f"Mainline commit order is not topological: {previous} -> {current}")
    mainlineSet = set(mainlineOrder)
    maintenance = sorted(
        (commit for commit in commits if commit not in mainlineSet),
        key=lambda commit: commits[commit]["date"],
    )

    ordered = list(mainlineOrder)
    for commit in maintenance:
        date = commits[commit]["date"]
        index = next(
            (i for i, mainlineCommit in enumerate(ordered) if commits[mainlineCommit]["date"] > date),
            len(ordered),
        )
        ordered.insert(index, commit)

    if set(commits) - set(ordered):
        raise RuntimeError("Could not order all commits")

    commitsByTag = defaultdict(list)
    for tag, commit in tagsByCommit.items():
        if commit in commits:
            commitsByTag[commit].append(tag)
    return ordered, mainlineSet, commitsByTag


def resolveTags(repo):
    tags = {}
    for tag in repo.tags:
        if tag.name.startswith(("rapidgzip-v", "pragzip-v")):
            tags[tag.name] = tag.commit.hexsha
    return tags


def saveFigure(fig, outputPath, extension):
    if extension == "png":
        pngDpi = min(160.0, PNG_MAX_WIDTH / fig.get_figwidth())
        fig.savefig(outputPath, dpi=pngDpi, pil_kwargs={"optimize": True, "compress_level": 9})
        if optipng := shutil.which("optipng"):
            subprocess.run([optipng, "-quiet", "-o2", "-strip", "all", str(outputPath)], check=False)
    else:
        fig.savefig(outputPath)


def main():
    parser = argparse.ArgumentParser(description="Plot rapidgzip commit benchmark results over git history")
    parser.add_argument(
        "benchmark_dir",
        nargs="?",
        type=Path,
        default=DEFAULT_BENCHMARK_DIR,
        help="Combined benchmark result directory containing data/ and plots/",
    )
    parser.add_argument("--data-file", type=Path)
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--name", default=DEFAULT_OUTPUT_NAME)
    args = parser.parse_args()

    repoRoot = Path(__file__).resolve().parent.parent
    repo = Repo(str(repoRoot))
    dataPath = args.data_file or (args.benchmark_dir / "data" / f"{DATA_PATTERN}.dat")
    outputDir = args.output_dir or (args.benchmark_dir / "plots")

    commits, failedCommits = loadCommitData(dataPath)
    for hashValue, entry in commits.items():
        commit = repo.commit(hashValue)
        entry["date"] = commit.committed_datetime.strftime("%Y-%m-%d")
        entry["subject"] = commit.message.splitlines()[0]
    tags = resolveTags(repo)
    ordered, mainlineSet, tagsByCommit = orderCommits(repo, commits, tags)
    xByCommit = {commit: index for index, commit in enumerate(ordered)}

    print(f"Loaded {len(ordered)} successful commits; skipped {len(failedCommits)} failed rows")

    fig = plt.figure(figsize=(7.5, 4.2), facecolor=BG_COLOR)
    ax = fig.add_subplot(111, xlabel="Selected Commits, Oldest to Newest (Release Tags Labeled)", ylabel="Runtime (s)")
    ax.set_facecolor(BG_COLOR)
    ax.grid(axis="y", color=GRID_COLOR, linewidth=0.6, alpha=0.8)
    ax.set_axisbelow(True)

    xPositions = np.arange(len(ordered))
    means = np.array([commits[commit]["mean"] for commit in ordered])
    lowerErrors = [commits[commit]["mean"] - commits[commit]["minimum"] for commit in ordered]
    upperErrors = [commits[commit]["maximum"] - commits[commit]["mean"] for commit in ordered]
    mainlinePositions = np.array([i for i, commit in enumerate(ordered) if commit in mainlineSet])
    maintenancePositions = np.array([i for i, commit in enumerate(ordered) if commit not in mainlineSet])

    ax.plot(xPositions, means, color=GREEN, linewidth=1.0, alpha=0.75, zorder=2)
    ax.errorbar(
        mainlinePositions,
        means[mainlinePositions],
        yerr=[np.array(lowerErrors)[mainlinePositions], np.array(upperErrors)[mainlinePositions]],
        fmt="o",
        color=GREEN,
        ecolor=GREEN,
        elinewidth=0.8,
        capsize=2.5,
        markersize=4.2,
        markerfacecolor=GREEN,
        markeredgecolor="white",
        markeredgewidth=0.4,
        label="mainline commit (mean, min/max of 5 runs)",
        zorder=3,
    )
    if len(maintenancePositions) > 0:
        ax.errorbar(
            maintenancePositions,
            means[maintenancePositions],
            yerr=[np.array(lowerErrors)[maintenancePositions], np.array(upperErrors)[maintenancePositions]],
            fmt="s",
            color=PURPLE,
            ecolor=PURPLE,
            elinewidth=0.8,
            capsize=2.5,
            markersize=4.5,
            markerfacecolor="white",
            markeredgecolor=PURPLE,
            markeredgewidth=1.0,
            label="maintenance branch tag",
            zorder=4,
        )

    for commit in tagsByCommit:
        ax.axvline(xByCommit[commit], color=PURPLE, linewidth=0.4, alpha=0.18, zorder=1)

    tagPositions = []
    tagLabels = []
    for commit, commitTags in sorted(tagsByCommit.items(), key=lambda item: xByCommit[item[0]]):
        tagPositions.append(xByCommit[commit])
        tagLabels.append(commitTags[0].replace("rapidgzip-", "").replace("pragzip-", ""))
    ax.set_xticks(tagPositions)
    ax.set_xticklabels(tagLabels, rotation=90, fontsize=6, color=TEXT_COLOR)
    ax.tick_params(axis="x", length=3, pad=2)
    ax.tick_params(axis="y", labelsize=8)
    ax.set_xlim(-1, len(ordered))

    annotations = [
        {
            "commit": "dd678c7cb9",
            "previous": "d4aa8d4b2f",
            "label": "Use rpmalloc (dd678c7c)\nunclear; gone by 0.15.1",
            "offset": (-1, 9),
        },
        {
            "commit": "06b8e5154b",
            "previous": "27074ca0d0",
            "label": "128 KiB marker chunks (06b8e515)\n0.8.1 -> 0.9.0 regression\nunclear; gone by 0.15.1",
            "offset": (-7, 3),
        },
        {
            "commit": "9edb3b9792",
            "previous": "bb547cc927",
            "label": "Single-point dip (9edb3b97)\nunresolved; 19e661 inactive",
            "offset": (-10, -7),
        },
        {
            "commit": "a95c881594",
            "previous": "102312605f",
            "label": "0.14.2 -> 0.15.1 unmeasured gap\n"
            "likely fixes earlier regressions\n"
            "rpmalloc rewrite / read path / zlib-ng",
            "offset": (-10, 8),
        },
        {
            "commit": "e313c04a84",
            "previous": "d9ff0547c8",
            "label": "Single-LUT startup regression (e313c04a)\n"
            "fixed by precomputed LUTs (c79f1ba0)",
            "offset": (-4, 13),
        },
        {
            "commit": "59eb331706",
            "previous": "216dbaf118",
            "label": "v0.16.1 -> v0.16.2 (-13%)\nunmeasured commits",
            "offset": (-1, 3),
        },
    ]

    maxY = max(commits[commit]["maximum"] for commit in ordered)
    ax.set_ylim(4, maxY + 5)

    for annotation in annotations:
        commit = next((candidate for candidate in ordered if candidate.startswith(annotation["commit"])), None)
        previous = next((candidate for candidate in ordered if candidate.startswith(annotation["previous"])), None)
        if commit is None or previous is None:
            continue
        x = xByCommit[commit]
        y = commits[commit]["mean"]
        previousY = commits[previous]["mean"]
        change = (y / previousY - 1.0) * 100.0
        text = f"{annotation['label']}\n{previousY:.1f} -> {y:.1f} s ({change:+.0f}%)"
        dx, dy = annotation["offset"]
        ax.annotate(
            text,
            xy=(x, y),
            xytext=(x + dx, y + dy),
            ha="left",
            va="bottom" if dy >= 0 else "top",
            fontsize=7,
            linespacing=0.95,
            color=TEXT_COLOR,
            bbox={
                "boxstyle": "round,pad=0.25",
                "facecolor": "white",
                "edgecolor": PURPLE,
                "linewidth": 0.6,
                "alpha": 0.9,
            },
            arrowprops={
                "arrowstyle": "->",
                "color": PURPLE,
                "linewidth": 0.9,
                "shrinkA": 2,
                "shrinkB": 2,
            },
            zorder=7,
            annotation_clip=False,
        )

    ax.legend(loc="upper right", fontsize=7.5, framealpha=0.9)
    ax.set_title(
        "Rapidgzip No-Index FASTQ Decompression Over Commits "
        f"(P=128, {DATA_SIZE_BYTES / 1e9:.1f} GB, 5 runs)",
        fontsize=11,
        color=TEXT_COLOR,
    )
    fig.tight_layout()

    outputDir.mkdir(parents=True, exist_ok=True)
    for extension in ["png", "pdf"]:
        saveFigure(fig, outputDir / f"{args.name}.{extension}", extension)
    plt.close(fig)

    print("\nAnnotated breaks:")
    for annotation in annotations:
        commit = next((c for c in ordered if c.startswith(annotation["commit"])), None)
        previous = next((c for c in ordered if c.startswith(annotation["previous"])), None)
        if commit is None or previous is None:
            continue
        previousY = commits[previous]["mean"]
        y = commits[commit]["mean"]
        print(
            f"  {previous[:10]} -> {commit[:10]}: {previousY:.2f} -> {y:.2f} s "
            f"({(y / previousY - 1) * 100:+.0f}%) {annotation['label'].splitlines()[0]}"
        )


if __name__ == "__main__":
    main()

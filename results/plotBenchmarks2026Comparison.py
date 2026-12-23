#!/usr/bin/env python3
"""Compare the rapidgzip benchmark results across released versions."""

import argparse
from collections import OrderedDict
from pathlib import Path
import re
import shutil
import subprocess

import matplotlib
import matplotlib.colors
import matplotlib.pyplot as plt
import matplotlib.ticker
from matplotlib.lines import Line2D
from matplotlib.patches import Patch
from matplotlib.ticker import ScalarFormatter
import numpy as np
import pandas as pd

from plotBenchmarks2023 import dpi


SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_BENCHMARKS_DIR = SCRIPT_DIR / "benchmarks"

NEW_VERSION_NAME = "rapidgzip 0.17.0"
OLD_VERSION_NAME = "pragzip 0.5.0"

SCALING_SOURCES = OrderedDict(
    [
        (
            OLD_VERSION_NAME,
            {
                "base64": "pragzip-scaling-benchmarks-base64,silesia-2023-01-14/data",
                "silesia": "pragzip-scaling-benchmarks-base64,silesia-2023-01-14/data",
                "fastq": "pragzip-scaling-benchmarks-fastq-2023-04-01/data",
            },
        ),
        (
            "rapidgzip 0.8.1",
            {
                dataset: f"rapidgzip-0.8.1-scaling-benchmarks-2023-08-06/data/scaling-{dataset}"
                for dataset in ["base64", "silesia", "fastq"]
            },
        ),
        (
            "rapidgzip 0.9.0",
            {
                dataset: f"rapidgzip-0.9.0-scaling-benchmarks-2023-08-30/data/scaling-{dataset}"
                for dataset in ["base64", "silesia", "fastq"]
            },
        ),
        (
            NEW_VERSION_NAME,
            {
                dataset: "rapidgzip-v0.17.0-2026-12/data"
                for dataset in ["base64", "silesia", "fastq"]
            },
        ),
    ]
)

OLD_VARYING_DIR = "pragzip-benchmark-decompression-for-varying-compression-levels-2023-04-01"
NEW_VARYING_DIR = "rapidgzip-v0.17.0-2026-12/data"

OUTPUT_SUFFIX = ""
PNG_MAX_WIDTH = 900

LOGO_PURPLE = "#aa00cc"
LOGO_GREEN = "#009900"

# Newest version is fully saturated; older versions are mixed with white and
# use dotted/dashed line styles.
VERSION_WHITENING = [0.32, 0.22, 0.12, 0.0]
VERSION_LINESTYLES = [":", (0, (4, 2)), (0, (6, 2, 1.5, 2)), "-"]
VERSION_MARKERS = ["o", "s", "^", "D"]
VIOLIN_ALPHA = 0.50
LINE_WIDTH = 1.4
OLDER_VERSION_ALPHA = 0.8

BASELINE_COLORS = {
    "gzip": "#7f7f7f",
    "igzip": "#5f9ea0",
    "pigz": "#1f77b4",
    "pugz": "#8c564b",
}
BASELINE_BAR_COLOR = "#1f77b4"
# Corporate green/purple logo colors plus the tab10 orange from the indexed_bzip2 2.0 plots.
DATASET_COLORS = {
    "base64": "#aa00cc",
    "silesia": "#009900",
    "fastq": "#ff7f0e",
}
DATASET_DISPLAY_NAMES = {
    "base64": "Base64",
    "silesia": "Silesia",
    "fastq": "FASTQ",
}


def mixWithWhite(color, fraction):
    red, green, blue = matplotlib.colors.to_rgb(color)
    return tuple(channel + (1.0 - channel) * fraction for channel in (red, green, blue))


def versionColor(baseColor, versionIndex):
    fraction = VERSION_WHITENING[min(versionIndex, len(VERSION_WHITENING) - 1)]
    return mixWithWhite(baseColor, fraction)


def versionLineStyle(versionIndex):
    return VERSION_LINESTYLES[min(versionIndex, len(VERSION_LINESTYLES) - 1)]


def barColors():
    return {
        "old": versionColor(LOGO_PURPLE, 0),
        "new": LOGO_GREEN,
        "baseline": BASELINE_BAR_COLOR,
    }


def applyTheme(dark):
    if not dark:
        return
    plt.rcParams.update(
        {
            "figure.facecolor": "#000000",
            "axes.facecolor": "#000000",
            "savefig.facecolor": "#000000",
            "text.color": "#eeeeee",
            "axes.labelcolor": "#eeeeee",
            "axes.edgecolor": "#888888",
            "xtick.color": "#dddddd",
            "ytick.color": "#dddddd",
            "grid.color": "#333333",
            "legend.facecolor": "#000000",
            "legend.edgecolor": "#555555",
        }
    )


def textColor(dark):
    return "#dddddd" if dark else "0.2"


def separatorColor(dark):
    return "#555555" if dark else "0.8"


def loadArray(path):
    if path is None or not path.is_file() or path.stat().st_size == 0:
        return None
    try:
        data = np.loadtxt(path, ndmin=2)
    except Exception as error:
        print(f"Skipping unreadable file {path}: {error}")
        return None
    if data.size == 0 or data.shape[0] == 0:
        return None
    return data


def getBandwidthDistributions(path):
    data = loadArray(path)
    if data is None:
        return None

    distributions = {}
    for threadCount in np.unique(data[:, 0]):
        subset = data[data[:, 0] == threadCount]
        distributions[int(threadCount)] = subset[:, 1] / subset[:, 2] / 1e6
    return distributions


def getChunkSizeDistributions(path):
    data = loadArray(path)
    if data is None or data.shape[1] < 4:
        return None

    distributions = {}
    for chunkSize in np.unique(data[:, 1]):
        subset = data[data[:, 1] == chunkSize]
        distributions[float(chunkSize) / 1024.0**2] = subset[:, 2] / subset[:, 3] / 1e6
    return int(data[0, 0]), float(data[0, 2]) / 1024.0**3, distributions


def findChunkSizeFile(folder, tool):
    for candidate in [
        folder / f"result-chunk-size-{tool}-base64-dev-null.dat",
        folder / f"result-chunk-size-{tool}-dev-null.dat",
    ]:
        if candidate.is_file():
            return candidate
    return None


def findScalingFile(folder, dataset, indexed):
    if indexed:
        candidates = [folder / f"result-parallel-decompression-{dataset}-pragzip-index-dev-null.dat"]
    else:
        candidates = [
            folder / f"result-parallel-decompression-{dataset}-pragzip-dev-null.dat",
            folder / f"result-parallel-decompression-{dataset}-pragzip-4-MiB-chunks-dev-null.dat",
        ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def findNewestBaselineFile(benchmarksDir, dataset, fileNamePattern):
    for version, sourceMap in reversed(SCALING_SOURCES.items()):
        folder = benchmarksDir / sourceMap[dataset]
        path = folder / fileNamePattern.format(dataset=dataset)
        if path.is_file():
            return path, version
    return None, None


def collectRapidgzipScalingDescriptors(benchmarksDir, dataset):
    descriptors = []
    newestVersionIndex = len(SCALING_SOURCES) - 1
    for versionIndex, (version, sourceMap) in enumerate(SCALING_SOURCES.items()):
        folder = benchmarksDir / sourceMap[dataset]
        if not folder.is_dir():
            continue
        lineAlpha = 1.0 if versionIndex == newestVersionIndex else OLDER_VERSION_ALPHA
        for indexed in [True, False]:
            path = findScalingFile(folder, dataset, indexed)
            if path is None:
                continue
            distributions = getBandwidthDistributions(path)
            if distributions is None:
                continue
            descriptors.append(
                {
                    "kind": "rapidgzip",
                    "version": version,
                    "versionIndex": versionIndex,
                    "indexed": indexed,
                    "name": f"{version}$^{{\\mathrm{{i}}}}$" if indexed else version,
                    "color": versionColor(LOGO_GREEN if indexed else LOGO_PURPLE, versionIndex),
                    "linestyle": versionLineStyle(versionIndex),
                    "marker": VERSION_MARKERS[versionIndex % len(VERSION_MARKERS)],
                    "isHorizontal": False,
                    "distributions": distributions,
                    "filled": indexed,
                    "alpha": lineAlpha,
                    "violinAlpha": VIOLIN_ALPHA * lineAlpha,
                    "linewidth": LINE_WIDTH,
                    "zorder": 4 + (1 if indexed else 0) + 0.1 * versionIndex,
                }
            )
    return descriptors


def setThreadCountAxis(ax, threadCounts):
    ticks = sorted(threadCounts)
    if not ticks:
        return
    ax.set_xlim(ticks[0] / 1.1, ticks[-1] * 1.1)
    ax.set_xticks(ticks)
    ax.xaxis.set_major_formatter(ScalarFormatter())
    ax.minorticks_off()


def addScalingDescriptor(ax, descriptor):
    distributions = descriptor["distributions"]
    threadCounts = sorted(distributions)
    color = descriptor["color"]
    linestyle = descriptor["linestyle"]
    marker = descriptor["marker"]

    if descriptor["isHorizontal"]:
        allBandwidths = np.concatenate([distributions[threadCount] for threadCount in threadCounts])
        ax.axhline(
            float(np.median(allBandwidths)),
            color=color,
            linestyle=linestyle,
            linewidth=descriptor["linewidth"],
            alpha=descriptor["alpha"],
        )
        symbol = Line2D(
            [0],
            [0],
            color=color,
            linestyle=linestyle,
            linewidth=descriptor["linewidth"],
            alpha=descriptor["alpha"],
        )
    else:
        positions = list(threadCounts)
        widths = [threadCount / 10.0 for threadCount in threadCounts]
        values = [distributions[threadCount] for threadCount in threadCounts]
        violins = ax.violinplot(
            values,
            positions=positions,
            widths=widths,
            points=50,
            showextrema=False,
            showmedians=False,
        )
        for body in violins["bodies"]:
            body.set_facecolor(color)
            body.set_edgecolor("none")
            body.set_alpha(descriptor["violinAlpha"])
            body.set_zorder(descriptor["zorder"] - 1)

        medians = [float(np.median(value)) for value in values]
        markerStyle = {}
        if marker is not None:
            markerStyle = {
                "marker": marker,
                "markersize": 4.5,
                "markerfacecolor": color if descriptor["filled"] else "none",
                "markeredgecolor": color,
                "markeredgewidth": 0.9,
            }
        ax.plot(
            positions,
            medians,
            color=color,
            linestyle=linestyle,
            linewidth=descriptor["linewidth"],
            alpha=descriptor["alpha"],
            zorder=descriptor["zorder"],
            **markerStyle,
        )
        symbol = Line2D(
            [0],
            [0],
            color=color,
            linestyle=linestyle,
            linewidth=descriptor["linewidth"],
            alpha=descriptor["alpha"],
            **markerStyle,
        )
    return threadCounts, symbol


def plotScalingComparison(benchmarksDir, outputDir, dark):
    datasets = ["base64", "silesia", "fastq"]
    baselineSpecs = [
        ("gzip", "result-decompression-{dataset}-gzip-dev-null.dat", "gzip", ":", True, None),
        ("igzip", "result-decompression-{dataset}-igzip-dev-null.dat", "igzip", "-.", True, None),
        ("pigz", "result-decompression-{dataset}-pigz-dev-null.dat", "pigz", (0, (4, 2)), False, "v"),
        (
            "pugz (sync)",
            "result-parallel-decompression-{dataset}-pugz-sync-dev-null.dat",
            "pugz",
            (0, (2, 1.5)),
            False,
            "s",
        ),
        (
            "pugz (async)",
            "result-parallel-decompression-{dataset}-pugz-dev-null.dat",
            "pugz",
            "-",
            False,
            "s",
        ),
    ]

    for dataset in datasets:
        descriptors = []
        baselineSources = []

        for name, pattern, baselineKey, linestyle, isHorizontal, marker in baselineSpecs:
            path, sourceVersion = findNewestBaselineFile(benchmarksDir, dataset, pattern)
            if path is None:
                continue
            distributions = getBandwidthDistributions(path)
            if distributions is None:
                continue
            baselineSources.append(f"{name} ({sourceVersion})")
            descriptors.append(
                {
                    "kind": "baseline",
                    "name": name,
                    "color": BASELINE_COLORS[baselineKey],
                    "linestyle": linestyle,
                    "marker": marker,
                    "isHorizontal": isHorizontal,
                    "distributions": distributions,
                    "filled": True,
                    "alpha": 1.0,
                    "violinAlpha": 0.28,
                    "linewidth": LINE_WIDTH,
                    "zorder": 3,
                }
            )

        descriptors.extend(collectRapidgzipScalingDescriptors(benchmarksDir, dataset))

        if not descriptors:
            print(f"No scaling data found for {dataset}")
            continue

        print(f"\nScaling plot {dataset}: baseline data from {', '.join(baselineSources)}")

        fig = plt.figure(figsize=(6, 3.5))
        ax = fig.add_subplot(111, xlabel="Number of Cores", ylabel="Bandwidth / (MB/s)", xscale="log", yscale="log")
        ax.grid(axis="both")

        allThreadCounts = set()
        symbols = []
        labels = []

        for descriptor in descriptors:
            threadCounts, symbol = addScalingDescriptor(ax, descriptor)
            allThreadCounts.update(threadCounts)
            symbols.append(symbol)
            labels.append(descriptor["name"])

        setThreadCountAxis(ax, allThreadCounts)
        ax.set_ylim(100, 50000)
        ax.yaxis.set_major_locator(matplotlib.ticker.LogLocator(subs=(1.0, 0.5, 0.2)))
        ax.yaxis.set_minor_formatter(ScalarFormatter())
        ax.yaxis.set_major_formatter(ScalarFormatter())

        ax.legend(
            symbols,
            labels,
            loc="upper left",
            labelspacing=0.25,
            columnspacing=1.2,
            borderpad=0.35,
            handletextpad=0.5,
            handlelength=2.2,
            borderaxespad=0.5,
            ncol=2,
            fontsize=7,
            title="$^{\\mathrm{i}}$ decompression with an existing index",
            title_fontsize=7,
        )
        ax.set_title(f"Parallel Decompression Comparison: {DATASET_DISPLAY_NAMES[dataset]}")
        fig.tight_layout(pad=0.5)

        for extension in ["png", "pdf"]:
            saveFigure(
                fig,
                outputDir / f"rapidgzip-version-comparison-{dataset}{OUTPUT_SUFFIX}.{extension}",
                extension,
            )
        plt.close(fig)


def plotParallelEfficiencyComparison(benchmarksDir, outputDir, dark):
    fig = plt.figure(figsize=(6, 3.5))
    ax = fig.add_subplot(111, xlabel="Number of Cores", ylabel="Parallel Efficiency", xscale="log")
    ax.grid(axis="both")

    allThreadCounts = set()
    symbols = []
    labels = []
    for dataset in ["base64", "silesia", "fastq"]:
        descriptors = []
        for descriptor in collectRapidgzipScalingDescriptors(benchmarksDir, dataset):
            if descriptor["indexed"]:
                continue
            distributions = descriptor["distributions"]
            if 1 not in distributions:
                continue
            reference = float(np.median(distributions[1]))
            if reference <= 0:
                continue
            descriptor = dict(descriptor)
            descriptor["name"] = descriptor["version"].split()[-1]
            descriptor["color"] = versionColor(DATASET_COLORS[dataset], descriptor["versionIndex"])
            descriptor["distributions"] = {
                threadCount: values / reference / threadCount
                for threadCount, values in distributions.items()
            }
            descriptors.append(descriptor)
        if not descriptors:
            print(f"No parallel efficiency data found for {dataset}")
            continue

        for descriptor in descriptors:
            threadCounts, symbol = addScalingDescriptor(ax, descriptor)
            allThreadCounts.update(threadCounts)
            symbols.append(symbol)
            labels.append(descriptor["name"])

    if not symbols:
        plt.close(fig)
        return

    print("\nParallel efficiency plot")

    setThreadCountAxis(ax, allThreadCounts)
    ax.set_ylim(0, 1.05)

    ax.legend(
        symbols,
        labels,
        loc="lower left",
        labelspacing=0.3,
        columnspacing=1.2,
        borderpad=0.35,
        handletextpad=0.5,
        ncol=3,
        fontsize=8,
        handlelength=3.0,
        title="Base64 (purple), Silesia (green), FASTQ (orange)\n"
        "Chunk Size: 4 MiB, no index",
        title_fontsize=8,
    )
    ax.set_title("Parallel Efficiency Over Rapidgzip Versions")
    fig.tight_layout()

    for extension in ["png", "pdf"]:
        saveFigure(
            fig,
            outputDir / f"rapidgzip-version-comparison-parallel-efficiency{OUTPUT_SUFFIX}.{extension}",
            extension,
        )
    plt.close(fig)


def plotChunkSizeComparison(benchmarksDir, outputDir, dark):
    fig = plt.figure(figsize=(6, 3.5))
    ax = fig.add_subplot(111, xlabel="Chunk Size / MiB", ylabel="Bandwidth / (MB/s)", xscale="log", yscale="log")
    ax.grid(axis="both")

    descriptors = []
    pugzDescriptors = []
    seenPugzRuns = set()
    for version, sourceMap in SCALING_SOURCES.items():
        path = findChunkSizeFile(benchmarksDir / sourceMap["base64"], "pugz")
        if path is None:
            continue
        pugzData = getChunkSizeDistributions(path)
        if pugzData is None:
            continue
        parallelization, dataGiB, distributions = pugzData
        key = (parallelization, round(dataGiB, 3))
        if key in seenPugzRuns:
            continue
        seenPugzRuns.add(key)
        pugzDescriptors.append(
            {
                "kind": "baseline",
                "name": f"pugz (P={parallelization}, {dataGiB:g} GiB)",
                "color": BASELINE_COLORS["pugz"],
                "linestyle": (0, (2, 1.5)),
                "marker": None,
                "isHorizontal": False,
                "distributions": distributions,
                "filled": True,
                "alpha": 1.0,
                "violinAlpha": 0.28,
                "linewidth": LINE_WIDTH,
                "zorder": 3,
            }
        )
    for index, descriptor in enumerate(pugzDescriptors):
        isOlder = index < len(pugzDescriptors) - 1
        descriptor["color"] = mixWithWhite(BASELINE_COLORS["pugz"], 0.3) if isOlder else BASELINE_COLORS["pugz"]
        descriptor["linestyle"] = (0, (4, 2)) if isOlder else (0, (2, 1.5))
        descriptor["alpha"] = 0.85 if isOlder else 1.0
        descriptor["violinAlpha"] = 0.24 if isOlder else 0.28
    descriptors.extend(pugzDescriptors)

    newestVersionIndex = len(SCALING_SOURCES) - 1
    for versionIndex, (version, sourceMap) in enumerate(SCALING_SOURCES.items()):
        path = findChunkSizeFile(benchmarksDir / sourceMap["base64"], "pragzip")
        if path is None:
            continue
        chunkSizeData = getChunkSizeDistributions(path)
        if chunkSizeData is None:
            print(f"Skipping unreadable chunk-size data for {version}: {path}")
            continue
        parallelization, dataGiB, distributions = chunkSizeData
        lineAlpha = 1.0 if versionIndex == newestVersionIndex else OLDER_VERSION_ALPHA
        descriptors.append(
            {
                "kind": "rapidgzip",
                "name": f"{version} (P={parallelization}, {dataGiB:g} GiB)",
                "color": versionColor(LOGO_PURPLE, versionIndex),
                "linestyle": versionLineStyle(versionIndex),
                "marker": None,
                "isHorizontal": False,
                "distributions": distributions,
                "filled": False,
                "alpha": lineAlpha,
                "violinAlpha": VIOLIN_ALPHA * lineAlpha,
                "linewidth": LINE_WIDTH,
                "zorder": 4 + 0.1 * versionIndex,
            }
        )

    if not descriptors:
        plt.close(fig)
        print("Skipping chunk-size comparison: no data found")
        return

    print("\nChunk-size comparison")

    allChunkSizes = set()
    symbols = []
    labels = []
    allBandwidths = []
    for descriptor in descriptors:
        chunkSizes, symbol = addScalingDescriptor(ax, descriptor)
        allChunkSizes.update(chunkSizes)
        symbols.append(symbol)
        labels.append(descriptor["name"])
        allBandwidths.extend(np.concatenate(list(descriptor["distributions"].values())))

    chunkSizeTicks = sorted(allChunkSizes)
    if chunkSizeTicks:
        ax.set_xlim(chunkSizeTicks[0] / 1.15, chunkSizeTicks[-1] * 1.15)
        ax.set_xticks(chunkSizeTicks)
        ax.xaxis.set_major_formatter(matplotlib.ticker.StrMethodFormatter("{x:g}"))
        ax.minorticks_off()
    if allBandwidths:
        minimumBandwidth = float(np.min(allBandwidths))
        maximumBandwidth = float(np.max(allBandwidths))
        ax.set_ylim(minimumBandwidth / 1.5, maximumBandwidth * 1.5)
    ax.yaxis.set_major_locator(matplotlib.ticker.LogLocator(subs=(1.0, 0.5, 0.2)))
    ax.yaxis.set_minor_formatter(ScalarFormatter())
    ax.yaxis.set_major_formatter(ScalarFormatter())

    ax.legend(
        symbols,
        labels,
        loc="lower left",
        labelspacing=0.35,
        fontsize=8,
        handlelength=3.0,
        title="base64 data; older shaded + dashed/dotted",
        title_fontsize=8,
    )
    ax.set_title("Chunk-Size Comparison: Base64")
    fig.tight_layout()

    saveBarFigure(fig, outputDir, "rapidgzip-version-comparison-chunk-size")
    plt.close(fig)


def readCompressionLevels(path):
    if not path.is_file():
        return None
    data = pd.read_csv(path, header=None, sep=";", comment="#")
    if data.shape[0] == 0:
        return None
    data = data.set_axis(["tool", "P", "size", "time", "csize"], axis=1)
    data["bandwidth"] = data["size"] / data["time"] / 1e9
    maxP = data["P"].max()
    data = data[data["P"] == maxP]
    grouped = data.groupby("tool")
    result = pd.DataFrame(
        {
            "mean": grouped["bandwidth"].mean(),
            "std": grouped["bandwidth"].std().fillna(0.0),
            "ratio": (grouped["size"].median() / grouped["csize"].median()).round(2),
            "order": {tool: index for index, tool in enumerate(data["tool"].drop_duplicates())},
            "values": grouped["bandwidth"].apply(np.asarray),
        }
    )
    return result.sort_values("order")


def normalizeCompressionFormatTool(tool):
    tool = str(tool).strip()
    tool = tool.replace(" -o /dev/null", "")
    tool = tool.replace(" -k", "")
    tool = tool.replace(" -c", "")
    tool = tool.replace(" -f", "")
    tool = re.sub(r" -[pPn] [0-9]*", "", tool)
    tool = re.sub(r" --threads [0-9]*", "", tool)
    tool = tool.replace("--import-index", "(index)")
    tool = tool.replace("rapidgzip", "pragzip")
    return tool.strip()


def readCompressionFormats(path):
    if not path.is_file():
        return None
    data = pd.read_csv(path, header=None, sep=";", comment="#")
    if data.shape[0] == 0:
        return None
    data = data.set_axis(["compressor", "decompressor", "P", "size", "time", "csize"], axis=1)
    data["compressor"] = data["compressor"].map(normalizeCompressionFormatTool)
    data["decompressor"] = data["decompressor"].map(normalizeCompressionFormatTool)
    data["bandwidth"] = data["size"] / data["time"] / 1e9
    grouped = data.groupby(["P", "compressor", "decompressor"])
    result = pd.DataFrame(
        {
            "mean": grouped["bandwidth"].mean(),
            "std": grouped["bandwidth"].std().fillna(0.0),
            "ratio": (grouped["size"].median() / grouped["csize"].median()).round(2),
            "values": grouped["bandwidth"].apply(np.asarray),
        }
    )
    return result


def saveFigure(fig, path, extension):
    if extension == "png":
        pngDpi = min(dpi, PNG_MAX_WIDTH / fig.get_figwidth())
        fig.savefig(
            path,
            dpi=pngDpi,
            pil_kwargs={"optimize": True, "compress_level": 9},
        )
        if optipng := shutil.which("optipng"):
            subprocess.run(
                [optipng, "-quiet", "-o2", "-strip", "all", str(path)],
                check=False,
            )
    else:
        fig.savefig(path)


def saveBarFigure(fig, outputDir, name):
    for extension in ["png", "pdf"]:
        saveFigure(fig, outputDir / f"{name}{OUTPUT_SUFFIX}.{extension}", extension)


def finiteSamples(distribution):
    if distribution is None:
        return np.asarray([])
    values = np.asarray(distribution, dtype=float)
    return values[np.isfinite(values)]


def plotPairedHorizontalBars(
    ax,
    labels,
    oldValues,
    oldErrors,
    newValues,
    newErrors,
    oldColor,
    newColor,
    logX,
    speedups=None,
    oldDistributions=None,
    newDistributions=None,
    baselineValues=None,
    baselineErrors=None,
    baselineDistributions=None,
    baselineColor=None,
    dark=False,
):
    yPositions = np.arange(len(labels))
    barHeight = 0.42
    valueCandidates = []
    extentCandidates = []

    def includeDistributionExtents(values, errors, distributions):
        for index, (value, error) in enumerate(zip(values, errors)):
            samples = finiteSamples(distributions[index] if distributions is not None else None)
            if value is not None and value > 0:
                valueCandidates.append(value)
                extentCandidates.append(value + max(0.0, error or 0.0))
            if samples.size > 0:
                valueCandidates.append(float(np.min(samples)))
                extentCandidates.append(float(np.max(samples)))

    includeDistributionExtents(oldValues, oldErrors, oldDistributions)
    includeDistributionExtents(newValues, newErrors, newDistributions)
    if baselineValues is not None:
        includeDistributionExtents(baselineValues, baselineErrors, baselineDistributions)

    maxExtent = max(extentCandidates) if extentCandidates else 1.0
    left = min(valueCandidates) / 2.0 if logX and valueCandidates else 0.0

    def width(value):
        return value - left if logX else value

    labelTexts = []
    rowLabelTexts = [[] for _ in labels]
    pendingSpeedups = []

    if logX:
        ax.set_xscale("log")

    def drawBar(position, value, error, color, distribution, height):
        samples = finiteSamples(distribution)
        extent = value + max(0.0, error or 0.0)
        if samples.size > 0:
            extent = max(extent, float(np.max(samples)))
        ax.barh(
            position,
            width(value),
            height=height,
            left=left,
            color=color,
            alpha=0.6,
            edgecolor="none",
            zorder=1,
        )
        if samples.size > 1:
            result = ax.violinplot(
                samples,
                positions=[position],
                vert=False,
                widths=height,
                points=50,
                showextrema=False,
                showmedians=False,
            )
            for body in result["bodies"]:
                body.set_facecolor(color)
                body.set_edgecolor("none")
                body.set_alpha(1.0)
                body.set_zorder(2)
        textX = extent * 1.03 if logX else extent + 0.012 * maxExtent
        text = ax.text(
            textX,
            position,
            f"{value:.2g}",
            va="center",
            ha="left",
            fontsize=7,
            zorder=4,
        )
        return extent, text

    for index in range(len(labels)):
        oldValue = oldValues[index]
        newValue = newValues[index]
        oldExtent = 0.0
        newExtent = 0.0
        if oldValue is not None:
            oldExtent, text = drawBar(
                index - barHeight / 2,
                oldValue,
                oldErrors[index],
                oldColor,
                oldDistributions[index] if oldDistributions is not None else None,
                barHeight,
            )
            rowLabelTexts[index].append(text)
            labelTexts.append(text)
        if newValue is not None:
            newExtent, text = drawBar(
                index + barHeight / 2,
                newValue,
                newErrors[index],
                newColor,
                newDistributions[index] if newDistributions is not None else None,
                barHeight,
            )
            rowLabelTexts[index].append(text)
            labelTexts.append(text)
        if baselineValues is not None and baselineValues[index] is not None:
            _, text = drawBar(
                index,
                baselineValues[index],
                baselineErrors[index],
                baselineColor,
                baselineDistributions[index] if baselineDistributions is not None else None,
                2.0 * barHeight,
            )
            rowLabelTexts[index].append(text)
            labelTexts.append(text)

        if speedups is not None and oldValue and newValue and oldValue > 0:
            pendingSpeedups.append((index, max(oldExtent, newExtent), speedups[index]))

    ax.set_yticks(yPositions)
    ax.set_yticklabels(labels, family="monospace", fontsize=8)
    ax.set_ylim(len(labels) - 0.5, -0.5)

    ax.figure.canvas.draw()
    renderer = ax.figure.canvas.get_renderer()
    inverseTransform = ax.transData.inverted()

    def textRight(text):
        boundingBox = text.get_window_extent(renderer=renderer)
        return float(inverseTransform.transform((boundingBox.x1, (boundingBox.y0 + boundingBox.y1) / 2))[0])

    speedupTexts = []
    for index, anchor, speedup in pendingSpeedups:
        rowRight = anchor
        for text in rowLabelTexts[index]:
            try:
                rowRight = max(rowRight, textRight(text))
            except Exception:
                pass
        speedupX = rowRight * 1.09 if logX else rowRight + 0.04 * maxExtent
        if np.isfinite(speedup):
            ax.annotate(
                "",
                xy=(speedupX, index + 0.44),
                xytext=(speedupX, index - 0.44),
                arrowprops={
                    "arrowstyle": "->",
                    "color": LOGO_GREEN,
                    "lw": 1.7,
                    "connectionstyle": "arc3,rad=-1.7",
                },
                zorder=6,
                annotation_clip=False,
            )
        textX = speedupX * 1.42 if logX else speedupX + 0.07 * maxExtent
        speedupTexts.append(
            ax.text(
                textX,
                index,
                f"{speedup:.2f}×",
                va="center",
                ha="left",
                fontsize=9.5,
                fontweight="bold",
                color=LOGO_GREEN,
            )
        )

    ax.figure.canvas.draw()
    renderer = ax.figure.canvas.get_renderer()
    maxX = maxExtent
    for text in list(labelTexts) + speedupTexts:
        try:
            maxX = max(maxX, textRight(text))
        except Exception:
            pass
    ax.set_xlim(left, maxX * (1.38 if logX else 1.08))


def plotCompressionLevelsComparison(benchmarksDir, outputDir, logX, dark):
    oldPath = benchmarksDir / OLD_VARYING_DIR / "compression-levels-pragzip-dev-null.dat"
    newPath = benchmarksDir / NEW_VARYING_DIR / "compression-levels-pragzip-dev-null.dat"
    oldData = readCompressionLevels(oldPath)
    newData = readCompressionLevels(newPath)
    if oldData is None or newData is None:
        print("Skipping compression-level comparison: missing input files")
        return

    tools = [tool for tool in oldData.index if tool in newData.index]
    oldMeans = [oldData.loc[tool, "mean"] for tool in tools]
    oldErrors = [oldData.loc[tool, "std"] for tool in tools]
    oldDistributions = [oldData.loc[tool, "values"] for tool in tools]
    newMeans = [newData.loc[tool, "mean"] for tool in tools]
    newErrors = [newData.loc[tool, "std"] for tool in tools]
    newDistributions = [newData.loc[tool, "values"] for tool in tools]
    speedups = [new / old if old > 0 else float("nan") for old, new in zip(oldMeans, newMeans)]

    summary = pd.DataFrame(
        {
            OLD_VERSION_NAME: oldData.loc[tools, "mean"],
            NEW_VERSION_NAME: newData.loc[tools, "mean"],
            "speedup": speedups,
        }
    )
    print("\nCompression-level comparison at P=128 (GB/s):")
    print(summary)

    palette = barColors()
    oldColor = palette["old"]
    newColor = palette["new"]

    fig = plt.figure(figsize=(6, 5))
    ax = fig.add_subplot(111, xlabel="Decompression Bandwidth / (GB/s)", ylabel="Tool Used for Compression")
    plotPairedHorizontalBars(
        ax,
        tools,
        oldMeans,
        oldErrors,
        newMeans,
        newErrors,
        oldColor,
        newColor,
        logX,
        speedups=speedups,
        oldDistributions=oldDistributions,
        newDistributions=newDistributions,
        dark=dark,
    )

    familyPrefixes = [tool.split(" ")[0] for tool in tools]
    for index in range(1, len(tools)):
        if familyPrefixes[index] != familyPrefixes[index - 1]:
            ax.axhline(index - 0.5, color=separatorColor(dark), linewidth=0.8)

    ax.legend(
        [Patch(color=oldColor), Patch(color=newColor)],
        [OLD_VERSION_NAME, NEW_VERSION_NAME],
        loc="best",
    )
    fig.suptitle(
        "Compression-Level Comparison at 128 Cores, Silesia (Repeated 2 × Parallelization)",
        fontsize=9.5,
    )
    fig.tight_layout(pad=0.7)
    saveBarFigure(fig, outputDir, "rapidgzip-version-comparison-compression-levels")
    plt.close(fig)


def plotCompressionFormatsComparison(benchmarksDir, outputDir, logX, dark):
    oldPath = benchmarksDir / OLD_VARYING_DIR / "compression-formats-dev-null.dat"
    newPath = benchmarksDir / NEW_VARYING_DIR / "compression-formats-dev-null.dat"
    oldData = readCompressionFormats(oldPath)
    newData = readCompressionFormats(newPath)
    if oldData is None or newData is None:
        print("Skipping compression-format comparison: missing input files")
        return

    selections = [
        ("bgzip → bgzip", 1, "bgzip", "bgzip"),
        ("gzip → bgzip", 1, "gzip", "bgzip"),
        ("gzip → rapidgzip", 1, "gzip", "pragzip"),
        ("gzip → igzip", 1, "gzip", "igzip"),
        ("zstd → zstd", 1, "zstd", "zstd"),
        ("zstd → pzstd", 1, "zstd", "pzstd"),
        ("pzstd → pzstd", 1, "pzstd", "pzstd"),
        ("bzip2 → lbzip2", 1, "bzip2", "lbzip2"),
        ("lz4 → lz4", 1, "lz4", "lz4"),
        ("bgzip → bgzip", 16, "bgzip", "bgzip"),
        ("gzip → bgzip", 16, "gzip", "bgzip"),
        ("gzip → rapidgzip", 16, "gzip", "pragzip"),
        ("gzip → rapidgzip (index)", 16, "gzip", "pragzip (index)"),
        ("zstd → pzstd", 16, "zstd", "pzstd"),
        ("pzstd → pzstd", 16, "pzstd", "pzstd"),
        ("bzip2 → lbzip2", 16, "bzip2", "lbzip2"),
        ("bgzip → bgzip", 128, "bgzip", "bgzip"),
        ("gzip → rapidgzip", 128, "gzip", "pragzip"),
        ("gzip → rapidgzip (index)", 128, "gzip", "pragzip (index)"),
        ("pzstd → pzstd", 128, "pzstd", "pzstd"),
        ("bzip2 → lbzip2", 128, "bzip2", "lbzip2"),
    ]

    labels = []
    keptParallelizations = []
    oldValues = []
    oldErrors = []
    oldDistributions = []
    newValues = []
    newErrors = []
    newDistributions = []
    baselineValues = []
    baselineErrors = []
    baselineDistributions = []
    speedups = []

    for displayName, parallelization, compressor, decompressor in selections:
        key = (parallelization, compressor, decompressor)
        oldRow = oldData.loc[key] if key in oldData.index else None
        newRow = newData.loc[key] if key in newData.index else None
        if oldRow is None and newRow is None:
            continue

        labels.append(f"{displayName} ({parallelization})")
        keptParallelizations.append(parallelization)
        isRapidgzip = decompressor.startswith("pragzip")
        if isRapidgzip:
            oldValue = float(oldRow["mean"]) if oldRow is not None else None
            newValue = float(newRow["mean"]) if newRow is not None else None
            oldError = float(oldRow["std"]) if oldRow is not None else 0.0
            newError = float(newRow["std"]) if newRow is not None else 0.0
            oldValues.append(oldValue)
            oldErrors.append(oldError)
            oldDistributions.append(oldRow["values"] if oldRow is not None else None)
            newValues.append(newValue)
            newErrors.append(newError)
            newDistributions.append(newRow["values"] if newRow is not None else None)
            baselineValues.append(None)
            baselineErrors.append(0.0)
            baselineDistributions.append(None)
            speedups.append(newValue / oldValue if oldValue and newValue and oldValue > 0 else float("nan"))
        else:
            oldValues.append(None)
            oldErrors.append(0.0)
            oldDistributions.append(None)
            newValues.append(None)
            newErrors.append(0.0)
            newDistributions.append(None)
            value = float(newRow["mean"]) if newRow is not None else float(oldRow["mean"])
            error = float(newRow["std"]) if newRow is not None else float(oldRow["std"])
            baselineValues.append(value)
            baselineErrors.append(error)
            baselineDistributions.append(newRow["values"] if newRow is not None else oldRow["values"])
            speedups.append(float("nan"))

    if not labels:
        print("Skipping compression-format comparison: no matching rows")
        return

    summary = pd.DataFrame(
        {
            OLD_VERSION_NAME: oldValues,
            NEW_VERSION_NAME: newValues,
            "baseline": baselineValues,
            "speedup": speedups,
        },
        index=labels,
    )
    print("\nCompression-format comparison (GB/s):")
    print(summary)

    palette = barColors()
    oldColor = palette["old"]
    newColor = palette["new"]
    baselineColor = palette["baseline"]

    fig = plt.figure(figsize=(7.5, 5.7))
    ax = fig.add_subplot(
        111,
        xlabel="Decompression Bandwidth / (GB/s)",
        ylabel="Compression Tool → Decompression Tool",
    )
    plotPairedHorizontalBars(
        ax,
        labels,
        oldValues,
        oldErrors,
        newValues,
        newErrors,
        oldColor,
        newColor,
        logX,
        speedups=speedups,
        oldDistributions=oldDistributions,
        newDistributions=newDistributions,
        baselineValues=baselineValues,
        baselineErrors=baselineErrors,
        baselineDistributions=baselineDistributions,
        baselineColor=baselineColor,
        dark=dark,
    )

    previousP = None
    for index, parallelization in enumerate(keptParallelizations):
        if previousP is not None and parallelization != previousP:
            ax.axhline(index - 0.5, color=separatorColor(dark), linewidth=1.0)
        previousP = parallelization

    legendItems = [
        Patch(color=oldColor, label=OLD_VERSION_NAME),
        Patch(color=newColor, label=NEW_VERSION_NAME),
        Patch(color=baselineColor, label="baseline tool"),
    ]
    ax.legend(handles=legendItems, loc="upper right", fontsize=9)
    fig.suptitle(
        "Compression-Format Comparison, Silesia (Repeated 2 × Parallelization)",
        fontsize=13,
    )
    fig.tight_layout(pad=0.7)
    saveBarFigure(fig, outputDir, "rapidgzip-version-comparison-compression-formats")
    plt.close(fig)


def main():
    global OUTPUT_SUFFIX

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--benchmarks-dir",
        type=Path,
        default=DEFAULT_BENCHMARKS_DIR,
        help="Directory containing the benchmark result directories",
    )
    parser.add_argument(
        "--output-dir",
        type=Path,
        default=Path("."),
        help="Directory to write plots into",
    )
    parser.add_argument(
        "--log-x",
        action="store_true",
        default=True,
        help="Use a logarithmic bandwidth axis for the bar charts (default)",
    )
    parser.add_argument(
        "--linear-x",
        dest="log_x",
        action="store_false",
        help="Use a linear bandwidth axis for the bar charts",
    )
    parser.add_argument("--dark", action="store_true", help="Generate dark-mode plots")
    parser.add_argument("--show", action="store_true", help="Show created figures")
    args = parser.parse_args()

    OUTPUT_SUFFIX = "-dark" if args.dark else ""
    applyTheme(args.dark)
    args.output_dir.mkdir(parents=True, exist_ok=True)

    plotScalingComparison(args.benchmarks_dir, args.output_dir, args.dark)
    plotParallelEfficiencyComparison(args.benchmarks_dir, args.output_dir, args.dark)
    plotChunkSizeComparison(args.benchmarks_dir, args.output_dir, args.dark)
    plotCompressionLevelsComparison(args.benchmarks_dir, args.output_dir, args.log_x, args.dark)
    plotCompressionFormatsComparison(args.benchmarks_dir, args.output_dir, args.log_x, args.dark)

    if args.show:
        plt.show()


if __name__ == "__main__":
    main()

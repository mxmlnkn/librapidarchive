# Chunk-Spacing Sweep

## Usage

Build `rapidgzip`, then:

```bash
# fixed-spacing sweep (adaptive schedule disabled by uint64 max)
python3 results/benchmarks/chunk-spacing/benchmark_chunk_spacing.py \
  --dataset CTU-13=../test-files/CTU-13-Dataset.tar.gz \
  --spacings 8,16,32,64,128,256,512,1024,2048,4096,8192 \
  --parallelizations 2,4,8,12 --reps 2 --warmup 1 \
  --output-csv results/benchmarks/chunk-spacing/data/real-off-2026-12-13-ctu.csv

# throughput and peak-RSS curves
python3 results/benchmarks/chunk-spacing/fit_chunk_spacing.py \
  --csv results/benchmarks/chunk-spacing/data/real-off-2026-12-13-*.csv \
  --out-dir results/benchmarks/chunk-spacing/plots --prefix real-off-2026-12-13

# synthetic matrices, peak matrix and ratio fits
python3 results/benchmarks/chunk-spacing/plot_spacing_matrix.py \
  --csv results/benchmarks/chunk-spacing/data/synth-2026-12-13.csv \
  --out-dir results/benchmarks/chunk-spacing/plots --peak-matrix
```

Synthetic corpora can be generated with `generate_synthetic_corpus.py`. Its `m<match>p<prob>`
naming is understood by `plot_spacing_matrix.py`, which draws per-`P` matrices, a peak-spacing
matrix and per-marker ratio fits.

## Effective spacing and chunk counts

`ParallelGzipReader` reduces the chunk size when `P * requestedSpacing > compressedSize` (minimum
512 KiB). Every row therefore stores `effective_spacing_kib`, computed with the reader's exact
arithmetic, plus:

* `effective_chunks` = `compressedBytes / (effectiveSpacing * 1024)` (theoretical);
* `decoded_chunks` (practical, from the verbose `Decoded chunks` stat where available);
* `early_stops` (practical, from `Chunks exceeding max. compression ratio`).

`--min-chunks-per-p` (default 2) warns below that multiple of `P`; `--skip-low-chunks` omits such
cells entirely. The analysis uses only cells with at least `2*P` effective chunks and never plots a
capped spacing, so the right tail is not a file-size artifact.

# All-smart-features-off chunk-spacing sweep (2026-12-13)

Host: Ryzen 9 3900X (24 hardware threads, 94 GiB RAM), ISA-L build. The adaptive chunk-spacing
schedule is disabled with `--max-decompressed-chunk-size 18446744073709551615`. `--chunk-size` is
therefore the measured encoded spacing. Two repetitions are used, with the median plotted. One
warm-up run per `(dataset, P)` is discarded.

Every row stores `effective_spacing_kib` and `effective_chunks = compressed / effective_spacing`.
The minimum was kept well above `2*P`.

## Datasets

| dataset | compressed | decoded | ratio | min effective chunks | worst cell |
|---|---:|---:|---:|---:|---|
| FASTQ-40x      | 3.88 GB | 14.5 GB |  3.73 |  58 | P=12,  64 MiB |
| Silesia-25GiB | 27.3 GB | 84.8 GB |  3.11 | 203 | P=12, 128 MiB |
| CTU-13        | 2.42 GB | 76.1 GB | 31.45 | 302 | P=12,   8 MiB |
| random-base64 | 2.6 GB  | 3.35 GB |  1.29 |  41 | P=12,  64 MiB |

The corpora live under `test-files/chunk-spacing/` (git-ignored) or at the paths passed with
`--dataset`. The Silesia file is `silesia-4x-x5.tar.gz`, 25.4 GiB compressed and 79 GiB decoded.
It is 5x the 5.08 GiB `silesia-4x.tar.gz`, which is 4x the ~1.27 GiB `silesia-20x.tar.gz`; if that
file is 20 copies, this is ~400x the base corpus, so the dataset label is the compressed size.

## Method

`--parallelizations 2,4,8,12 --reps 2 --warmup 1`. Spacing grids:

* FASTQ: `128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536` KiB.
* Silesia: `256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536, 131072` KiB.
* CTU-13: `8, 16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192` KiB.
* random-base64: `128 ... 65536` KiB.

The grids extend far enough past every measured peak that the optimum is interior, except that
CTU's peak at `P=8` is close to the 8 KiB reader floor (8 KiB itself is already 26 % slower than
16 KiB). CSVs: `data/real-off-2026-12-13-*.csv`.

## Results (median of two repetitions)

![Throughput vs effective spacing](plots/real-off-2026-12-13-throughput-vs-spacing-off.png)

`max` and `min` columns are the throughput at the largest and smallest requested spacing.

| dataset | ratio | P | peak KiB | peak GB/s | RSS@peak MiB | GB/s@max | GB/s@min |
|---|---:|---:|---:|---:|---:|---:|---:|
| CTU-13        | 31.45 |  2 |   512 | 2.741 | 325 | 1.613 | 1.726 |
| CTU-13        | 31.45 |  4 |    32 | 3.055 | 154 | 2.388 | 2.081 |
| CTU-13        | 31.45 |  8 |    32 | 2.763 | 343 | 2.742 | 2.326 |
| CTU-13        | 31.45 | 12 |    64 | 2.564 | 695 | 2.458 | 2.458 |
| FASTQ-40x      |  3.73 |  2 |  1024 | 1.030 | 36 | 0.784 | 0.765 |
| FASTQ-40x      |  3.73 |  4 |  2048 | 1.501 | 138 | 1.149 | 1.149 |
| FASTQ-40x      |  3.73 |  8 |  2048 | 2.309 | 251 | 1.748 | 1.789 |
| FASTQ-40x      |  3.73 | 12 |  1024 | 2.856 | 329 | 2.037 | 2.337 |
| Silesia-25GiB |  3.11 |  2 | 16384 | 1.227 | 245 | 1.034 | 0.760 |
| Silesia-25GiB |  3.11 |  4 | 16384 | 2.232 | 441 | 1.965 | 1.185 |
| Silesia-25GiB |  3.11 |  8 | 16384 | 3.936 | 838 | 3.622 | 1.910 |
| Silesia-25GiB |  3.11 | 12 | 32768 | 5.228 | 1609 | 4.922 | 2.477 |
| random-base64 |  1.29 |  2 | 32768 | 0.739 | 174 | 0.711 | 0.281 |
| random-base64 |  1.29 |  4 | 16384 | 1.407 | 184 | 1.321 | 0.442 |
| random-base64 |  1.29 |  8 | 16384 | 2.553 | 294 | 2.345 | 0.787 |
| random-base64 |  1.29 | 12 |  8192 | 3.370 | 325 | 2.972 | 1.045 |

## Findings

The verbose statistics log `Decoded chunks` and `Chunks exceeding max. compression ratio` (the
preemptive-stop count). With `--max-decompressed-chunk-size` at the uint64 maximum the CTU
preemptive-stop count is 0, so the CTU sweep measures the fixed-spacing behavior without the
early-stop feature.

* **Every real peak is interior:** FASTQ peaks at 1-2 MiB, Silesia at 16-32 MiB, random-base64 at
  8-32 MiB, and CTU at 16-512 KiB. The right side of each curve falls by 15-45 %, so these are not
  file-size or requested-spacing caps.
* **FASTQ and Silesia do not want 64-256 MiB chunks.** Both peak around 1-32 MiB and lose
  throughput at 64-128 MiB.
* **CTU prefers very small chunks.** The measured optimum is 512 -> 32 -> 32 -> 64 KiB for
  P=2,4,8,12. The curve is flat within ~5 % over 32-512 KiB at P=8, and the large-spacing tail is
  noisy (8 MiB recovers to within 1 % of the peak at P=8), so treat the exact minimum as soft.
  Below the peak, 8 KiB at P=8 is 15 % slower than 16 KiB, so the 8 KiB reader floor is not the
  answer. The whole low-spacing plateau has a low RSS (154-695 MiB).
* **Low-ratio data still prefers larger chunks as P grows, but the growth is modest.** Silesia's
  peak moves 16 -> 32 MiB from P=4 to P=12; random-base64's moves down from 32 MiB at P=2 to
  8-16 MiB at P>=4. There is no single `P^0` or `P^2` law; the optimum is data- and P-dependent.
* **Peak RSS at the optimum is modest** (36-472 MiB for CTU/FASTQ/base64, up to 1.6 GiB for
  Silesia at P=12). The large RSS in the static sweep only appears far to the right of the peak,
  where throughput is already falling.

## Synthetic sweep

The synthetic corpora use 14 match lengths (ratios 2.2-42.1) and six marker probabilities
(`0, 0.25, 0.5, 0.9, 0.99, 1.0`). Cells below `2*P` effective chunks are omitted. Peak spacing
follows `peak_spacing ~ ratio^b`; the measured slopes are:

| P | p=0 | p=0.25 | p=0.5 | p=0.9 | p=0.99 | p=1.0 |
|---:|---:|---:|---:|---:|---:|---:|
|  2 | -1.52 | -1.37 | -1.32 | -1.41 | -1.97 | -1.67 |
|  4 | -1.55 | -1.33 | -1.45 | -1.19 | -1.50 | -1.64 |
|  8 | -1.41 | -1.06 | -1.37 | -1.49 | -1.72 | -1.42 |
| 12 | -1.51 | -1.76 | -1.46 | -2.17 | -1.34 | -1.21 |

Peaks that reach the largest valid spacing are excluded from the fits and drawn as open circles in
`plots/synth-P{P}-ratio-fit.pdf`. The per-`P` matrices are `plots/synth-P{P}-throughput-matrix.pdf`
and `plots/synth-P{P}-rss-matrix.pdf`; the peak-spacing matrix is
`plots/synth-P{P}-peak-spacing-matrix.pdf`.

[Plots (PDF)](plots/)

## Reproduction

```bash
python3 results/benchmarks/chunk-spacing/benchmark_chunk_spacing.py \
  --binary build/src/tools/rapidgzip \
  --dataset FASTQ-40x=test-files/chunk-spacing/fastq-40x.fastq.gz \
  --spacings 128,256,512,1024,2048,4096,8192,16384,32768,65536 \
  --parallelizations 2,4,8,12 --reps 2 --warmup 1 --min-chunks-per-p 2 \
  --output-csv results/benchmarks/chunk-spacing/data/real-off-2026-12-13-fastq.csv

python3 results/benchmarks/chunk-spacing/fit_chunk_spacing.py \
  --csv results/benchmarks/chunk-spacing/data/real-off-2026-12-13-*.csv \
  --out-dir results/benchmarks/chunk-spacing/plots --prefix real-off-2026-12-13
```

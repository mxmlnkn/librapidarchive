#!/usr/bin/env bash
set -euo pipefail

cd -- "$( dirname -- "${BASH_SOURCE[0]}" )"
( cd plots && DISPLAY= python3 ../../../plotBenchmarks2023.py ../data )
python3 ../../plotBenchmarks2026Comparison.py --output-dir plots
python3 ../../plotBenchmarksPerCommitRapidgzip.py . --output-dir plots

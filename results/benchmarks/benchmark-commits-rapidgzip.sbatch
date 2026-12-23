#!/bin/bash
#SBATCH -A zihforschung
#SBATCH --partition=romeo
#SBATCH --exclusive
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=128
#SBATCH --time=12:00:00
#SBATCH --mem=480G
#SBATCH --output=%x-%j.out
#SBATCH --error=%x-%j.err

# Benchmark rapidgzip no-index decoding at P=128 over a configurable list of commits.
#
# Default commit list: results/benchmarks/rapidgzip-commit-benchmark-commits.txt
# Override list:       RAPIDGZIP_COMMIT_LIST=/path/to/list.sbatch ...
# Add bisection commits by appending their hashes or tags to the list file.

if ! command -v module >/dev/null 2>&1; then
    source /etc/profile.d/modules.sh
fi

module --force purge
module load release/2026
module load GCC/14.2.0 CMake/3.31.3 Ninja/1.12.1
module load NASM/2.16.03 2>/dev/null ||
    module load NASM/2.16.01 2>/dev/null ||
    module load NASM 2>/dev/null || true
module list

parallelization=${PARALLELIZATION:-128}
repetitions=${REPETITIONS:-5}
buildJobs=${BUILD_JOBS:-64}
submitDir=${SLURM_SUBMIT_DIR:-$( pwd )}
repoDir=$( git -C "$submitDir" rev-parse --show-toplevel 2>/dev/null || true )
if [[ -n "$repoDir" ]]; then
    scriptDir="$repoDir/results/benchmarks"
else
    scriptDir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
    repoDir=$(cd -- "$scriptDir/../.." && pwd)
fi
commitListFile=${RAPIDGZIP_COMMIT_LIST:-"$scriptDir/rapidgzip-commit-benchmark-commits.txt"}

if [[ ! -f "$commitListFile" ]]; then
    echo "Commit list not found: $commitListFile" >&2
    exit 1
fi
mapfile -t commits < <(sed -e 's/#.*//' -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' -e '/^$/d' "$commitListFile")

localRoot="/tmp/rapidgzip-commit-bench-$SLURM_JOB_ID"
mkdir -p -- "$localRoot"
sourceDir="$localRoot/source"
buildDir="$localRoot/build"
workdir=$( ws_allocate -F horse -n "rapidgzip-commit-bench-$SLURM_JOB_ID" -d 1 2>&1 |
                   sed -n '/^\// { p; q; }' ) || true
if [[ -z "$workdir" || ! -d "$workdir" ]]; then
    workdir="$localRoot/results"
    mkdir -p -- "$workdir"
    echo "Warning: workspace allocation failed, keeping results in $workdir" >&2
fi
cd -- "$workdir" || exit 1
echo "Results workdir: $workdir"
echo "Local build root: $localRoot"

stageRoot=${STAGE_ROOT:-/dev/shm}
stageDir=$( mktemp -d -p "$stageRoot" "rapidgzip-commit-bench-${SLURM_JOB_ID}-XXXXXX" ) || exit 1
cleanup() {
    if [[ "${KEEP_STAGED_DATA:-0}" != 1 ]]; then
        rm -rf -- "$stageDir" "$localRoot"
    fi
}
trap cleanup EXIT
echo "Stage directory: $stageDir"

# Stage GCC runtime libraries for the built rapidgzip binaries.
runtimeLibDir="$stageDir/lib"
mkdir -p -- "$runtimeLibDir"
if command -v g++ >/dev/null 2>&1; then
    gccLibstdcxx=$( g++ -print-file-name=libstdc++.so.6 )
    if [[ -f "$gccLibstdcxx" ]]; then
        gccLibdir=$( dirname -- "$gccLibstdcxx" )
        for libPattern in 'libstdc++.so.6*' 'libgcc_s.so.1*' 'libatomic.so.1*'; do
            for lib in "$gccLibdir"/$libPattern; do
                [[ -e "$lib" || -L "$lib" ]] || continue
                cp -a -- "$lib" "$runtimeLibDir/" || true
            done
        done
        export LD_LIBRARY_PATH="$runtimeLibDir:${LD_LIBRARY_PATH:-}"
        export LD_PRELOAD="$runtimeLibDir/$( basename -- "$gccLibstdcxx" )${LD_PRELOAD:+:$LD_PRELOAD}"
    fi
fi

# Clone the full repository and make sure tags/commits are available.
if [[ -n "${RAPIDGZIP_REMOTE:-}" ]]; then
    remote=$RAPIDGZIP_REMOTE
elif [[ -d "$repoDir/.git" ]]; then
    remote=$repoDir
else
    remote='https://github.com/mxmlnkn/librapidarchive.git'
fi
echo "Cloning source from $remote"
git clone "$remote" "$sourceDir"
git -C "$sourceDir" fetch --tags 'https://github.com/mxmlnkn/librapidarchive.git' 2>/dev/null || true

# Prepare the FASTQ workload used for the scaling comparison:
# two uncompressed FASTQ copies repeated parallelization times, compressed with pigz.
fastqRelativePath='vol1/fastq/SRR224/085/SRR22403185/SRR22403185_2.fastq.gz'
fastqUrls=(
    "https://ftp.sra.ebi.ac.uk/${fastqRelativePath}"
    "http://ftp.sra.ebi.ac.uk/${fastqRelativePath}"
)
fastqGz=${FASTQ_GZ:-"$sourceDir/SRR22403185_2.fastq.gz"}
fastqTmp="$fastqGz.tmp"
if [[ ! -s "$fastqGz" ]] || ! gzip -t "$fastqGz" 2>/dev/null; then
    if [[ -n "${FASTQ_GZ:-}" ]]; then
        echo "FASTQ_GZ does not point to a valid gzip file: $FASTQ_GZ" >&2
        exit 1
    fi
    rm -f -- "$fastqGz" "$fastqTmp"
    downloadOk=0
    for fastqUrl in "${fastqUrls[@]}"; do
        if curl -L --fail --retry 10 --retry-delay 5 --retry-all-errors --retry-connrefused \
            -o "$fastqTmp" "$fastqUrl" && gzip -t "$fastqTmp" 2>/dev/null; then
            mv -- "$fastqTmp" "$fastqGz"
            downloadOk=1
            break
        fi
        rm -f -- "$fastqTmp"
    done
    if [[ $downloadOk -ne 1 ]]; then
        echo "Failed to download a valid FASTQ archive from ${fastqUrls[*]}" >&2
        exit 1
    fi
fi
# Decompress one copy into /dev/shm, then repeat its raw data in the compressor pipeline.
fastqRaw="$stageDir/fastq-raw"
gzip -dc "$fastqGz" > "$fastqRaw" || exit 1
fastqFile="$stageDir/fastq-${parallelization}x.gz"
echo "[$( date --iso-8601=seconds )] Creating FASTQ workload ($parallelization copies)..."
for (( i = 0; i < parallelization; ++i )); do
    cat "$fastqRaw" "$fastqRaw"
done | pigz --blocksize $(( parallelization * 4 * 1024 )) > "$fastqFile" || exit 1
rm -f -- "$fastqRaw"
ls -lh "$fastqFile"

resultsFile="$workdir/result-commits-fastq-P${parallelization}.dat"
metadataFile="$workdir/result-commits-fastq-P${parallelization}-metadata.tsv"
failureFile="$workdir/failed-commits.tsv"
: > "$resultsFile"
printf 'commit\tdate\tsubject\tstatus\ttool\n' > "$metadataFile"
: > "$failureFile"

parseRuntime() {
    awk '
        /real/ {
            line = $0
            sub(/.*real[[:space:]]*/, "", line)
            seconds = 0
            if (match(line, /[0-9]+h/)) {
                seconds += substr(line, RSTART, RLENGTH - 1) * 3600
                line = substr(line, RSTART + RLENGTH)
            }
            if (match(line, /[0-9]+m/)) {
                seconds += substr(line, RSTART, RLENGTH - 1) * 60
                line = substr(line, RSTART + RLENGTH)
            }
            if (match(line, /[0-9.]+s/)) {
                seconds += substr(line, RSTART, RLENGTH - 1)
            }
            printf "%.3f\n", seconds
            exit
        }'
}

for requestedCommit in "${commits[@]}"; do
    echo
    echo "[$( date --iso-8601=seconds )] ===== $requestedCommit ====="
    if ! git -C "$sourceDir" checkout -f "$requestedCommit" 2>&1; then
        echo -e "$requestedCommit\tcheckout failed\t" >> "$failureFile"
        continue
    fi
    resolvedCommit=$( git -C "$sourceDir" rev-parse HEAD )
    commitDate=$( git -C "$sourceDir" show -s --format=%cs HEAD )
    commitSubject=$( git -C "$sourceDir" show -s --format=%s HEAD )
    echo "Resolved to $resolvedCommit: $commitSubject"

    if ! git -C "$sourceDir" submodule update --init --recursive >/dev/null 2>&1; then
        echo "Submodule update failed; retrying without bzip2-tests"
        while read -r submodulePath; do
            [[ "$submodulePath" == *bzip2-tests* ]] && continue
            git -C "$sourceDir" submodule update --init --recursive -- "$submodulePath" >/dev/null 2>&1 || true
        done < <( git -C "$sourceDir" config -f "$sourceDir/.gitmodules" --get-regexp 'submodule\..*\.path' 2>/dev/null | awk '{print $2}' )
    fi

    # Old tags before LIBRAPIDARCHIVE_ENABLE_PIE existed hardcode PIE flags in CMakeLists.txt.
    if ! grep -q 'LIBRAPIDARCHIVE_ENABLE_PIE' "$sourceDir/CMakeLists.txt" &&
       grep -q -- '-Wl,-pie' "$sourceDir/CMakeLists.txt"; then
        sed -i -e 's/-fpie/-fno-pie/g' -e 's/-Wl,-pie,/-Wl,/g' "$sourceDir/CMakeLists.txt"
    fi

    rm -rf -- "$buildDir"
    unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH
    configureLog="$stageDir/configure-${resolvedCommit}.log"
    buildLog="$stageDir/build-${resolvedCommit}.log"

    configureStatus=0
    # Old cxxopts versions miss <cstdint>, which GCC 14 no longer includes transitively.
    cmake -S "$sourceDir" -B "$buildDir" -GNinja \
        -DCMAKE_BUILD_TYPE=Release \
        -DLIBRAPIDARCHIVE_BUILD_TESTS=OFF \
        -DLIBRAPIDARCHIVE_BUILD_BENCHMARKS=OFF \
        -DLIBRAPIDARCHIVE_BUILD_TOOLS=ON \
        -DLIBRAPIDARCHIVE_ENABLE_PIE=OFF \
        -DLIBRAPIDARCHIVE_WITH_ISAL=ON \
        -DWITH_ISAL=ON \
        -DWITH_RPMALLOC=ON \
        -DUSE_SYSTEM_ZLIB=OFF \
        -DCMAKE_C_FLAGS_RELEASE="-O3 -DNDEBUG -march=native" \
        -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -march=native -include cstdint -fno-pie" \
        -DCMAKE_EXE_LINKER_FLAGS="-Wl,-no-pie" \
        > "$configureLog" 2>&1 || configureStatus=$?
    if [[ $configureStatus -ne 0 ]]; then
        echo "CMAKE CONFIGURE FAILED"
        tail -40 "$configureLog"
        echo -e "$requestedCommit\t$commitDate\t$commitSubject\tconfigure failed\t" >> "$metadataFile"
        echo -e "$requestedCommit\tconfigure failed" >> "$failureFile"
        continue
    fi

    buildTarget=rapidgzip
    if [[ ! -e "$sourceDir/src/tools/rapidgzip.cpp" && -e "$sourceDir/src/tools/pragzip.cpp" ]]; then
        buildTarget=pragzip
    fi
    if ! cmake --build "$buildDir" --target "$buildTarget" --parallel "$buildJobs" > "$buildLog" 2>&1; then
        if [[ "$buildTarget" == "rapidgzip" ]] && cmake --build "$buildDir" --target pragzip --parallel "$buildJobs" >> "$buildLog" 2>&1; then
            buildTarget=pragzip
        else
            echo "BUILD FAILED"
            tail -40 "$buildLog"
            echo -e "$requestedCommit\t$commitDate\t$commitSubject\tbuild failed\t" >> "$metadataFile"
            echo -e "$requestedCommit\tbuild failed" >> "$failureFile"
            continue
        fi
    fi

    tool="$buildDir/src/tools/$buildTarget"
    if [[ ! -x "$tool" ]]; then
        echo "Tool binary missing: $tool"
        echo -e "$requestedCommit\t$commitDate\t$commitSubject\tmissing binary\t" >> "$metadataFile"
        echo -e "$requestedCommit\tmissing binary" >> "$failureFile"
        continue
    fi

    echo "Benchmarking $tool at P=$parallelization..."
    runtimes=()
    failed=0
    for (( rep = 0; rep < repetitions; ++rep )); do
        timeLog="$stageDir/time-${resolvedCommit}.log"
        ( time taskset --cpu-list "0-$(( parallelization - 1 ))" \
            "$tool" -P "$parallelization" -d -o /dev/null "$fastqFile" > /dev/null ) \
            > "$timeLog" 2>&1
        errorCode=$?
        runtime=$( parseRuntime < "$timeLog" )
        # rapidgzip v0.15.0 fails when /dev/null is passed as a regular output file
        # because it tries to query its file size. Retry those versions via stdout.
        if [[ -z "$runtime" || $errorCode -ne 0 ]]; then
            ( time taskset --cpu-list "0-$(( parallelization - 1 ))" \
                "$tool" -P "$parallelization" -d -c "$fastqFile" > /dev/null ) \
                > "$timeLog" 2>&1
            errorCode=$?
            runtime=$( parseRuntime < "$timeLog" )
        fi
        if [[ -z "$runtime" || $errorCode -ne 0 ]]; then
            echo "Benchmark failed with error code $errorCode, runtime '$runtime'"
            tail -5 "$timeLog"
            failed=1
            break
        fi
        runtimes+=( "$runtime" )
    done
    if [[ $failed -eq 1 ]]; then
        echo -e "$requestedCommit\t$commitDate\t$commitSubject\tbenchmark failed\t$tool" >> "$metadataFile"
        echo -e "$requestedCommit\tbenchmark failed" >> "$failureFile"
        continue
    fi

    printf '%s' "$resolvedCommit" >> "$resultsFile"
    for runtime in "${runtimes[@]}"; do
        printf ' %s' "$runtime" >> "$resultsFile"
    done
    echo >> "$resultsFile"
    echo -e "$resolvedCommit\t$commitDate\t$commitSubject\tok\t$tool" >> "$metadataFile"
    echo "[$( date --iso-8601=seconds )] $resolvedCommit: ${runtimes[*]}"

    # Keep the node-local build small by deleting the build tree after each commit.
    rm -rf -- "$buildDir"
done

echo
echo "[$( date --iso-8601=seconds )] Finished commit benchmark."
echo "Results: $resultsFile"
echo "Metadata: $metadataFile"
echo "Failures: $failureFile"
echo "Workdir: $workdir"

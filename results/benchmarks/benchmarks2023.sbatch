#!/bin/bash
#SBATCH -A zihforschung
#SBATCH --partition=romeo
#SBATCH --exclusive
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=128
#SBATCH --time=16:00:00
#SBATCH --mem=480G
#SBATCH --output=%x-%j.out
#SBATCH --error=%x-%j.err

if ! command -v module >/dev/null 2>&1; then
    source /etc/profile.d/modules.sh
fi

module --force purge
module load release/2026
module load GCC/14.2.0 CMake/3.31.3 Ninja/1.12.1
# ISA-L needs NASM. Fall back to an ISA-L-off build when no module is available.
module load NASM/2.16.03 2>/dev/null ||
    module load NASM/2.16.01 2>/dev/null ||
    module load NASM 2>/dev/null || true
for buildModule in Autoconf Automake Libtool; do
    module load "$buildModule" 2>/dev/null || true
done
for hardwareModule in numactl/2.0.19 hwloc/2.11.2; do
    module load "$hardwareModule" 2>/dev/null ||
        echo "Module $hardwareModule unavailable; hardware metadata will use /proc and sysfs" >&2
done
module list


buildJobs=${BUILD_JOBS:-16}
function m()
{
    if [[ -f Makefile ]]; then
        make -j "$buildJobs" "$@"
    elif [[ -f CMakeCache.txt ]]; then
        cmake --build . --parallel "$buildJobs" -- "$@"
    else
        echo "No Makefile or CMakeCache.txt in $PWD" >&2
        return 1
    fi
}

function parseRuntime()
{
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


workspaceName=${WORKSPACE_NAME:-rapidgzip-bench-$SLURM_JOB_ID}
if [[ -n "${BENCH_WS:-}" ]]; then
    workdir="$BENCH_WS/job-$SLURM_JOB_ID"
    mkdir -p -- "$workdir" || exit 1
else
    workspaceOutput=$( ws_allocate -F horse -n "$workspaceName" -d 1 2>&1 ) || true
    workspace=$( printf '%s\n' "$workspaceOutput" | sed -n '/^\// { p; q; }' )
    if [[ -z "$workspace" || ! -d "$workspace" ]]; then
        printf '%s\n' "$workspaceOutput" >&2
        echo "Failed to allocate workspace $workspaceName on horse" >&2
        exit 1
    fi
    workdir="$workspace"
fi
cd -- "$workdir" || exit 1
echo "Workdir: $workdir"

stageRoot=${STAGE_ROOT:-/dev/shm}
if [[ ! -d "$stageRoot" ]]; then
    echo "Stage root $stageRoot does not exist; set STAGE_ROOT." >&2
    exit 1
fi
shmDir=$( mktemp -d -p "$stageRoot" "rapidgzip-bench-${SLURM_JOB_ID}-XXXXXX" ) || exit 1
installPath="$shmDir/tools"
cleanupStage() {
    if [[ -n "${shmDir:-}" && "${KEEP_STAGED_DATA:-0}" != 1 ]]; then
        rm -rf -- "$shmDir"
    fi
}
trap cleanupStage EXIT
echo "Stage directory: $shmDir"

# Stage the GCC runtime libraries in node-local memory to avoid shared-filesystem stalls on exec.
runtimeLibDir="$shmDir/lib"
mkdir -p "$runtimeLibDir"
if command -v g++ >/dev/null 2>&1; then
    gccLibstdcxx=$( g++ -print-file-name=libstdc++.so.6 )
    if [[ -f "$gccLibstdcxx" ]]; then
        gccLibdir=$( dirname -- "$gccLibstdcxx" )
        for libPattern in 'libstdc++.so.6*' 'libgcc_s.so.1*' 'libatomic.so.1*'; do
            for lib in "$gccLibdir"/$libPattern; do
                [[ -e "$lib" || -L "$lib" ]] || continue
                cp -a -- "$lib" "$runtimeLibDir/" ||
                    echo "Failed to stage $lib" >&2
            done
        done
        export LD_LIBRARY_PATH="$runtimeLibDir:${LD_LIBRARY_PATH:-}"
        export LD_PRELOAD="$runtimeLibDir/$( basename -- "$gccLibstdcxx" )${LD_PRELOAD:+:$LD_PRELOAD}"
    else
        echo "Could not locate GCC libstdc++.so.6; runtime libraries are not staged" >&2
    fi
fi


mkdir -p -- "$installPath"
cd -- "$installPath" || exit 1

rapidgzipCommit=${RAPIDGZIP_COMMIT:-rapidgzip-v0.17.0}
rapidgzipRemote=${RAPIDGZIP_REMOTE:-}
if [[ -z "$rapidgzipRemote" ]]; then
    for rapidgzipRemoteCandidate in "${HOME:-}/librapidarchive"; do
        if [[ -n "$rapidgzipRemoteCandidate" ]] &&
           git -C "$rapidgzipRemoteCandidate" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
            rapidgzipRemote=$(git -C "$rapidgzipRemoteCandidate" rev-parse --show-toplevel)
            break
        fi
    done
fi
rapidgzipRemote=${rapidgzipRemote:-https://github.com/mxmlnkn/librapidarchive.git}

# Install pigz
(
    set -euo pipefail
    git clone --depth 1 --branch "${PIGZ_VERSION:-v2.8}" 'https://github.com/madler/pigz.git'
    cd pigz
    m -B
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build pigz" >&2
    exit 1
fi

# Install pugz
(
    set -euo pipefail
    git clone 'https://github.com/mxmlnkn/pugz'
    cd pugz
    git fetch origin
    git reset --hard "${PUGZ_COMMIT:-e1b2b7f}"
    m -B
    'mv' gunzip pugz

    # Benchmark of pugz blockfinder
    size=$(( 2 * 1024 * 1024 ))
    fname='random-2MiB'
    head -c "$size" /dev/urandom > "$fname"
    g++ -lrt -march=native --std=c++17 -Wall -O3 -DNDEBUG -o blockfinder -I . -I common programs/blockfinder.cpp
    > pugz.log
    ./blockfinder "$fname" 100 2>&1 | tee -a pugz.log
    for (( i=0; i<100; ++i )); do
        ./blockfinder "$fname" 2>&1 | tee -a pugz.log
    done
    sed -n -E 's|.* in ([0-9.]+) s.*|'"$size "'\1|p' pugz.log > "$workdir/results-pugz-sync.dat"
    'rm' -f "$fname"
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build pugz" >&2
    exit 1
fi

# Install igzip
(
    set -euo pipefail
    git clone --depth 1 --branch "${ISAL_VERSION:-v2.32.1}" 'https://github.com/intel/isa-l'
    cd isa-l
    cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=OFF \
        -DISAL_BUILD_TESTS=OFF \
        -DISAL_BUILD_PERF_TESTS=OFF \
        -DISAL_BUILD_ISAL_SHIM=OFF \
        -DISAL_BUILD_IGZIP_CLI=ON
    cmake --build build --target igzip_cli --parallel "$buildJobs"
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build ISA-L" >&2
    exit 1
fi

# Install rapidgzip and the sequential benchmark
(
    set -euo pipefail
    git clone "$rapidgzipRemote" librapidarchive
    cd librapidarchive
    git fetch origin
    if ! git rev-parse --verify --quiet "${rapidgzipCommit}^{commit}" >/dev/null; then
        git fetch --tags 'https://github.com/mxmlnkn/librapidarchive.git'
    fi
    git checkout -f "$rapidgzipCommit"
    git submodule update --init --recursive

    mkdir -p build
    cd build
    rapidgzipIsal=ON
    if ! command -v nasm >/dev/null 2>&1; then
        rapidgzipIsal=OFF
    fi
    # The release/2026 zlib module exports zlib.h through CPATH, which shadows the vendored
    # zlib-ng header exposed with -isystem and hides ZLIBNG_VERSION.
    unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH
    cmake -GNinja .. \
        -DCMAKE_BUILD_TYPE=Release \
        -DLIBRAPIDARCHIVE_BUILD_TESTS=OFF \
        -DLIBRAPIDARCHIVE_BUILD_BENCHMARKS=ON \
        -DLIBRAPIDARCHIVE_BUILD_TOOLS=ON \
        -DLIBRAPIDARCHIVE_ENABLE_PIE=OFF \
        -DLIBRAPIDARCHIVE_WITH_ISAL="$rapidgzipIsal" \
        -DCMAKE_C_FLAGS_RELEASE="-O3 -DNDEBUG -march=native" \
        -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -march=native"
    ninja rapidgzip benchmarkSequential2023
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build rapidgzip" >&2
    exit 1
fi

export PATH="$installPath/pigz:$installPath/isa-l/build/programs:$installPath/pugz:$installPath/librapidarchive/build/src/tools:$PATH"

cd -- "$workdir" || exit 1

# Generic system information
(
    echo -e "\n=== hwloc-info ==="
    hwloc-info
    echo -e "\n=== hwloc-ls ==="
    hwloc-ls
    lstopoCommand=$( command -v lstopo-no-graphics || command -v lstopo || true )
    if [[ -n "$lstopoCommand" ]]; then
        "$lstopoCommand" -f --of xml "hwloc-$( hostname ).xml"
        "$lstopoCommand" -f --of svg "hwloc-$( hostname ).svg"
    else
        echo "lstopo not available" >&2
    fi
) || true


mkdir -p toolVersions
for tool in gzip pigz igzip gcc rapidgzip; do
    if command -v "$tool" >/dev/null 2>&1; then
        timeout 10s "$tool" --version 2>&1 | tee "toolVersions/$tool" || true
    else
        echo "$tool not found" >&2
    fi
done

download() {
    local url=$1
    local output=$2
    if command -v curl >/dev/null 2>&1; then
        curl -L --fail --retry 5 --retry-delay 5 --retry-all-errors -o "$output" "$url"
    else
        wget --tries=5 --waitretry=5 -O "$output" "$url"
    fi
}

silesia_zip_url='https://sun.aei.polsl.pl/~sdeor/corpus/silesia.zip'
silesia_tar_url='https://mirror.circlestorm.org/silesia.tar'
silesia_zip_md5='c240c17d6805fb8a0bde763f1b94cd99'
silesia_raw_size=211957760

function prepareSilesia()
{
    if [[ -f 'silesia.tar' && "$( stat -c%s 'silesia.tar' )" -eq "$silesia_raw_size" ]]; then
        return 0
    fi

    local zip_ok=0
    if [[ -f 'silesia.zip' ]] && [[ "$( md5sum 'silesia.zip' | cut -d' ' -f1 )" == "$silesia_zip_md5" ]]; then
        zip_ok=1
    else
        rm -f 'silesia.zip' 'silesia.zip.tmp'
        if download "$silesia_zip_url" 'silesia.zip.tmp' &&
           [[ "$( md5sum 'silesia.zip.tmp' | cut -d' ' -f1 )" == "$silesia_zip_md5" ]]; then
            mv 'silesia.zip.tmp' 'silesia.zip'
            zip_ok=1
        else
            rm -f 'silesia.zip.tmp' 'silesia.zip'
        fi
    fi

    if [[ "$zip_ok" == 1 ]]; then
        rm -rf 'silesia' 'silesia-extract'
        mkdir -p 'silesia-extract'
        if command -v unzip >/dev/null 2>&1; then
            unzip -q 'silesia.zip' -d 'silesia-extract'
        elif command -v python3 >/dev/null 2>&1; then
            python3 -m zipfile -e 'silesia.zip' 'silesia-extract'
        else
            echo "Neither unzip nor python3 is available to extract silesia.zip" >&2
            return 1
        fi
        if [[ -d 'silesia-extract/silesia' ]]; then
            mv 'silesia-extract/silesia' 'silesia'
            rm -rf 'silesia-extract'
        else
            mv 'silesia-extract' 'silesia'
        fi
        tar -cf 'silesia.tar' 'silesia'
        if [[ "$( stat -c%s 'silesia.tar' )" -ne "$silesia_raw_size" ]]; then
            echo "Silesia zip produced an unexpected tar size" >&2
            rm -f 'silesia.tar'
            zip_ok=0
        fi
    fi

    if [[ "$zip_ok" != 1 ]]; then
        echo "Silesia zip unavailable, trying $silesia_tar_url" >&2
        rm -f 'silesia.tar' 'silesia.tar.tmp'
        download "$silesia_tar_url" 'silesia.tar.tmp' || return 1
        if [[ "$( stat -c%s 'silesia.tar.tmp' )" -ne "$silesia_raw_size" ]]; then
            echo "Downloaded Silesia tar has an unexpected size" >&2
            rm -f 'silesia.tar.tmp'
            return 1
        fi
        mv 'silesia.tar.tmp' 'silesia.tar'
    fi
}


function benchmarkPugzSyncParallelDecompressionScaling()
{
    filePrefix=$1     # e.g., result-parallel-decompression-base64 or result-parallel-decompression-silesia
    inputFilePath=$2  # e.g., /dev/shm/base64-128MiB

    echo '# parallelization dataSize/B runtime/s compressedDataSize/B' > "$filePrefix-pugz-sync-dev-null.dat"

    for parallelization in 128 96 64 48 32 24 16 12 8 6 4 3 2 1; do
        fileSize=$(( parallelization * $( stat --format=%s -- "$inputFilePath" ) ))
        filePath="$shmDir/decompression-benchmark.gz"
        # Increase the block size because many smaller blocks trigger some kind of bug in pugz:
        # https://github.com/Piezoid/pugz/issues/13
        for (( i=0; i<parallelization; ++i )); do cat "$inputFilePath"; done |
            pigz --blocksize $(( parallelization * 4 * 1024 )) > "$filePath"
        compressedFileSize=$( stat --format=%s -- "$filePath" )

        # pugz synchronized output
        for (( i = 0; i < nRepetitions; ++i )); do
            tool="pugz -t $parallelization"
            runtime=$( ( time timeout 30s taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" > /dev/null ) 2>&1 |
                           parseRuntime )
            errorCode=$?
            if [[ $errorCode -eq 0 ]]; then
                echo "$parallelization $fileSize $runtime $compressedFileSize" |
                    tee -a "$filePrefix-pugz-sync-dev-null.dat"
            else
                echo "Encountered error code $errorCode when executing $tool"
            fi
        done
    done

    'rm' -- "$filePath"
}


function benchmarkParallelDecompressionScaling()
{
    filePrefix=$1  # e.g. result-parallel-decompression-base64 or result-parallel-decompression-silesia
    inputFilePath=$2  # e.g., /dev/shm/base64-512MiB

    #chunkSizes=( $(( 1 * 1024 )) $(( 2 * 1024 )) $(( 4 * 1024 )) $(( 8 * 1024 )) )
    chunkSizes=( $(( 4 * 1024 )) )
    for chunkSize in "${chunkSizes[@]}"; do
        echo '# parallelization dataSize/B runtime/s compressedDataSize/B' > "$filePrefix-pragzip-$(( chunkSize / 1024 ))-MiB-chunks-dev-null.dat"
    done
    echo '# parallelization dataSize/B runtime/s compressedDataSize/B' > "$filePrefix-pragzip-index-dev-null.dat"
    if [[ ! "$filePrefix" =~ silesia ]]; then
        echo '# parallelization dataSize/B runtime/s compressedDataSize/B' > "$filePrefix-pugz-dev-null.dat"
    fi

    for parallelization in 128 96 64 48 32 24 16 12 8 6 4 3 2 1; do
        if [[ $parallelization -gt $( nproc ) ]]; then
            continue
        fi

        fileSize=$(( parallelization * $( stat --format=%s -- "$inputFilePath" ) ))
        filePath="$shmDir/decompression-benchmark.gz"
        # Increase the block size because many smaller blocks trigger some kind of bug in pugz:
        # https://github.com/Piezoid/pugz/issues/13
        for (( i=0; i<parallelization; ++i )); do cat "$inputFilePath"; done |
            pigz --blocksize $(( parallelization * 4 * 1024 )) > "$filePath"
        compressedFileSize=$( stat --format=%s -- "$filePath" )

        # rapidgzip with index
        echo "Creating gzip index file using rapidgzip..."
        rapidgzip -P $( nproc ) -o '/dev/null' -f --export-index "${filePath}.gzindex" "$filePath"
        for (( i = 0; i < nRepetitions; ++i )); do
            tool="rapidgzip -d -P $parallelization -o /dev/null --import-index ${filePath}.gzindex"
            ( time taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" ) > "$shmDir/output.log" 2>&1
            errorCode=$?
            runtime=$( parseRuntime < "$shmDir/output.log" )
            if [[ -n "$runtime" && $errorCode -eq 0 ]]; then
                echo "$parallelization $fileSize $runtime $compressedFileSize" |
                    tee -a "$filePrefix-pragzip-index-dev-null.dat"
            else
                echo "Encountered error code $errorCode when executing $tool, runtime: $runtime"
                cat "$shmDir/output.log"
            fi
        done

        # rapidgzip
        for chunkSize in "${chunkSizes[@]}"; do
            echo "Benchmark rapidgzip with chunk size: $(( chunkSize / 1024 )) MiB"

            for (( i = 0; i < nRepetitions; ++i )); do
                tool="rapidgzip -d -P $parallelization -o /dev/null --chunk-size $chunkSize"
                ( time taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" ) > "$shmDir/output.log" 2>&1
                errorCode=$?
                runtime=$( parseRuntime < "$shmDir/output.log" )
                if [[ -n "$runtime" && $errorCode -eq 0 ]]; then
                    echo "$parallelization $fileSize $runtime $compressedFileSize" |
                        tee -a "$filePrefix-pragzip-$(( chunkSize / 1024 ))-MiB-chunks-dev-null.dat"
                else
                    echo "Encountered error code $errorCode when executing $tool, runtime: $runtime"
                fi
            done
        done

        # pugz unsynchronized output
        if [[ ! "$filePrefix" =~ silesia ]]; then
            echo "Benchmark pugz with unsynchronized output..."

            for (( i = 0; i < nRepetitions; ++i )); do
                tool="pugz -t $parallelization -u"
                runtime=$( ( time timeout 20s taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" > /dev/null ) 2>&1 |
                               parseRuntime )
                errorCode=$?
                if [[ $errorCode -eq 0 ]]; then
                    echo "$parallelization $fileSize $runtime $compressedFileSize" |
                        tee -a "$filePrefix-pugz-dev-null.dat"
                else
                    echo "Encountered error code $errorCode when executing $tool"
                fi
            done
        fi
    done

    'rm' -- "$filePath" "$shmDir/output.log"
}


function benchmarkLegacyGzipTools()
{
    filePrefix=$1  # e.g. result-decompression-base64 or result-decompression-silesia
    filePath=$2    # e.g. /dev/shm/base64.gz

    compressedFileSize=$( stat --format=%s -- "$filePath" )
    fileSize=$( igzip -c -d "$filePath" | wc -c )

    # Decompression bandwidth over thread count for legacy tools
    echo '# parallelization dataSize/B runtime/s compressedDataSize/B' > "$filePrefix-gzip-dev-null.dat"
    echo '# parallelization dataSize/B runtime/s compressedDataSize/B' > "$filePrefix-igzip-dev-null.dat"
    echo '# parallelization dataSize/B runtime/s compressedDataSize/B' > "$filePrefix-pigz-dev-null.dat"

    for parallelization in 1 2 3 4 6 8 12 16 24 32 48 64 96 128; do
        if [[ $parallelization -gt $( nproc ) ]]; then
            continue
        fi

        echo "Benchmark legacy gzip tools with parallelization: $parallelization"

        # gzip
        if [[ $parallelization -eq 1 ]]; then
            for (( i = 0; i < nRepetitions; ++i )); do
                tool="gzip -c -d"
                runtime=$( ( time taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" > /dev/null ) 2>&1 |
                               parseRuntime )
                echo "$parallelization $fileSize $runtime" | tee -a "$filePrefix-gzip-dev-null.dat"
            done
        fi

        # igzip
        if [[ $parallelization -le 2 ]]; then
            for (( i = 0; i < nRepetitions; ++i )); do
                tool="igzip -c -d -T $parallelization"
                runtime=$( ( time taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" > /dev/null ) 2>&1 |
                               parseRuntime )
                echo "$parallelization $fileSize $runtime" | tee -a "$filePrefix-igzip-dev-null.dat"
            done
        fi

        # pigz
        for (( i = 0; i < nRepetitions; ++i )); do
            tool="pigz -c -d -p $parallelization"
            runtime=$( ( time taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" > /dev/null ) 2>&1 |
                           parseRuntime )
            echo "$parallelization $fileSize $runtime" | tee -a "$filePrefix-pigz-dev-null.dat"
        done
    done
}

function benchmarkBase64()
{
    # /dev/urandom reading is 60 MB/s slow!
    # That's why we pregenerate 512 MiB of random data and then simply repeat that as needed.
    base64File512MiB="$shmDir/base64-512MiB"
    base64 /dev/urandom | head -c $(( 512 * 1024 * 1024 )) > "$base64File512MiB"
    base64File128MiB="$shmDir/base64-128MiB"
    base64 /dev/urandom | head -c $(( 128 * 1024 * 1024 )) > "$base64File128MiB"

    time benchmarkParallelDecompressionScaling 'result-parallel-decompression-base64' "$base64File512MiB"  # 60 min
    # 20 min
    time benchmarkPugzSyncParallelDecompressionScaling 'result-parallel-decompression-base64' "$base64File128MiB"

    filePath="$shmDir/base64.gz"
    for (( i=0; i<2; ++i )); do cat "$base64File512MiB"; done | pigz > "$filePath"
    time benchmarkLegacyGzipTools 'result-decompression-base64' "$filePath"  # 25 min
    'rm' -- "$filePath" "$base64File512MiB" "$base64File128MiB"
}


function benchmarkSilesia()
{
    prepareSilesia || return 1

    silesia2x="$shmDir/silesia-2x-203MiB"
    cat silesia.tar silesia.tar > "$silesia2x"

    # Decompression bandwidth over thread count (this takes ~80 min)
    time benchmarkParallelDecompressionScaling 'result-parallel-decompression-silesia' "$silesia2x"  # 35 min
    'rm' "$silesia2x"

    silesia5x="$shmDir/silesia-5x.gz"
    for (( i=0; i<5; ++i )); do cat 'silesia.tar'; done | pigz > "$silesia5x"
    time benchmarkLegacyGzipTools 'result-decompression-silesia' "$silesia5x"  # 20 min
    'rm' "$silesia5x"
}


function benchmarkFastq()
{
    # 92 MiB extracts to 345 MiB (~3.75x)
    url='https://ftp.sra.ebi.ac.uk/vol1/fastq/SRR224/085/SRR22403185/SRR22403185_2.fastq.gz'

    # 252 MiB extracts to 1300 MiB (~5.16x)
    # Too large, this benchmark not even counting Silesia and base64 take only just under 6h!
    #url='https://ftp.sra.ebi.ac.uk/vol1/fastq/SRR224/085/SRR22401085/SRR22401085_2.fastq.gz'

    fileName="${url##*/}"
    if [[ ! -s "$fileName" ]]; then
        rm -f "$fileName" "$fileName.tmp"
        download "$url" "$fileName.tmp" || return 1
        mv "$fileName.tmp" "$fileName"
    fi

    uncompressedFile="$shmDir/fastq"
    igzip -c -d "$fileName" > "$uncompressedFile"

    fastq2xFilePath="$shmDir/fastq2x"
    for (( i = 0; i < 2; ++i )); do cat "$uncompressedFile"; done > "$fastq2xFilePath"
    time benchmarkParallelDecompressionScaling 'result-parallel-decompression-fastq' "$fastq2xFilePath"  # ? min

    # ? min
    time benchmarkPugzSyncParallelDecompressionScaling 'result-parallel-decompression-fastq' "$uncompressedFile"

    for (( i=0; i<5; ++i )); do cat "$uncompressedFile"; done | pigz > "$fastq2xFilePath.pigz"
    time benchmarkLegacyGzipTools 'result-decompression-fastq' "$fastq2xFilePath.pigz"  # 25 min
    'rm' -- "$uncompressedFile" "$fastq2xFilePath" "$fastq2xFilePath.pigz"
}


function benchmarkChunks()
{
    # Benchmark over chunk size for one chosen parallelization
    parallelization=128


    echo "Benchmark chunk sizes for rapidgzip with Silesia..."

    prepareSilesia || return 1
    inputFilePath='silesia.tar'

    fileSize=$(( 2 * parallelization * $( stat --format=%s -- "$inputFilePath" ) ))
    filePath="$shmDir/silesia.tar.gz"

    # Increase the block size because many smaller blocks trigger some kind of bug in pugz:
    # https://github.com/Piezoid/pugz/issues/13
    for (( i=0; i<parallelization * 2; ++i )); do cat "$inputFilePath"; done |
        pigz --blocksize $(( parallelization * 4 * 1024 )) > "$filePath"

    echo "Benchmark chunk sizes for rapidgzip..."
    echo '# parallelization chunkSize/B dataSize/B runtime/s' > 'result-chunk-size-pragzip-silesia-dev-null.dat'
    for chunkSize in 128 256 512 $(( 1*1024 )) $(( 2*1024 )) $(( 4*1024 )) $(( 8*1024 )) $(( 16*1024 )) $(( 32*1024 )) \
                     $(( 64*1024 )) $(( 128*1024 )) $(( 256*1024 )) $(( 512*1024 )) $(( 1024*1024 )); do
        # rapidgzip
        for (( i = 0; i < nRepetitions; ++i )); do
            tool="rapidgzip -d -P $parallelization -o /dev/null --chunk-size $chunkSize"
            runtime=$( ( time taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" ) 2>&1 |
                           parseRuntime )
            errorCode=$?
            if [[ $errorCode -eq 0 ]]; then
                echo "$parallelization $(( chunkSize * 1024 )) $fileSize $runtime" | tee -a 'result-chunk-size-pragzip-silesia-dev-null.dat'
            else
                echo "Encountered error code $errorCode when executing $tool"
            fi
        done
    done

    'rm' -- "$filePath"



    echo "Benchmark chunk sizes for rapidgzip with Base64..."
    fileSize=$(( parallelization * 512 * 1024 * 1024 ))
    filePath="$shmDir/base64.gz"
    base64File512MiB="$shmDir/base64-512MiB"
    base64 /dev/urandom | head -c $(( 512 * 1024 * 1024 )) > "$base64File512MiB"

    # Increase the block size because many smaller blocks trigger some kind of bug in pugz:
    # https://github.com/Piezoid/pugz/issues/13
    for (( i=0; i<parallelization; ++i )); do cat "$base64File512MiB"; done |
        pigz --blocksize $(( parallelization * 4 * 1024 )) > "$filePath"

    echo '# parallelization chunkSize/B dataSize/B runtime/s' > 'result-chunk-size-pragzip-base64-dev-null.dat'
    for chunkSize in 128 256 512 $(( 1*1024 )) $(( 2*1024 )) $(( 4*1024 )) $(( 8*1024 )) $(( 16*1024 )) $(( 32*1024 )) \
                     $(( 64*1024 )) $(( 128*1024 )) $(( 256*1024 )) $(( 512*1024 )) $(( 1024*1024 )); do
        # rapidgzip
        for (( i = 0; i < nRepetitions; ++i )); do
            tool="rapidgzip -d -P $parallelization -o /dev/null --chunk-size $chunkSize"
            runtime=$( ( time taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" ) 2>&1 |
                           parseRuntime )
            errorCode=$?
            if [[ $errorCode -eq 0 ]]; then
                echo "$parallelization $(( chunkSize * 1024 )) $fileSize $runtime" | tee -a 'result-chunk-size-pragzip-base64-dev-null.dat'
            else
                echo "Encountered error code $errorCode when executing $tool"
            fi
        done
    done

    echo "Benchmark chunk sizes for pugz..."
    echo '# parallelization chunkSize/B dataSize/B runtime/s' > 'result-chunk-size-pugz-base64-dev-null.dat'
    # Smaller chunk sizes lead to errors and/or take too long to feasibly benchmark
    for chunkSize in $(( 4*1024 )) $(( 8*1024 )) $(( 16*1024 )) $(( 32*1024 )) $(( 64*1024 )) $(( 128*1024 )) \
                     $(( 256*1024 )) $(( 512*1024 )) $(( 1024*1024 )); do
        # pugz
        for (( i = 0; i < nRepetitions; ++i )); do
            tool="pugz -t $parallelization -l -s $chunkSize -u"
            runtime=$( ( time timeout 120s taskset --cpu-list 0-$(( parallelization - 1 )) $tool "$filePath" > /dev/null ) 2>&1 |
                           parseRuntime )
            errorCode=$?
            if [[ $errorCode -eq 0 ]]; then
                echo "$parallelization $(( chunkSize * 1024 )) $fileSize $runtime" | tee -a 'result-chunk-size-pugz-base64-dev-null.dat'
            else
                echo "Encountered error code $errorCode when executing $tool"
            fi
        done
    done

    'rm' -- "$filePath"
}



nRepetitions=20
set -o pipefail


time benchmarkSilesia  # 55 min
time benchmarkBase64   # 105 min (longer because pugz is also benchmarked)
time benchmarkFastq     # probably ~105 min (longer because pugz is also benchmarked)
time "$installPath/librapidarchive/build/src/benchmarks/benchmarkSequential2023"  # Benchmarks of components (this takes ~70 min)

benchmarkChunks


# Back all data up into a TAR archive

echo "[$( date --iso-8601=seconds )] Bundle benchmark results into a TAR..."


# Output log file might not be flushed but better than nothing. Should be copied manually anyway!
if command -v scontrol >/dev/null 2>&1; then
    for stream in StdErr StdOut; do
        logPath=$( scontrol show job "$SLURM_JOB_ID" | sed -n -E "s|.*${stream}=(.*)|\1|p" )
        if [[ -n "$logPath" && -f "$logPath" ]]; then
            cp -- "$logPath" ./
        fi
    done
fi
sacct --format=jobid,jobidraw,jobname,partition,maxvmsize,maxvmsizenode,maxvmsizetask,avevmsize,maxrss,maxrssnode,maxrsstask,averss,maxpages,maxpagesnode,maxpagestask,avepages,mincpu,mincpunode,mincputask,avecpu,ntasks,alloccpus,elapsed,state,exitcode,avecpufreq,reqcpufreqmin,reqcpufreqmax,reqcpufreqgov,reqmem,consumedenergy,maxdiskread,maxdiskreadnode,maxdiskreadtask,avediskread,maxdiskwrite,maxdiskwritenode,maxdiskwritetask,avediskwrite,reqtres,alloctres,tresusageinave,tresusageinmax,tresusageinmaxn,tresusageinmaxt,tresusageinmin,tresusageinminn,tresusageinmint,tresusageintot,tresusageoutmax,tresusageoutmaxn,tresusageoutmaxt,tresusageoutave,tresusageouttot,admincomment,allocnodes,associd,blockid,cluster,comment,constraints,consumedenergy,consumedenergyraw,cputime,cputimeraw,dbindex,derivedexitcode,elapsedraw,eligible,end,flags,gid,layout,maxpagestask,mcslabel,ncpus,nnodes,nodelist,priority,qos,qosraw,reason,reqcpufreq,reqcpus,reqnodes,reservation,reservationid,reserved,resvcpu,resvcpuraw,start,submit,suspended,systemcpu,systemcomment,timelimit,timelimitraw,totalcpu,tresusageinmaxnode,tresusageinmaxtask,tresusageinminnode,tresusageinmintask,tresusageoutmaxnode,tresusageoutmaxtask,tresusageoutmin,tresusageoutminnode,tresusageoutmintask,uid,usercpu,wckey,wckeyid -p -j "$SLURM_JOB_ID" > "sacct-$SLURM_JOB_ID.log" || true


archiveName="rapidgzip-comparison-benchmarks-$( date +%Y-%m-%dT%H-%M-%S ).tar.bz2"
archiveTemp="/tmp/$archiveName"
workdirParent=$( dirname -- "$workdir" )
tar -cj --transform="s|^${workdirParent#/}/||" -f "$archiveTemp" "$workdir" &&
    mv -- "$archiveTemp" "$workdir/$archiveName"

echo "[$( date --iso-8601=seconds )] Done."

#!/bin/bash
#SBATCH -A zihforschung
#SBATCH --partition=romeo
#SBATCH --exclusive
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=128
#SBATCH --time=08:00:00
#SBATCH --mem=480G
#SBATCH --output=%x-%j.out
#SBATCH --error=%x-%j.err

if ! command -v module >/dev/null 2>&1; then
    source /etc/profile.d/modules.sh
fi

module --force purge
module load release/2026
module load GCC/14.2.0 CMake/3.31.3 Ninja/1.12.1
# ISA-L and the autotools-based compressors need NASM and the autotools.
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

echo "[$( date --iso-8601=seconds )] Begin installing tools to benchmark..."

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

function allocateWorkspace()
{
    local name=$1
    local output
    output=$( ws_allocate -F horse -n "$name" -d 1 2>&1 ) || true
    local path
    path=$( printf '%s\n' "$output" | sed -n '/^\// { p; q; }' )
    if [[ -z "$path" || ! -d "$path" ]]; then
        printf '%s\n' "$output" >&2
        echo "Failed to allocate workspace $name on horse" >&2
        return 1
    fi
    printf '%s\n' "$path"
}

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

workdirName=${WORKSPACE_NAME:-rapidgzip-compression-bench-$SLURM_JOB_ID}
if [[ -n "${BENCH_WS:-}" ]]; then
    workdir="$BENCH_WS/job-$SLURM_JOB_ID"
    mkdir -p -- "$workdir" || exit 1
else
    workdir=$( allocateWorkspace "$workdirName" ) || exit 1
fi
cd -- "$workdir" || exit 1
echo "Workdir: $workdir"

dataWorkspaceName=
if [[ -n "${DATA_WS:-}" ]]; then
    dataWorkspace=$DATA_WS
else
    dataWorkspaceName=${DATA_WORKSPACE_NAME:-rapidgzip-compression-data-$SLURM_JOB_ID}
    dataWorkspace=$( allocateWorkspace "$dataWorkspaceName" ) || exit 1
fi
echo "Data workspace: $dataWorkspace"

stageRoot=${STAGE_ROOT:-/dev/shm}
if [[ ! -d "$stageRoot" ]]; then
    echo "Stage root $stageRoot does not exist; set STAGE_ROOT." >&2
    exit 1
fi
shmDir=$( mktemp -d -p "$stageRoot" "rapidgzip-compression-${SLURM_JOB_ID}-XXXXXX" ) || exit 1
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

jobCommand=$( scontrol show job "$SLURM_JOB_ID" | sed -n -E 's|.*Command=(.*)|\1|p' )
if [[ -n "$jobCommand" && -f "$jobCommand" ]]; then
    cp -- "$jobCommand" ./
fi

mkdir -p -- "$installPath"
cd -- "$installPath" || exit 1

pigzVersion=${PIGZ_VERSION:-2.8}
isaLVersion=${ISAL_VERSION:-v2.32.1}
zstdVersion=${ZSTD_VERSION:-1.6.0}
lz4Version=${LZ4_VERSION:-v1.11.1}
htslibVersion=${HTSLIB_VERSION:-1.25}
lbzip2Commit=${LBZIP2_COMMIT:-724352c0495904ab16e33817fae85b262f319318}
pixzVersion=${PIXZ_VERSION:-1.0.7}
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
    download "https://github.com/madler/pigz/archive/refs/tags/v${pigzVersion}.tar.gz" "pigz.tar.gz"
    tar -xzf "pigz.tar.gz"
    mv "pigz-${pigzVersion}" "pigz"
    cd "pigz"
    m -B
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build pigz" >&2
    exit 1
fi

# Install igzip
(
    set -euo pipefail
    git clone --depth 1 --branch "$isaLVersion" 'https://github.com/intel/isa-l'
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

# Install zstd
(
    set -euo pipefail
    download "https://github.com/facebook/zstd/releases/download/v${zstdVersion}/zstd-${zstdVersion}.tar.gz" "zstd.tar.gz"
    tar -xzf "zstd.tar.gz"
    mv "zstd-${zstdVersion}" "zstd"
    cd "zstd"
    m -B
    cd "contrib/pzstd"
    m -B
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build zstd" >&2
    exit 1
fi

# Install lz4
(
    set -euo pipefail
    git clone --depth 1 --branch "$lz4Version" 'https://github.com/lz4/lz4.git'
    cd "lz4"
    m
    m -B
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build lz4" >&2
    exit 1
fi

# Install bgzip
(
    set -euo pipefail
    download "https://github.com/samtools/htslib/releases/download/${htslibVersion}/htslib-${htslibVersion}.tar.bz2" "htslib.tar.bz2"
    tar -xjf "htslib.tar.bz2"
    mv "htslib-${htslibVersion}" "htslib"
    cd "htslib"
    ./configure
    m bgzip
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build htslib bgzip" >&2
    exit 1
fi

# Install lbzip2 (master with CMake; the 2.5 autotools release fails with modern glibc)
(
    set -euo pipefail
    git clone 'https://github.com/kjn/lbzip2.git'
    cd lbzip2
    git fetch origin
    git checkout -f "$lbzip2Commit"
    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build build --target lbzip2 --parallel "$buildJobs"
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build lbzip2" >&2
    exit 1
fi

# Install pixz
(
    set -euo pipefail
    download "https://github.com/vasi/pixz/releases/download/v${pixzVersion}/pixz-${pixzVersion}.tar.bz2" "pixz.tar.bz2"
    tar -xjf "pixz.tar.bz2"
    mv "pixz-${pixzVersion}" "pixz"
    cd "pixz"
    ./configure
    m
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build pixz" >&2
    exit 1
fi

# Install rapidgzip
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
        -DLIBRAPIDARCHIVE_BUILD_BENCHMARKS=OFF \
        -DLIBRAPIDARCHIVE_BUILD_TOOLS=ON \
        -DLIBRAPIDARCHIVE_ENABLE_PIE=OFF \
        -DLIBRAPIDARCHIVE_WITH_ISAL="$rapidgzipIsal" \
        -DCMAKE_C_FLAGS_RELEASE="-O3 -DNDEBUG -march=native" \
        -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -march=native"
    ninja rapidgzip
)
buildStatus=$?
if [[ $buildStatus -ne 0 ]]; then
    echo "Failed to build rapidgzip" >&2
    exit 1
fi

export PATH="$installPath/pigz:$installPath/isa-l/build/programs:$installPath/zstd:$installPath/zstd/contrib/pzstd:$installPath/lz4:$installPath/htslib:$installPath/lbzip2/build:$installPath/pixz/src:$installPath/librapidarchive/build/src/tools:$PATH"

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
for tool in gzip lz4 pigz igzip zstd pzstd bzip2 lbzip2 bgzip pixz gcc rapidgzip; do
    if command -v "$tool" >/dev/null 2>&1; then
        timeout 10s "$tool" --version 2>&1 | tee "toolVersions/$tool" || true
    else
        echo "$tool not found" >&2
    fi
done


echo "[$( date --iso-8601=seconds )] Compile Silesia test data..."  # 13:15:31 -> 13:22:59 = ~ 7 min 30 s

nRepetitions=20
set -o pipefail


function getSilesiaTar()
{
    prepareSilesia
}


function compareCompressionLevels()
{
    # benchmarks to show wide applicability of rapidgzip no matter the compressor

    compressors=(
        'igzip -0'                # ~1s for 1 Silesia compression, ~7 s for parallel decompression
        'igzip -1'                # ~1s for 1 Silesia compression, ~7 s for parallel decompression
        # -2 is the default https://github.com/intel/isa-l/blob/master/programs/igzip_cli.c#L78
        'igzip -2'                # ~1s for 1 Silesia compression, ~7 s for parallel decompression
        'igzip -3'                # ~3s for 1 Silesia compression, ~7 s for parallel decompression

        'bgzip -l -1'  # default  # ~6 s for parallel decompression -> ~2 min for 20 repetitions
        'bgzip -l 0'              # ~3 s for parallel decompression
        'bgzip -l 3'              # ~6 s for parallel decompression
        'bgzip -l 6'              # ~6 s for parallel decompression
        'bgzip -l 9'              # ~6 s for parallel decompression

        'gzip -1'  # --fast       # ~ 5s for 1 Silesia compression, ~7 s for parallel decompression
        'gzip -3'                 # ~ 5s for 1 Silesia compression, ~7 s for parallel decompression
        'gzip -6'  # default      # ~10s for 1 Silesia compression, ~7 s for parallel decompression
        'gzip -9'  # --best       # ~25s for 1 Silesia compression, ~7 s for parallel decompression

        'pigz -1'  # --fast
        'pigz -3'
        'pigz -6'  # default
        'pigz -9'  # --best
    )
    # Including all levels would result in 34 variants instead of the 17 selected here!


    # Gather information to derive the deflate block counts from for comparison
    mkdir -p compressionInfo
    for compressor in "${compressors[@]}"; do
        compressedFile="$shmDir/tmp-single-silesia.gz"
        $compressor -c silesia.tar > "$compressedFile"
        rapidgzip --analyze "$compressedFile" &> "compressionInfo/silesia.$compressor.log"
    done



    parallelization=128  # Cannot be changed easily because of the time-optimized compression code!

    echo "Will use $parallelization parallelization."

    pathToCompress="$dataWorkspace/silesia-$(( 2 * parallelization ))x.tar"
    for (( i = 0; i < 2 * parallelization; ++i )); do cat silesia.tar; done > "$pathToCompress"

    find "$dataWorkspace" -size 0 -delete
    for compressor in "${compressors[@]}"; do
        if [[ -f "$pathToCompress.$compressor" ]]; then continue; fi

        if [[ "$compressor" == 'igzip -0' ]]; then
            # igzip -0 compressed files cannot be decompressed by rapidgzip in parallel.
            # Therefore, compress only 2 tarball concatenations.
            for (( i = 0; i < 8; ++i )); do cat silesia.tar; done | $compressor -c > "$pathToCompress.$compressor" &
        elif [[ "$compressor" == 'gzip -6' || "$compressor" == 'gzip -9' ]]; then
            # The single-core compressors are too slow to compress 60 GB of data and we don't even have
            # sufficient parallelism, with only 8 different single-core versions but 128 cores.
            # It would be a waste, so compress only once and simply concatenate the gzips.
            # This is possible because we don't want to benchmark pugz, which does not support multi-stream gzips!
            # However, especially for igzip -0 we cannot concatenate (too much) because that would add detectable
            # barriers for rapidgzip to use and therefore falsify benchmarks!
            # Compression takes ~6 min anyway, so compress as much as possible in that time even with single-core gzip.
            # This would be 600 s / 25 s = 24 for gzip -9. "Round" down to 16. Full single-core compression
            echo "[$( date --iso-8601=seconds )] Compress Silesia with $compressor" \
                 "by concatenating $(( 2 * parallelization / 16 )) parts..."
            for (( i = 0; i < 16; ++i )); do cat silesia.tar; done | $compressor -c > "$pathToCompress.$compressor.part" &
        elif [[ "$compressor" =~ ^gzip.*$ || "$compressor" == 'igzip -3' ]]; then
            echo "[$( date --iso-8601=seconds )] Compress Silesia with $compressor" \
                 "by concatenating $(( 2 * parallelization / 64 )) parts..."
            for (( i = 0; i < 64; ++i )); do cat silesia.tar; done | $compressor -c > "$pathToCompress.$compressor.part" &
        elif [[ "$compressor" =~ ^bgzip.*$ ]]; then
            # Note that bgzip and pigz are also run in background and therefore in parallel because piping to
            # stdout limits parallel compression. Unfortunately, neither bgzip nor pigz can specify an arbitrary
            # output file!
            # Note that bgzip by default only uses 1 core!
            $compressor -c --threads $( nproc ) "$pathToCompress" > "$pathToCompress.$compressor" &
        else
            $compressor -c "$pathToCompress" > "$pathToCompress.$compressor" &
        fi
    done
    wait  # Wait for single-core compressions to finish

    echo "[$( date --iso-8601=seconds )] Concatenate single-core compressed parts to larger data streams..."
    for compressor in "${compressors[@]}"; do
        if [[ -f "$pathToCompress.$compressor" ]]; then continue; fi
        if [[ "$compressor" == 'igzip -0' ]]; then continue; fi

        if [[ "$compressor" == 'gzip -6' || "$compressor" == 'gzip -9' ]]; then
            for (( i = 0; i < 2 * parallelization / 16; ++i )); do
                cat "$pathToCompress.$compressor.part"
            done > "$pathToCompress.$compressor" &
        elif [[ "$compressor" =~ ^gzip.*$ || "$compressor" == 'igzip -3' ]]; then
            for (( i = 0; i < 2 * parallelization / 64; ++i )); do
                cat "$pathToCompress.$compressor.part"
            done > "$pathToCompress.$compressor" &
        fi
    done
    wait


    # 11:07:24 -> 12:48:00 for bgzip -l -1, 0, 3, 6, 9, gzip -1, -3, -6. I.e., 8 compressors in 100min
    #   -> ~12min per compressor :/
    echo "[$( date --iso-8601=seconds )] Benchmark rapidgzip with differently compressed gzip files..."

    dataFile='compression-levels-pragzip-dev-null.dat'
    echo '# compressor parallelization dataSize/B runtime/s compressedDataSize/B' | tee "$dataFile"
    for compressor in "${compressors[@]}"; do
        if [[ "$compressor" == 'igzip -0' ]]; then
            fileSize=$(( 8 * $( stat -L --format=%s silesia.tar ) ))
        else
            fileSize=$( stat -L --format=%s "$pathToCompress" )
        fi

        compressedPath="$pathToCompress.$compressor"
        compressedFileSize=$( stat -L --format=%s "$compressedPath" )

        pathToDecompress="$shmDir/tmp-compressed-silesia"
        'cp' -- "$compressedPath" "$pathToDecompress"
        tool='rapidgzip'

        for (( i = 0; i < nRepetitions; ++i )); do
            runtime=$( ( time taskset --cpu-list 0-$(( parallelization - 1 )) \
                         $tool -P $parallelization -d -o /dev/null "$pathToDecompress" | wc -c ) 2>&1 |
                           parseRuntime )
            bandwidth=$( python3 -c "print( int( round( $fileSize / 1e6 / $runtime ) ) )" )

            printf '[%s] | %13s | %9s | %7s |\n' "$( date --iso-8601=seconds )" "$compressor" "$runtime" "$bandwidth"
            echo "$compressor;$parallelization;$fileSize;$runtime;$compressedFileSize" | tee -a "$dataFile"
        done

        'rm' -- "$pathToDecompress"
    done
}

# Compare rapidgzip to other compression formats
function compareCompressionFormats()
{
    # Table: compressor | compression ratio | parallelization | decompression bandwidth
    # One page has ~60 lines. We really have to fit this table into one column!
    # I think I can skip pixz because it is so much slower >.>
    # Things I want to show:
    # - Maximum performance at 128 cores
    # - That pzstd stops scaling at ~16 cores
    # - That pzstd and bgzip require a suitably compressed file
    # - That lz4 is pretty fast
    # - That igzip is faster than rapidgzip and therefore shows optimization potential -> Already shown in Figure 10. Don't
    # - That rapidgzip is faster for bgzip files -> Already shown in above benchmarks. Don't!
    # Note that all of these support -c for writing to stdout and -d for forcing decompression
    benchmarks=(
        # compressor            # Decompressor
        # Single-core
        'lz4'                   'lz4'                                         # ~ 12 s
        'bzip2'                 'lbzip2 -k -c -n 1'                           # ~ 3 min
        #'gzip'                  'igzip'
        'gzip'                  'rapidgzip -o /dev/null -P 1'                 # ~ 1 min
        'gzip'                  'rapidgzip -o /dev/null -P 1 --import-index'  # ~ 1 min
        'gzip'                  'bgzip -k -c --threads 1'                     # ~ 30 s
        'bgzip'                 'bgzip -k -c --threads 1'                     # ~ 30 s
        'gzip'                  'igzip -k -f -o /dev/null'                    # ~ 30 s
        #'bgzip'                 'rapidgzip -P 1'
        #'xz'                    'xz'
        #'xz'                    'pixz -p 1'
        #'pixz'                  'pixz -p 1'
        'zstd'                  'zstd -o /dev/null'                           # ~ 15 s
        'zstd'                  'pzstd -o /dev/null -p 1'                     # ~ 15 s
        'pzstd'                 'pzstd -o /dev/null -p 1'                     # ~ 15 s
        'pzstd'                 'pzstd -o /dev/null -p 1 --no-check'          # ~ 15 s

        # Compare all multi-core capable tools at 16 cores
        'bzip2'                 'lbzip2 -k -c -n 16'                          # ~ 4 min
        'gzip'                  'rapidgzip -o /dev/null -P 16'                # ~ 2 min
        'gzip'                  'rapidgzip -o /dev/null -P 16 --import-index' # ~ 1 min
        'gzip'                  'bgzip -k -c --threads 16'                    # ~ 14 min
        'bgzip'                 'bgzip -k -c --threads 16'                    # ~ 90 s
        #'bgzip'                 'rapidgzip -P 16'
        #'xz'                    'pixz -p 16'
        #'pixz'                  'pixz -p 16
        'zstd'                  'pzstd -o /dev/null -p 16'                    # ~ 3 min
        'pzstd'                 'pzstd -o /dev/null -p 16'                    # ~ 1 min
        'pzstd'                 'pzstd -o /dev/null -p 16 --no-check'         # ~ ? min

        # Compare all at 128 cores
        'bzip2'                 'lbzip2 -k -c -n 128'                         # ~ 10 min
        'gzip'                  'rapidgzip -o /dev/null -P 128'                # ~ 8 min
        'gzip'                  'rapidgzip -o /dev/null -P 128 --import-index' # ~ 7 min ?! WHY? Should be twice as fast!
        'bgzip'                 'bgzip -k -c --threads 128'                   # ~ 9 min
        #'pixz'                  'pixz -p 128'
        #'zstd'                  'pzstd -o /dev/null -p 128'
        'pzstd'                 'pzstd -o /dev/null -p 128'                   # ~ 8 min
        'pzstd'                 'pzstd -o /dev/null -p 128 --no-check'        # ~ ? min
    )


    echo "[$( date --iso-8601=seconds )] Compile Silesia test data for benchmarks with other compression formats..."

    # Compressing bz2 is excruciatingly slow, simply concatenate the bzip2 compressed files,
    # which the bz2 file format allows to do.

    bzip2 -c silesia.tar > "$shmDir/silesia.tar.bz2"
    for parallelization in 1 16 128; do
        pathToCompress="$dataWorkspace/silesia-$(( 2 * parallelization ))x.tar"
        for (( i=0; i<2 * parallelization; ++i )); do cat "$shmDir/silesia.tar.bz2"; done > "$pathToCompress.bzip2"
    done
    'rm' "$shmDir/silesia.tar.bz2"


    for parallelization in 1 16 128; do
        pathToCompress="$dataWorkspace/silesia-$(( 2 * parallelization ))x.tar"
        for (( i = 0; i < 2 * parallelization; ++i )); do cat silesia.tar; done > "$pathToCompress"
    done
    find "$dataWorkspace" -size 0 -delete
    for (( i = 0; i < ${#benchmarks[@]}; i += 2 )); do
        compressor=${benchmarks[i]}
        decompressor=${benchmarks[i+1]}
        parallelization=$( printf %s "$decompressor" | sed -nE 's|.* ([0-9]+).*|\1|p' )
        if [[ -z "$parallelization" ]]; then parallelization=1; fi

        pathToCompress="$dataWorkspace/silesia-$(( 2 * parallelization ))x.tar"
        compressedPath="$pathToCompress.$compressor"
        if [[ -f "$compressedPath" ]]; then continue; fi

        # Skip and instead create it through concatenation because compression with gzip is too slow
        if [[ "$compressedPath" =~ ^.*silesia-256x.tar.gzip$ ]]; then continue; fi

        if [[ "$compressor" == 'bgzip' ]]; then
            $compressor --threads $( nproc ) -c "$pathToCompress" > "$compressedPath" &
        else
            $compressor -c "$pathToCompress" > "$compressedPath" &
        fi
    done
    wait

    for (( i = 0; i < 256 / 32; ++i )); do cat "$dataWorkspace/silesia-32x.tar.gzip"; done > "$dataWorkspace/silesia-256x.tar.gzip"

    # Create rapidgzip indexes
    for (( i = 0; i < ${#benchmarks[@]}; i += 2 )); do
        compressor=${benchmarks[i]}
        decompressor=${benchmarks[i+1]}
        parallelization=$( printf %s "$decompressor" | sed -nE 's|.* ([0-9]+).*|\1|p' )
        if [[ -z "$parallelization" ]]; then parallelization=1; fi

        pathToCompress="$dataWorkspace/silesia-$(( 2 * parallelization ))x.tar"
        compressedPath="$pathToCompress.$compressor"
        pathToIndex="$compressedPath.gzindex"
        if [[ ! -f "$pathToIndex" && "$decompressor" =~ ^rapidgzip.*$ ]]; then
            echo "Creating gzip index file using rapidgzip..."
            rapidgzip -P $( nproc ) -o '/dev/null' -f --export-index "$pathToIndex" "$compressedPath"
        fi
    done
    wait


    echo "[$( date --iso-8601=seconds )] Benchmarks other compression formats..."

    dataFile='compression-formats-dev-null.dat'
    echo '# compressor decompressor parallelization dataSize/B runtime/s compressedDataSize/B' | tee "$dataFile"
    for (( i = 0; i < ${#benchmarks[@]}; i += 2 )); do
        compressor=${benchmarks[i]}
        decompressor=${benchmarks[i+1]}
        parallelization=$( printf %s "$decompressor" | sed -nE 's|.* ([0-9]+).*|\1|p' )
        if [[ -z "$parallelization" ]]; then parallelization=1; fi

        pathToCompress="$dataWorkspace/silesia-$(( 2 * parallelization ))x.tar"
        fileSize=$( stat -L --format=%s "$pathToCompress" )

        compressedPath="$pathToCompress.$compressor"
        compressedFileSize=$( stat -L --format=%s "$compressedPath" )

        pathToDecompress="$shmDir/tmp-compressed-silesia"
        'cp' -- "$compressedPath" "$pathToDecompress"

        if [[ $decompressor =~ ^.*import-index$ ]]; then
            echo "Creating gzip index file using rapidgzip..."
            rapidgzip -P $( nproc ) -o '/dev/null' -f --export-index "$pathToDecompress.gzindex" "$compressedPath"
        fi

        for (( j = 0; j < nRepetitions; ++j )); do
            # LZ4 has no -o option but the output file can be specified as the last argument.
            if [[ $decompressor == 'lz4' ]]; then
                ( time taskset --cpu-list 0-$(( parallelization - 1 )) \
                  $decompressor -d "$pathToDecompress" /dev/null > /dev/null ) > "$shmDir/output.log" 2>&1
            elif [[ $decompressor =~ ^.*import-index$ ]]; then
                ( time taskset --cpu-list 0-$(( parallelization - 1 )) \
                  $decompressor "$pathToDecompress.gzindex" -d "$pathToDecompress" > /dev/null ) > "$shmDir/output.log" 2>&1
            else
                ( time taskset --cpu-list 0-$(( parallelization - 1 )) \
                  $decompressor -d "$pathToDecompress" > /dev/null ) > "$shmDir/output.log" 2>&1
            fi

            errorCode=$?
            runtime=$( parseRuntime < "$shmDir/output.log" )
            bandwidth=$( python3 -c "print( int( round( $fileSize / 1e6 / $runtime ) ) )" )

            printf '[%s] | %8s | %13s | %9s | %7s |\n' \
                "$( date --iso-8601=seconds )" "$compressor" "$decompressor" "$runtime" "$bandwidth"
            echo "$compressor;$decompressor;$parallelization;$fileSize;$runtime;$compressedFileSize" |
                tee -a "$dataFile"

        done

        'rm' -- "$pathToDecompress" "$shmDir/output.log"
    done
}


time getSilesiaTar               # ~25 s
time compareCompressionLevels    # ~80 min
time compareCompressionFormats   # ~40 min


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
sacct --format=jobid,jobidraw,jobname,partition,maxvmsize,maxvmsizenode,maxvmsizetask,avevmsize,maxrss,maxrssnode,maxrsstask,averss,maxpages,maxpagesnode,maxpagestask,avepages,mincpu,mincpunode,mincputask,avecpu,ntasks,alloccpus,elapsed,state,exitcode,avecpufreq,reqcpufreqmin,reqcpufreqmax,reqcpufreqgov,reqmem,consumedenergy,maxdiskread,maxdiskreadnode,maxdiskreadtask,avediskread,maxdiskwrite,maxdiskwritenode,maxdiskwritetask,avediskwrite,reqtres,alloctres,tresusageinave,tresusageinmaxn,tresusageinmax,tresusageinmin,tresusageinminn,tresusageinmint,tresusageintot,tresusageoutmax,tresusageoutmaxn,tresusageoutmaxt,tresusageoutave,tresusageouttot,admincomment,allocnodes,associd,blockid,cluster,comment,constraints,consumedenergy,consumedenergyraw,cputime,cputimeraw,dbindex,derivedexitcode,elapsedraw,eligible,end,flags,gid,layout,maxpagestask,mcslabel,ncpus,nnodes,nodelist,priority,qos,qosraw,reason,reqcpufreq,reqcpus,reqnodes,reservation,reservationid,reserved,resvcpu,resvcpuraw,start,submit,suspended,systemcpu,systemcomment,timelimit,timelimitraw,totalcpu,tresusageinmaxnode,tresusageinmaxtask,tresusageinminnode,tresusageinmintask,tresusageoutmaxnode,tresusageoutmaxtask,tresusageoutmin,tresusageoutminnode,tresusageoutmintask,uid,usercpu,wckey,wckeyid -p -j "$SLURM_JOB_ID" > "sacct-$SLURM_JOB_ID.log" || true


( cd -- "$workdir" && 'rm' -rf silesia.zip silesia silesia.tar; )
archiveName="rapidgzip-comparison-benchmarks-$( date +%Y-%m-%dT%H-%M-%S ).tar.bz2"
archiveTemp="/tmp/$archiveName"
workdirParent=$( dirname -- "$workdir" )
tar -cj --transform="s|^${workdirParent#/}/||" -f "$archiveTemp" "$workdir" &&
    mv -- "$archiveTemp" "$workdir/$archiveName"

if [[ -n "${dataWorkspaceName:-}" ]]; then
    ws_release --filesystem horse --name "$dataWorkspaceName" ||
        echo "Failed to release data workspace $dataWorkspaceName" >&2
fi

echo "[$( date --iso-8601=seconds )] Done."

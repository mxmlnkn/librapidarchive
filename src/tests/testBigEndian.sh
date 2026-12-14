#!/usr/bin/env bash
#
# Cross-compile and run the big-endian C++ test subset under QEMU.
#
# Prerequisites for s390x:
#   sudo apt-get install g++-s390x-linux-gnu qemu-user ninja-build cmake
#
# Prerequisites for ppc64:
#   sudo apt-get install g++-powerpc64-linux-gnu qemu-user ninja-build cmake
#
# The script skips a target with an install hint when the cross compiler or emulator is missing.
# Set REQUIRE_BIG_ENDIAN=1 to turn a missing dependency into an error, as the CI workflow does.
#
# Examples:
#   src/tests/testBigEndian.sh s390x
#   BIG_ENDIAN_TESTS="testCRC32 testMoveToFront" src/tests/testBigEndian.sh s390x
#   src/tests/testBigEndian.sh ppc64

set -euo pipefail

target="${1:-s390x}"

case "${target}" in
    s390x)
        cc="s390x-linux-gnu-gcc"
        cxx="s390x-linux-gnu-g++"
        emulator="qemu-s390x"
        sysroot="/usr/s390x-linux-gnu"
        cmakeProcessor="s390x"
        installHint="sudo apt-get install g++-s390x-linux-gnu qemu-user ninja-build cmake"
        ;;
    ppc64)
        cc="powerpc64-linux-gnu-gcc"
        cxx="powerpc64-linux-gnu-g++"
        emulator="qemu-ppc64"
        sysroot="/usr/powerpc64-linux-gnu"
        cmakeProcessor="ppc64"
        installHint="sudo apt-get install g++-powerpc64-linux-gnu qemu-user ninja-build cmake"
        ;;
    *)
        echo "Unsupported big-endian target: ${target}. Use s390x or ppc64." >&2
        exit 2
        ;;
esac

missing=0
for tool in "${cc}" "${cxx}" "${emulator}" cmake ninja; do
    if ! command -v "${tool}" >/dev/null 2>&1; then
        echo "Missing ${tool}." >&2
        missing=1
    fi
done
if [[ ! -d "${sysroot}" ]]; then
    echo "Missing cross sysroot ${sysroot}." >&2
    missing=1
fi
if [[ "${missing}" -ne 0 ]]; then
    echo "Install with: ${installHint}" >&2
    if [[ "${REQUIRE_BIG_ENDIAN:-0}" == "1" ]]; then
        exit 1
    fi
    echo "Skipping ${target} big-endian tests."
    exit 0
fi

repoRoot=$( cd "$( dirname "${BASH_SOURCE[0]}" )/../.." && pwd )
buildDir="${repoRoot}/build-${target}"

tests=(
    testCRC32
    testBitStringFinder
    testParallelBitStringFinder
    testDeflate
    testGzip
    testGzipIndexFormat
    testGzipChunk
    testBgzfCompressor
    testBZ2Reader
    testMoveToFront
    testAnalyzeFeatures
    testGzipBlockFinder
    testBzip2Compressor
)
if [[ -n "${BIG_ENDIAN_TESTS:-}" ]]; then
    read -r -a tests <<< "${BIG_ENDIAN_TESTS}"
fi

cmake -S "${repoRoot}" -B "${buildDir}" -G Ninja \
    -DCMAKE_SYSTEM_NAME=Linux \
    -DCMAKE_SYSTEM_PROCESSOR="${cmakeProcessor}" \
    -DCMAKE_C_COMPILER="${cc}" \
    -DCMAKE_CXX_COMPILER="${cxx}" \
    -DCMAKE_CROSSCOMPILING_EMULATOR="${emulator};-L;${sysroot}" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DLIBRAPIDARCHIVE_WITH_ISAL=OFF \
    -DLIBRAPIDARCHIVE_WITH_RPMALLOC=OFF \
    -DLIBRAPIDARCHIVE_USE_SYSTEM_ZLIB=OFF \
    -DLIBRAPIDARCHIVE_BUILD_TESTS=ON \
    -DLIBRAPIDARCHIVE_BUILD_TOOLS=OFF \
    -DCMAKE_CXX_FLAGS="-DSHORT_TESTS"

cmake --build "${buildDir}" --target "${tests[@]}" -j "${BUILD_JOBS:-4}"

testPattern=$( IFS='|'; printf '%s' "${tests[*]}" )
ctest --test-dir "${buildDir}" --output-on-failure -j 1 -R "^(${testPattern})$"

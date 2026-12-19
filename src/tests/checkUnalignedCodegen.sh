#!/usr/bin/env bash

# Verify that loadUnaligned()/storeUnaligned() compile to compact instruction sequences for native and
# byte-swapped accesses. GCC does not recognize std::reverse on a byte array as bswap and emits a long
# shift-and-mask sequence, so this guards the explicit mask implementation against regressions.

set -euo pipefail

repoRoot=$( cd "$( dirname "${BASH_SOURCE[0]}" )/../.." && pwd )
compiler=${CXX:-c++}
tempDir=$( mktemp -d )
trap 'rm -rf "$tempDir"' EXIT

source="$tempDir/unaligned_codegen.cpp"
cat > "$source" <<'EOF'
#include <core/common.hpp>

extern "C" noinline uint64_t
loadBigEndian64( const void* const data )
{
    return rapidgzip::loadUnaligned<uint64_t, std::endian::big>( data );
}

extern "C" noinline uint64_t
loadLittleEndian64( const void* const data )
{
    return rapidgzip::loadUnaligned<uint64_t>( data );
}

extern "C" noinline void
storeBigEndian64( void* const data,
                  const uint64_t value )
{
    rapidgzip::storeUnaligned<uint64_t, std::endian::big>( data, value );
}

extern "C" noinline void
storeLittleEndian32( void* const data,
                     const uint32_t value )
{
    rapidgzip::storeUnaligned( data, value );
}
EOF

countInstructions() {
    local assembly=$1
    local symbol=$2
    awk -v symbol="$symbol" '
        $0 ~ "^_?" symbol ":" { inFunction = 1; next }
        inFunction && /^[[:space:]]*[.]cfi_endproc/ { exit }
        inFunction && /^[[:space:]]*[.]size[[:space:]]+/ { exit }
        inFunction && /^[a-zA-Z_][a-zA-Z0-9_]*:/ { exit }
        inFunction {
            line = $0
            sub(/[[:space:]]*[#;].*$/, "", line)
            sub(/[[:space:]]*\/\/.*$/, "", line)
            if ( line ~ /^[[:space:]]*$/ ) next
            if ( line ~ /^[[:space:]]*[.]/ ) next
            if ( line ~ /^[[:space:]]*[A-Za-z_.$][A-Za-z0-9_.$]*:/ ) next
            count++
        }
        END { print count + 0 }
    ' "$assembly"
}

failed=0
for standard in c++20 c++23; do
    if ! printf 'int main() { return 0; }\n' | "$compiler" -std="$standard" -x c++ -fsyntax-only - >/dev/null 2>&1; then
        echo "Skipping $standard: compiler does not support it: $compiler" >&2
        continue
    fi

    assembly="$tempDir/unaligned_${standard}.s"
    if ! "$compiler" -w -std="$standard" -O3 -DNDEBUG -I"$repoRoot/src" -S -o "$assembly" "$source"; then
        echo "Failed to compile unaligned code generation check with $standard!" >&2
        exit 1
    fi

    for function in loadBigEndian64 loadLittleEndian64 storeBigEndian64 storeLittleEndian32; do
        count=$( countInstructions "$assembly" "$function" )
        if [ "$count" -eq 0 ]; then
            echo "$function missing or empty in $standard assembly!" >&2
            failed=1
        elif [ "$count" -gt 8 ]; then
            echo "$function compiles to $count instructions ($standard), expected at most 8!" >&2
            failed=1
        fi
    done
done

if [ "$failed" -ne 0 ]; then
    exit 1
fi

#!/usr/bin/env bash
# Verify that --vmsplice and --no-vmsplice both decode correctly through a pipe at -P 1.
set -euo pipefail

RAPIDGZIP=${1:?usage: testVmspliceOption.sh RAPIDGZIP}
workDirectory=$(mktemp -d)
trap 'rm -rf -- "$workDirectory"' EXIT

head -c 1048576 /dev/urandom > "$workDirectory/input"
gzip -c "$workDirectory/input" > "$workDirectory/input.gz"

expectedHash=$(gzip -dc "$workDirectory/input.gz" | sha256sum | cut -d' ' -f1)

for option in --vmsplice --no-vmsplice; do
    actualHash=$("$RAPIDGZIP" -d -c -P 1 "$option" "$workDirectory/input.gz" | sha256sum | cut -d' ' -f1)
    if [[ "$actualHash" != "$expectedHash" ]]; then
        echo "vmsplice option mismatch for $option: expected $expectedHash, got $actualHash" >&2
        exit 1
    fi
done

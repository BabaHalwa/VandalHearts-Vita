#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
pc="$(cd "$here/../.." && pwd)"
build="$(mktemp -d)"
trap 'rm -f "$build/order" "$build/transparency"; rmdir "$build"' EXIT
for test in order transparency; do
    "${CC:-cc}" -O2 -ffunction-sections -fdata-sections -DPC_PORT -DPERMUTER -fno-builtin-csqrt \
        -I"$pc/include" -I"$pc/src" "$here/vita_gpu_${test}_test.c" \
        -Wl,--gc-sections -lm -o "$build/$test"
    "$build/$test"
done

#!/usr/bin/env bash
set -euo pipefail

native=$1
selfhost=$2
read -r -a tools <<< "${TOOLS:?missing canonical tool list}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export LC_ALL=C

for dir in "$native" "$selfhost"; do
    for tool in "${tools[@]}"; do
        image="$dir/$tool"
        [[ -x "$image" ]] || { echo "missing static PIE: $image" >&2; exit 1; }
        readelf -h -l -rW "$image" > "$work/elf"
        if ! grep -q 'Type: *DYN ' "$work/elf" ||
           ! grep -q '^  LOAD .* R E ' "$work/elf" ||
           grep -Eq '^  (INTERP|DYNAMIC) |^  LOAD .*RWE|^Relocation section' "$work/elf"; then
            echo "unexpected static PIE layout: $image" >&2
            exit 1
        fi
    done
    NEWOS_TEST_BUILD_DIR="$dir" sh tests/suites/freestanding.sh
    NEWOS_TEST_BUILD_DIR="$dir" NEWOS_LINKER="$dir/linker" bash tests/suites/newlinker_optimizations.sh
done

WORK="$work/rebuilt" NEWLINKER_CC="$selfhost/ncc" LINKER="$selfhost/linker" \
    NEWLINKER_STATIC_PIE=1 NEWLINKER_OBJECT_CACHE=0 bash scripts/build-freestanding-newlinker.sh
for tool in "${tools[@]}"; do
    cmp "$selfhost/$tool" "$work/rebuilt/$tool"
done
objects=("$selfhost"/.obj/*.o)
for object in "${objects[@]}"; do
    cmp "$object" "$work/rebuilt/.obj/${object##*/}"
done
echo "STATIC_PIE_REBUILD_OK tools=${#tools[@]} objects=${#objects[@]}"

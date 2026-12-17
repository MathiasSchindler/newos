#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"
bin=${NEWOS_TEST_BUILD_DIR:-build/freestanding-linux-x86_64}
timer=${STARTUP_TIME:-"$bin/time"}
runs=${STARTUP_RUNS:-101}
case "$runs" in
    ''|*[!0-9]*|0*) echo 'STARTUP_RUNS must be a positive integer' >&2; exit 1 ;;
esac
export LC_ALL=C
output=
log=$(mktemp)
trap 'rm -f "$log" "$output"' EXIT
output=$(mktemp)

measure() {
    label=$1
    shift
    program=$bin/$1
    shift
    "$program" "$@" </dev/null >/dev/null
    : > "$log"
    i=0
    while [ "$i" -lt "$runs" ]; do
        if ! "$timer" -v "$program" "$@" </dev/null >/dev/null 2>>"$log"; then
            tail -n 16 "$log" >&2
            exit 1
        fi
        i=$((i + 1))
    done
    awk -v label="$label" -v runs="$runs" '
        function median(a, n, i, j, v) {
            for (i=2; i<=n; ++i) {
                v=a[i]
                for (j=i-1; j>0 && a[j]>v; --j) a[j+1]=a[j]
                a[j+1]=v
            }
            return (a[int((n+1)/2)]+a[int((n+2)/2)])/2
        }
        /^real / { elapsed[++r]=$2*1000000 }
        /^minor_faults / { faults[++f]=$2+0 }
        /^major_faults / { major[++m]=$2+0 }
        END {
            if (r!=runs || f!=runs || m!=runs) { print "missing timing records for " label > "/dev/stderr"; exit 1 }
            print label "," median(elapsed,r) "," median(faults,f) "," median(major,m)
        }' "$log"
}

echo 'command,median_us,median_minor_faults,median_major_faults'
measure true true
measure head head -n 1
measure wc wc
measure sha256sum sha256sum
measure printenv printenv PATH
measure ncc-version ncc --version
measure ncc-syntax ncc -fsyntax-only tests/compiler/benchmarks/array_index.c

if [ -n "${STARTUP_LINK_DIR:-}" ]; then
    for tool in head grep ncc git; do
        measure "link-$tool" linker --separate-code --gc-sections --icf=safe --call-graph-order \
            -o "$output" "@$STARTUP_LINK_DIR/.tool-objects/$tool.full.list"
    done
fi

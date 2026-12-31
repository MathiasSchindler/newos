#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"
ROOT_DIR=$root
. "$root/tests/lib/build.sh"
bin=$(newos_test_default_build_dir)
timer=${STARTUP_TIME:-"$bin/time"}
runs=${STARTUP_RUNS:-101}
case "$runs" in
    ''|*[!0-9]*|0*) echo 'STARTUP_RUNS must be a positive integer' >&2; exit 1 ;;
esac
export LC_ALL=C
[ "$#" -le 1 ] || { echo 'Usage: startup.sh [fresh-executable]' >&2; exit 2; }
output=
log=$(mktemp)
trap 'rm -f "$log" "$output"' EXIT
output=$(mktemp)

measure() {
    label=$1
    shift
    program=$1
    shift
    : > "$log"
    i=0
    while [ "$i" -le "$runs" ]; do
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
        /^real [0-9]+\.[0-9]+$/ { elapsed[r++]=$2*1000000 }
        /^user [0-9]+\.[0-9]+$/ { user[u++]=$2*1000000 }
        /^sys [0-9]+\.[0-9]+$/ { system_time[s++]=$2*1000000 }
        /^peak_rss_kb [0-9]+$/ { rss[k++]=$2+0 }
        /^minor_faults [0-9]+$/ { faults[f++]=$2+0 }
        /^major_faults [0-9]+$/ { major[m++]=$2+0 }
        END {
            if (r!=runs+1 || f!=r || m!=r || u!=r || s!=r || k!=r) { print "missing timing records for " label > "/dev/stderr"; exit 1 }
            for (i=0; i<r; ++i) cpu[i]=user[i]+system_time[i]
            print label ",first,1," elapsed[0] "," faults[0] "," major[0] "," cpu[0] "," rss[0]
            print label ",warm," runs "," median(elapsed,runs) "," median(faults,runs) "," median(major,runs) "," median(cpu,runs) "," median(rss,runs)
        }' "$log"
}

echo 'command,phase,samples,median_us,median_minor_faults,median_major_faults,median_cpu_us,median_peak_rss_kb'
if [ "$#" -eq 1 ]; then
    measure fresh "$1"
    exit 0
fi
measure true "$bin/true"
measure head "$bin/head" -n 1
measure wc "$bin/wc"
measure sha256sum "$bin/sha256sum"
measure printenv "$bin/printenv" PATH
measure ncc-version "$bin/ncc" --version
measure ncc-syntax "$bin/ncc" -fsyntax-only tests/compiler/benchmarks/array_index.c

if [ -n "${STARTUP_LINK_DIR:-}" ]; then
    for tool in head grep ncc git; do
        measure "link-$tool" "$bin/linker" --separate-code --gc-sections --icf=safe --call-graph-order \
            -o "$output" "@$STARTUP_LINK_DIR/.tool-objects/$tool.full.list"
    done
fi

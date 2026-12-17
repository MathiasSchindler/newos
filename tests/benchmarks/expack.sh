#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")/../.."
bin=${NEWOS_TEST_BUILD_DIR:-build/freestanding-linux-x86_64}
packer=${NEWOS_EXPACK:-$bin/expack}
timer=${EXPACK_TIME:-$bin/time}
runs=${EXPACK_RUNS:-7}
read -r -a modes <<< "${EXPACK_MODES:-fast default best}"
read -r -a tools <<< "$(awk '/^TOOLS := / {sub(/^TOOLS := /,""); print; exit}' Makefile)"
if [[ $(uname -sm) != "Linux x86_64" || ! $runs =~ ^[1-9][0-9]*$ || ${#tools[@]} == 0 || ${#modes[@]} == 0 ]]; then
    echo "Requires Linux x86-64, a positive EXPACK_RUNS, tools and modes" >&2
    exit 1
fi
mkdir -p tests/tmp/benchmarks
work=$(mktemp -d tests/tmp/benchmarks/expack.XXXXXXXX)
echo "Results: $work"
echo 'mode,tool,codec,input_bytes,output_bytes,pack_us' > "$work/packing.csv"
echo 'mode,workload,run,elapsed_us,minor_faults' > "$work/launch.csv"
echo 'mode,tool,codec,payload_bytes,stub_bytes,packed_bytes,elapsed_ns' > "$work/candidates.csv"

measure() {
    if ! "$timer" -v "$@" </dev/null > "$work/stdout" 2> "$work/timing"; then
        cat "$work/timing" >&2
        exit 1
    fi
    elapsed=
    faults=
    while read -r field value; do
        case "$field" in
            real) elapsed=$((10#${value/./})) ;;
            minor_faults) faults=$value ;;
        esac
    done < "$work/timing"
    if [[ -z $elapsed || -z $faults ]]; then
        echo "Missing timer records for $*" >&2
        exit 1
    fi
}

for mode in "${modes[@]}"; do
    case "$mode" in
        default) flags=() ;;
        fast|best|all) flags=("--$mode") ;;
        *) echo "Unknown EXPACK_MODES entry: $mode" >&2; exit 1 ;;
    esac
    mkdir "$work/$mode"
    for tool in "${tools[@]}"; do
        output="$work/$mode/$tool"
        measure "$packer" "${flags[@]}" "$bin/$tool" "$output"
        if [[ ! -x $output ]]; then echo "Missing packed $tool" >&2; exit 1; fi
        awk -v mode="$mode" -v tool="$tool" -v us="$elapsed" -v actual="$(stat -c %s "$output")" \
            -v candidates="$work/candidates.csv" '
            /^  [^ ]+: payload / {
                sub(/:$/, "", $1)
                payload[$1]=$3+0; stub[$1]=$5+0; packed[$1]=$7
            }
            /^  time / {
                sub(/:$/, "", $2)
                if (!($2 in packed)) exit 1
                print mode "," tool "," $2 "," payload[$2] "," stub[$2] "," packed[$2] "," $3 >> candidates
            }
            /^expack: input .* bytes, output .* bytes, payload .* bytes, codec / {
                if ($10 != actual) exit 1
                sub(/,$/, "", $16)
                print mode "," tool "," $16 "," $3 "," actual "," us
                found=1
            }
            END { if (!found) { print "Missing size report for " tool > "/dev/stderr"; exit 1 } }
        ' "$work/stdout" >> "$work/packing.csv"
    done
done

# Rotate the launch order. Compilation includes reading the source and writing
# the result, and the packed compiler must produce exactly the same object.
variants=(raw "${modes[@]}")
for workload in version small sql; do
    case "$workload" in
        version) args=(--version) ;;
        small) args=(-O2 -c tests/compiler/benchmarks/array_index.c) ;;
        sql) args=(-O2 -Isrc/shared -c src/tools/sql.c) ;;
    esac
    for ((run=0; run<=runs; ++run)); do
        for ((i=0; i<${#variants[@]}; ++i)); do
            mode=${variants[(run+i)%${#variants[@]}]}
            compiler=$work/$mode/ncc
            if [[ $mode == raw ]]; then compiler=$bin/ncc; fi
            result=$work/$mode-$workload
            if [[ $workload == version ]]; then
                measure "$compiler" "${args[@]}"
                cp "$work/stdout" "$result"
            else
                rm -f "$result"
                measure "$compiler" "${args[@]}" -o "$result"
            fi
            test -s "$result"
            cmp "$work/raw-$workload" "$result"
            if ((run)); then echo "$mode,$workload,$run,$elapsed,$faults" >> "$work/launch.csv"; fi
        done
    done
done
awk -F, 'NR>1 { n[$1]++; src[$1]+=$4; bytes[$1]+=$5; time[$1]+=$6 }
    END { for (m in n) printf "%s: %d files, %d -> %d bytes, %.3f s packing\n",m,n[m],src[m],bytes[m],time[m]/1e6 }
' "$work/packing.csv"
awk -F, 'NR>1 { k=$2 " " $1; t[k,++n[k]]=$4 }
    END { for (k in n) {
        for (i=2; i<=n[k]; ++i) {
            v=t[k,i]; for (j=i-1; j>0 && t[k,j]>v; --j) t[k,j+1]=t[k,j]
            t[k,j+1]=v
        }
        printf "%s: median %.1f us\n", k, (t[k,int((n[k]+1)/2)]+t[k,int((n[k]+2)/2)])/2
    } }
' "$work/launch.csv"

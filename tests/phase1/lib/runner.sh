#!/bin/sh
set -eu

: "${PHASE1_DIR:=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)}"
ROOT_DIR=$(CDPATH= cd -- "$PHASE1_DIR/../.." && pwd)

. "$ROOT_DIR/tests/lib/assert.sh"

phase1_note() {
    note "Phase 1 :: $1"
}

phase1_list_scripts() {
    (
        cd "$PHASE1_DIR"
        find . -mindepth 2 -type f -name '*.sh' \
            ! -path './lib/*' \
            ! -name 'run_phase1_tests.sh' \
            | LC_ALL=C sort
    )
}

phase1_matches_filter() {
    rel_path=$1
    shift

    if [ "$#" -eq 0 ]; then
        return 0
    fi

    rel_path=${rel_path#./}
    for filter in "$@"; do
        case "$rel_path" in
            "$filter"|"$filter".sh|"$filter"/*|*/"$filter".sh)
                return 0
                ;;
        esac
    done

    return 1
}

phase1_run_script() {
    phase1_note "$1"
    sh "$PHASE1_DIR/$1.sh"
}

phase1_detect_jobs() {
    jobs=${PHASE1_JOBS:-}
    if [ -z "$jobs" ]; then
        jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.logicalcpu 2>/dev/null || echo 4)
    fi
    case "$jobs" in
        ''|*[!0-9]*) jobs=4 ;;
    esac
    if [ "$jobs" -lt 1 ]; then jobs=1; fi
    if [ "$jobs" -gt 8 ]; then jobs=8; fi
    printf '%s\n' "$jobs"
}

phase1_wait_for_any() {
    finished=
    rc=0
    wait -n -p finished || rc=$?
    remaining=
    found=0
    for entry in $active; do
        pid=${entry%%:*}
        if [ "$pid" = "${finished:-}" ]; then
            details=${entry#*:}
            idx=${details%%:*}
            display_name=${details#*:}
            printf '%s\n' "$rc" > "$job_dir/$idx.status"
            completed=$((completed + 1))
            found=1
            if [ "$rc" -eq 0 ]; then
                note "Phase 1 completed [$completed]: $display_name"
            else
                note "Phase 1 completed [$completed]: $display_name (failed)"
            fi
        else
            remaining="$remaining$entry
"
        fi
    done
    active=$remaining
    if [ "$found" -ne 1 ]; then
        fail "Phase 1 wait did not return a tracked worker"
    fi
}

# Shells without wait -n -p run one long-lived worker per lane. A worker
# takes its next group immediately, without waiting for the slowest lane.
phase1_worker() {
    next=$1
    idx=0
    for display_name in $groups; do
        idx=$((idx + 1))
        if [ "$idx" -ne "$next" ]; then continue; fi
        rc=0
        phase1_run_script "$display_name" > "$job_dir/$idx.log" 2>&1 || rc=$?
        printf '%s\n' "$rc" > "$job_dir/$idx.status"
        note "Phase 1 completed: $display_name (exit $rc)"
        next=$((next + max_jobs))
    done
}

run_phase1_tests() {
    script_list=$(phase1_list_scripts)
    if [ -z "$script_list" ]; then
        phase1_note "no test groups discovered under tests/phase1"
        return 0
    fi
    max_jobs=$(phase1_detect_jobs)
    job_dir="$ROOT_DIR/tests/tmp/phase1_runner"
    old_ifs=$IFS
    IFS='
'
    groups=
    selected=0
    for rel_path in $script_list; do
        if phase1_matches_filter "$rel_path" "$@"; then
            display_name=${rel_path#./}
            groups="$groups${display_name%.sh}
"
            selected=$((selected + 1))
        fi
    done
    if [ "$selected" -eq 0 ]; then
        IFS=$old_ifs
        echo "No Phase 1 test groups matched: $*" >&2
        return 1
    fi

    rm -rf "$job_dir"
    mkdir -p "$job_dir"
    note "Phase 1 runner using up to $max_jobs job(s)"
    status=0
    idx=0
    if [ "$max_jobs" -eq 1 ]; then
        for display_name in $groups; do
            idx=$((idx + 1))
            rc=0
            phase1_run_script "$display_name" || rc=$?
            printf '%s\n' "$rc" > "$job_dir/$idx.status"
            if [ "$rc" -ne 0 ]; then status=1; fi
        done
        IFS=$old_ifs
        return "$status"
    fi

    if ( : & wait -n -p finished ) 2>/dev/null; then
        active=
        completed=0
        launched=0
        for display_name in $groups; do
            launched=$((launched + 1))
            ( phase1_run_script "$display_name" ) > "$job_dir/$launched.log" 2>&1 &
            active="$active$!:$launched:$display_name
"
            if [ $((launched - completed)) -ge "$max_jobs" ]; then
                phase1_wait_for_any
            fi
        done
        while [ "$completed" -lt "$launched" ]; do phase1_wait_for_any; done
    else
        lane=1
        workers=
        while [ "$lane" -le "$max_jobs" ] && [ "$lane" -le "$selected" ]; do
            phase1_worker "$lane" &
            workers="$workers$!
"
            lane=$((lane + 1))
        done
        for pid in $workers; do wait "$pid" || status=1; done
    fi

    # Always report and replay in discovery order, not completion order.
    idx=0
    for display_name in $groups; do
        idx=$((idx + 1))
        if [ ! -f "$job_dir/$idx.status" ] || ! IFS= read -r rc < "$job_dir/$idx.status"; then
            note "Phase 1 missing status: $display_name"
            status=1
        elif [ "$rc" != 0 ]; then
            note "Phase 1 failed group: $display_name (exit $rc)"
            status=1
        fi
        if [ -f "$job_dir/$idx.log" ]; then cat "$job_dir/$idx.log"; else status=1; fi
    done
    IFS=$old_ifs
    return "$status"
}

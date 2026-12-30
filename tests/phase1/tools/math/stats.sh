#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"
phase1_math_setup stats
stats="$TEST_BIN_DIR/stats"

printf '4\t-2\n+1.0  1e1\r\n.5' | "$stats" -p 0,25,75 -p100 > "$WORK_DIR/out"
assert_file_contains "$WORK_DIR/out" '^count 5$' "mixed whitespace or final token"
assert_file_contains "$WORK_DIR/out" '^min -2$' "minimum"
assert_file_contains "$WORK_DIR/out" '^max 10$' "maximum"
assert_file_contains "$WORK_DIR/out" '^mean 2.7$' "mean"
assert_file_contains "$WORK_DIR/out" '^median 1$' "odd median"
assert_file_contains "$WORK_DIR/out" '^p0 -2$' "zeroth percentile"
assert_file_contains "$WORK_DIR/out" '^p25 0\.5$' "first quartile"
assert_file_contains "$WORK_DIR/out" '^p75 4$' "third quartile"
assert_file_contains "$WORK_DIR/out" '^p100 10$' "last percentile"
if grep -q '^p90 ' "$WORK_DIR/out"; then fail "custom percentiles did not replace defaults"; fi

printf 1 > "$WORK_DIR/first"
printf 7 > "$WORK_DIR/last"
printf '5 3' | "$stats" --json "$WORK_DIR/first" - "$WORK_DIR/last" > "$WORK_DIR/json"
assert_file_contains "$WORK_DIR/json" '"event":"summary".*"count":4,"min":1,"max":7,"mean":4,"median":4,' "combined inputs"
assert_file_contains "$WORK_DIR/json" '"p90":6.4,"p95":6.7,"p99":6.94,' "interpolated percentiles"
assert_file_contains "$WORK_DIR/json" '"stddev":2\.236067977.*"sample":false' "population deviation"
printf '1 2 3' | "$stats" --sample > "$WORK_DIR/out"
assert_file_contains "$WORK_DIR/out" '^stddev 1$' "sample deviation"
printf '1000000000000001 1000000000000002' | "$stats" > "$WORK_DIR/out"
assert_file_contains "$WORK_DIR/out" '^stddev 0\.5$' "variance with large offset"
printf '%s\n' '-1e200 1e200' | "$stats" > "$WORK_DIR/out"
assert_file_contains "$WORK_DIR/out" '^stddev 1e200$' "overflow in squared deviations"
printf '1.7976931348623157e308' | "$stats" > "$WORK_DIR/out"
assert_file_contains "$WORK_DIR/out" '^max 1\.797693134862315[0-7]e308$' "largest finite double"
printf '%16383s' '' | { cat; printf '2.5e1'; } | "$stats" > "$WORK_DIR/out"
assert_file_contains "$WORK_DIR/out" '^median 25$' "token spanning a read boundary"
assert_file_contains "$WORK_DIR/out" '^stddev 0$' "singleton deviation"

for bad in '' '1 2x' '1e' '+' '.' 'NaN' 'Infinity' '1.8e308' '1e9999999999999' '1e-400'; do
    if printf '%s' "$bad" | "$stats" > "$WORK_DIR/out" 2> "$WORK_DIR/err"; then
        fail "accepted invalid input: $bad"
    fi
    [ ! -s "$WORK_DIR/out" ] && [ -s "$WORK_DIR/err" ] || fail "missing error or partial summary"
done
if "$stats" -s "$WORK_DIR/first" 2>/dev/null; then fail "singleton sample"; fi
if "$stats" -p101 "$WORK_DIR/first" 2>/dev/null; then fail "invalid percentile"; fi

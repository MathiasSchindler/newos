#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir sort_uniq)

note "phase1 text: sort/uniq"

assert_sequence() {
    awk -v start="$2" -v end="$3" -v fmt="$4" \
        'BEGIN { for (i = start; i <= end; ++i) printf fmt "\n", i }' > "$WORK_DIR/sequence.expected"
    assert_files_equal "$WORK_DIR/sequence.expected" "$1" "$5"
}

cat > "$WORK_DIR/input.txt" <<'EOF'
pear
apple
banana
apple
EOF

"${TEST_BIN_DIR}/sort" "$WORK_DIR/input.txt" > "$WORK_DIR/sorted.out"
cat > "$WORK_DIR/sorted.expected" <<'EOF'
apple
apple
banana
pear
EOF
assert_files_equal "$WORK_DIR/sorted.expected" "$WORK_DIR/sorted.out" "sort output was not lexicographically ordered"

printf 'delta\nalpha\ncharlie\n' | "${TEST_BIN_DIR}/sort" > "$WORK_DIR/stdin_sorted.out"
cat > "$WORK_DIR/stdin_sorted.expected" <<'EOF'
alpha
charlie
delta
EOF
assert_files_equal "$WORK_DIR/stdin_sorted.expected" "$WORK_DIR/stdin_sorted.out" "sort did not read and order standard input"

printf '10\n2\n2\n1\n' > "$WORK_DIR/numeric.txt"
"${TEST_BIN_DIR}/sort" -nru "$WORK_DIR/numeric.txt" > "$WORK_DIR/numeric.out"
printf '10\n2\n1\n' > "$WORK_DIR/numeric.expected"
assert_files_equal "$WORK_DIR/numeric.expected" "$WORK_DIR/numeric.out" "sort -nru did not preserve numeric reverse unique ordering"

"${TEST_BIN_DIR}/uniq" -c "$WORK_DIR/sorted.out" > "$WORK_DIR/uniq.out"
printf '2 apple\n1 banana\n1 pear\n' > "$WORK_DIR/uniq.expected"
assert_files_equal "$WORK_DIR/uniq.expected" "$WORK_DIR/uniq.out" "uniq -c counts or order changed"

printf 'tag Alpha\nTAG alpha\nkeep beta\nKEEP beta\n' > "$WORK_DIR/uniq_controls.txt"
"${TEST_BIN_DIR}/uniq" -i -f 1 -w 5 "$WORK_DIR/uniq_controls.txt" > "$WORK_DIR/uniq_controls.out"
printf 'tag Alpha\nkeep beta\n' > "$WORK_DIR/uniq_controls.expected"
assert_files_equal "$WORK_DIR/uniq_controls.expected" "$WORK_DIR/uniq_controls.out" "uniq comparison controls failed"

printf '%070000dA\n%070000dA\n%070000dB' 0 0 0 > "$WORK_DIR/uniq-long"
"$TEST_BIN_DIR/uniq" -c "$WORK_DIR/uniq-long" > "$WORK_DIR/uniq.out"
printf '2 %070000dA\n1 %070000dB\n' 0 0 > "$WORK_DIR/uniq.expected"
assert_files_equal "$WORK_DIR/uniq.expected" "$WORK_DIR/uniq.out" "uniq truncated long records or lost the final group"
printf 'a\000b\na\000c\na\000c\n' | "$TEST_BIN_DIR/uniq" -d > "$WORK_DIR/uniq.out"
printf 'a\000c\n' > "$WORK_DIR/uniq.expected"
assert_files_equal "$WORK_DIR/uniq.expected" "$WORK_DIR/uniq.out" "uniq ignored bytes after embedded NUL"
printf 'A X\000B x\000C y' | "$TEST_BIN_DIR/uniq" -zi -f 1 > "$WORK_DIR/uniq.out"
printf 'A X\000C y\000' > "$WORK_DIR/uniq.expected"
assert_files_equal "$WORK_DIR/uniq.expected" "$WORK_DIR/uniq.out" "uniq -z lost a first representative"

awk 'BEGIN { for (value = 1500; value >= 1; --value) print value }' > "$WORK_DIR/large_numbers.txt"
"${TEST_BIN_DIR}/sort" -n "$WORK_DIR/large_numbers.txt" > "$WORK_DIR/large_sorted.out"
assert_sequence "$WORK_DIR/large_sorted.out" 1 1500 '%d' "sort -n misordered a large input"

awk 'BEGIN { for (value = 3005; value >= 1; --value) print value }' > "$WORK_DIR/huge_numbers.txt"
"${TEST_BIN_DIR}/sort" -n "$WORK_DIR/huge_numbers.txt" > "$WORK_DIR/huge_sorted.out"
assert_sequence "$WORK_DIR/huge_sorted.out" 1 3005 '%d' "sort lost or misordered lines on a >2048 line input"

awk 'BEGIN { for (value = 20000; value >= 1; --value) printf "%05d key-%05d\n", (value * 1103515245 + 12345) % 100000, value }' > "$WORK_DIR/parallel_numbers.txt"
NEWOS_SORT_WORKERS=1 "${TEST_BIN_DIR}/sort" -n "$WORK_DIR/parallel_numbers.txt" > "$WORK_DIR/parallel_numbers_w1.out"
NEWOS_SORT_WORKERS=4 "${TEST_BIN_DIR}/sort" -n "$WORK_DIR/parallel_numbers.txt" > "$WORK_DIR/parallel_numbers_w4.out"
assert_files_equal "$WORK_DIR/parallel_numbers_w1.out" "$WORK_DIR/parallel_numbers_w4.out" "sort produced different output at different worker counts"

awk 'BEGIN { printf "b"; for (i = 0; i < 700; ++i) printf "x"; printf "\n"; printf "a"; for (i = 0; i < 700; ++i) printf "y"; printf "\n"; }' > "$WORK_DIR/sort_long_lines.txt"
"${TEST_BIN_DIR}/sort" "$WORK_DIR/sort_long_lines.txt" > "$WORK_DIR/sort_long_lines.out"
awk 'BEGIN { printf "a"; for (i = 0; i < 700; ++i) printf "y"; printf "\nb"; for (i = 0; i < 700; ++i) printf "x"; print "" }' > "$WORK_DIR/sort_long_lines.expected"
assert_files_equal "$WORK_DIR/sort_long_lines.expected" "$WORK_DIR/sort_long_lines.out" "sort misordered or truncated long lines"

awk 'BEGIN { printf "b"; for (i = 0; i < 70000; ++i) printf "x"; printf "\n"; printf "a\n"; }' > "$WORK_DIR/sort_very_long_lines.txt"
"${TEST_BIN_DIR}/sort" "$WORK_DIR/sort_very_long_lines.txt" > "$WORK_DIR/sort_very_long_lines.out"
very_long_last_len=$(awk 'END { print length($0) }' "$WORK_DIR/sort_very_long_lines.out")
assert_text_equals "$very_long_last_len" '70001' "sort retained the old fixed line-size limit"

printf 'banana\nApple\ncarrot\n' > "$WORK_DIR/casefold.txt"
"${TEST_BIN_DIR}/sort" -f "$WORK_DIR/casefold.txt" > "$WORK_DIR/casefold.out"
printf 'Apple\nbanana\ncarrot\n' > "$WORK_DIR/casefold.expected"
assert_files_equal "$WORK_DIR/casefold.expected" "$WORK_DIR/casefold.out" "sort -f did not ignore ASCII case"

printf 'café\ncafé\n' > "$WORK_DIR/normalized.txt"
"${TEST_BIN_DIR}/sort" --normalize -u "$WORK_DIR/normalized.txt" > "$WORK_DIR/normalized.out"
printf 'café\n' > "$WORK_DIR/normalized.expected"
assert_files_equal "$WORK_DIR/normalized.expected" "$WORK_DIR/normalized.out" "sort --normalize did not treat canonically equivalent text as equal"

awk 'BEGIN {
    for (value = 17000; value >= 1; --value) {
        printf "caf\303\251-%05d-0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdefghijklmnopqrstuvwxyz\n", (value * 1664525 + 1013904223) % 100000
    }
}' > "$WORK_DIR/parallel_normalized.txt"
env NEWOS_SORT_WORKERS=1 "${TEST_BIN_DIR}/sort" --normalize "$WORK_DIR/parallel_normalized.txt" > "$WORK_DIR/parallel_normalized_w1.out"
env NEWOS_SORT_WORKERS=4 "${TEST_BIN_DIR}/sort" --normalize "$WORK_DIR/parallel_normalized.txt" > "$WORK_DIR/parallel_normalized_w4.out"
assert_files_equal "$WORK_DIR/parallel_normalized_w1.out" "$WORK_DIR/parallel_normalized_w4.out" "sort --normalize produced different output at different worker counts"

cat > "$WORK_DIR/key_fields.txt" <<'EOF'
zeta:2:last
alpha:10:middle
beta:1:first
EOF
"${TEST_BIN_DIR}/sort" -t : -k 2,2 "$WORK_DIR/key_fields.txt" > "$WORK_DIR/key_fields_lex.out"
cat > "$WORK_DIR/key_fields_lex.expected" <<'EOF'
beta:1:first
alpha:10:middle
zeta:2:last
EOF
assert_files_equal "$WORK_DIR/key_fields_lex.expected" "$WORK_DIR/key_fields_lex.out" "sort -t/-k did not order by a separated lexical field"

"${TEST_BIN_DIR}/sort" -n -t : -k 2,2 "$WORK_DIR/key_fields.txt" > "$WORK_DIR/key_fields_numeric.out"
cat > "$WORK_DIR/key_fields_numeric.expected" <<'EOF'
beta:1:first
zeta:2:last
alpha:10:middle
EOF
assert_files_equal "$WORK_DIR/key_fields_numeric.expected" "$WORK_DIR/key_fields_numeric.out" "sort -n -t/-k did not order by a separated numeric field"

cat > "$WORK_DIR/blank_keys.txt" <<'EOF'
row-c    3
row-a    1
row-b    2
EOF
"${TEST_BIN_DIR}/sort" -k 2,2 "$WORK_DIR/blank_keys.txt" > "$WORK_DIR/blank_keys.out"
cat > "$WORK_DIR/blank_keys.expected" <<'EOF'
row-a    1
row-b    2
row-c    3
EOF
assert_files_equal "$WORK_DIR/blank_keys.expected" "$WORK_DIR/blank_keys.out" "sort -k did not order by a blank-separated field"

cat > "$WORK_DIR/dictionary.txt" <<'EOF'
a-2
a 1
a_0
a10
EOF
"${TEST_BIN_DIR}/sort" -d "$WORK_DIR/dictionary.txt" > "$WORK_DIR/dictionary.out"
cat > "$WORK_DIR/dictionary.expected" <<'EOF'
a 1
a_0
a10
a-2
EOF
assert_files_equal "$WORK_DIR/dictionary.expected" "$WORK_DIR/dictionary.out" "sort -d did not ignore non-dictionary characters"

printf 'a\002y\na\001z\naz\n' > "$WORK_DIR/nonprinting.txt"
"${TEST_BIN_DIR}/sort" -i "$WORK_DIR/nonprinting.txt" > "$WORK_DIR/nonprinting.out"
printf 'a\002y\na\001z\naz\n' > "$WORK_DIR/nonprinting.expected"
assert_files_equal "$WORK_DIR/nonprinting.expected" "$WORK_DIR/nonprinting.out" "sort -i did not ignore non-printing characters during comparison"

cat > "$WORK_DIR/months.txt" <<'EOF'
Dec report
Jan report
aug report
Mar report
EOF
"${TEST_BIN_DIR}/sort" -M "$WORK_DIR/months.txt" > "$WORK_DIR/months.out"
cat > "$WORK_DIR/months.expected" <<'EOF'
Jan report
Mar report
aug report
Dec report
EOF
assert_files_equal "$WORK_DIR/months.expected" "$WORK_DIR/months.out" "sort -M did not order month names"

cat > "$WORK_DIR/versions.txt" <<'EOF'
file-10
file-2
file-01
file-1
EOF
"${TEST_BIN_DIR}/sort" -V "$WORK_DIR/versions.txt" > "$WORK_DIR/versions.out"
cat > "$WORK_DIR/versions.expected" <<'EOF'
file-1
file-01
file-2
file-10
EOF
assert_files_equal "$WORK_DIR/versions.expected" "$WORK_DIR/versions.out" "sort -V did not order version-like text naturally"

cat > "$WORK_DIR/human_sizes.txt" <<'EOF'
1K
950
2M
1.5K
EOF
"${TEST_BIN_DIR}/sort" --human-numeric-sort "$WORK_DIR/human_sizes.txt" > "$WORK_DIR/human_sizes.out"
cat > "$WORK_DIR/human_sizes.expected" <<'EOF'
950
1K
1.5K
2M
EOF
assert_files_equal "$WORK_DIR/human_sizes.expected" "$WORK_DIR/human_sizes.out" "sort --human-numeric-sort did not order scaled sizes"

cat > "$WORK_DIR/key_human.txt" <<'EOF'
pkg-a 2M
pkg-b 512K
pkg-c 1G
EOF
"${TEST_BIN_DIR}/sort" --human-numeric-sort -k 2,2 "$WORK_DIR/key_human.txt" > "$WORK_DIR/key_human.out"
cat > "$WORK_DIR/key_human.expected" <<'EOF'
pkg-b 512K
pkg-a 2M
pkg-c 1G
EOF
assert_files_equal "$WORK_DIR/key_human.expected" "$WORK_DIR/key_human.out" "sort --human-numeric-sort did not apply to selected keys"

printf 'banana\nApple\ncarrot\n' > "$WORK_DIR/check_unsorted.txt"
if "${TEST_BIN_DIR}/sort" -c "$WORK_DIR/check_unsorted.txt" > /dev/null 2> "$WORK_DIR/check_unsorted.err"; then
    fail "sort -c accepted unsorted input"
fi
assert_file_contains "$WORK_DIR/check_unsorted.err" '^sort: disorder: Apple$' "sort -c did not report the first disorder"

if "${TEST_BIN_DIR}/sort" -C "$WORK_DIR/check_unsorted.txt" > "$WORK_DIR/check_quiet.out" 2> "$WORK_DIR/check_quiet.err"; then
    fail "sort -C accepted unsorted input"
fi
[ ! -s "$WORK_DIR/check_quiet.out" ] || fail "sort -C wrote output for an unsorted input"
[ ! -s "$WORK_DIR/check_quiet.err" ] || fail "sort -C reported disorder despite quiet mode"

printf 'Apple\nbanana\ncarrot\n' > "$WORK_DIR/check_sorted.txt"
"${TEST_BIN_DIR}/sort" -c "$WORK_DIR/check_sorted.txt" > /dev/null 2> "$WORK_DIR/check_sorted.err" || \
    fail "sort -c rejected already sorted input"

printf 'alpha\nbeta\n' > "$WORK_DIR/merge_a.txt"
printf 'beta\ngamma\n' > "$WORK_DIR/merge_b.txt"
"${TEST_BIN_DIR}/sort" -m -u "$WORK_DIR/merge_a.txt" "$WORK_DIR/merge_b.txt" > "$WORK_DIR/merge.out"
printf 'alpha\nbeta\ngamma\n' > "$WORK_DIR/merge.expected"
assert_files_equal "$WORK_DIR/merge.expected" "$WORK_DIR/merge.out" "sort -m -u did not merge sorted inputs correctly"

merge_args=""
value=1
while [ "$value" -le 8 ]; do
    printf '%03d\n' "$value" > "$WORK_DIR/merge_ok_$value.txt"
    merge_args="$merge_args $WORK_DIR/merge_ok_$value.txt"
    value=$((value + 1))
done
"${TEST_BIN_DIR}/sort" -m $merge_args > "$WORK_DIR/merge_limit_ok.out"
cat > "$WORK_DIR/merge_limit_ok.expected" <<'EOF'
001
002
003
004
005
006
007
008
EOF
assert_files_equal "$WORK_DIR/merge_limit_ok.expected" "$WORK_DIR/merge_limit_ok.out" "sort -m rejected or misordered eight inputs"

printf 'pear\napple\nbanana\n' > "$WORK_DIR/output_file.txt"
"${TEST_BIN_DIR}/sort" -o "$WORK_DIR/output_file.out" "$WORK_DIR/output_file.txt"
cat > "$WORK_DIR/output_file.expected" <<'EOF'
apple
banana
pear
EOF
assert_files_equal "$WORK_DIR/output_file.expected" "$WORK_DIR/output_file.out" "sort -o did not write sorted output to the requested file"

cp "$WORK_DIR/output_file.txt" "$WORK_DIR/output_in_place.txt"
"${TEST_BIN_DIR}/sort" -o "$WORK_DIR/output_in_place.txt" "$WORK_DIR/output_in_place.txt"
assert_files_equal "$WORK_DIR/output_file.expected" "$WORK_DIR/output_in_place.txt" "sort -o did not safely rewrite an input file after buffering it"

if "${TEST_BIN_DIR}/sort" -k 184467440737095516151 "$WORK_DIR/input.txt" > /dev/null 2> "$WORK_DIR/sort_key.err"
then
    fail "sort accepted an overflowing key specification"
fi
assert_file_contains "$WORK_DIR/sort_key.err" '^Usage: sort ' "sort did not reject an overflowing key specification"

awk 'BEGIN { for (value = 8192; value >= 1; --value) printf "%04d\n", value }' > "$WORK_DIR/max_lines.txt"
"${TEST_BIN_DIR}/sort" "$WORK_DIR/max_lines.txt" > "$WORK_DIR/max_lines.out"
assert_sequence "$WORK_DIR/max_lines.out" 1 8192 '%04d' "sort dropped or misordered buffered lines"

cat > "$WORK_DIR/default_prefix.txt" <<'EOF'
aa
b
a
EOF
"${TEST_BIN_DIR}/sort" "$WORK_DIR/default_prefix.txt" > "$WORK_DIR/default_prefix.out"
cat > "$WORK_DIR/default_prefix.expected" <<'EOF'
a
aa
b
EOF
assert_files_equal "$WORK_DIR/default_prefix.expected" "$WORK_DIR/default_prefix.out" "sort default comparator did not preserve prefix ordering"

awk 'BEGIN { for (value = 20000; value >= 1; --value) printf "%05d\n", value }' > "$WORK_DIR/external_lines.txt"
"${TEST_BIN_DIR}/sort" "$WORK_DIR/external_lines.txt" > "$WORK_DIR/external_lines.out"
assert_sequence "$WORK_DIR/external_lines.out" 1 20000 '%05d' "sort dropped or misordered external runs"

awk 'BEGIN { for (value = 12000; value >= 1; --value) printf "%04d\n", value % 300 }' > "$WORK_DIR/external_duplicates.txt"
"${TEST_BIN_DIR}/sort" -nu "$WORK_DIR/external_duplicates.txt" > "$WORK_DIR/external_duplicates.out"
assert_sequence "$WORK_DIR/external_duplicates.out" 0 299 '%04d' "sort -nu lost or repeated an external key"

cp "$WORK_DIR/external_lines.txt" "$WORK_DIR/external_in_place.txt"
"${TEST_BIN_DIR}/sort" -o "$WORK_DIR/external_in_place.txt" "$WORK_DIR/external_in_place.txt"
assert_files_equal "$WORK_DIR/external_lines.out" "$WORK_DIR/external_in_place.txt" "sort -o changed the external sort result"

merge_args=""
value=1
while [ "$value" -le 12 ]; do
    printf '%s\n' "$value" > "$WORK_DIR/merge_limit_$value.txt"
    merge_args="$merge_args $WORK_DIR/merge_limit_$value.txt"
    value=$((value + 1))
done
"${TEST_BIN_DIR}/sort" -m -n $merge_args > "$WORK_DIR/merge_limit.out"
assert_sequence "$WORK_DIR/merge_limit.out" 1 12 '%d' "sort -m lost or misordered dynamically stored inputs"

sort_bin="$TEST_BIN_DIR/sort"
printf '11x\n2 first\n10\n02 second\nno number\n+2.0 third\n-0\n-0.001\n' > "$WORK_DIR/prefix_numbers"
printf '%s\n' '-0.001' 'no number' '-0' '2 first' '02 second' '+2.0 third' 10 11x > "$WORK_DIR/prefix.expected"
"$sort_bin" -ns "$WORK_DIR/prefix_numbers" > "$WORK_DIR/prefix.out"
assert_files_equal "$WORK_DIR/prefix.expected" "$WORK_DIR/prefix.out" "sort numeric prefixes were unstable"
"$sort_bin" -nu "$WORK_DIR/prefix_numbers" > "$WORK_DIR/equal.out"
printf '%s\n' '-0.001' 'no number' '2 first' 10 11x > "$WORK_DIR/equal.expected"
assert_files_equal "$WORK_DIR/equal.expected" "$WORK_DIR/equal.out" "sort -nu lost the first equivalent key"
status=0
"$sort_bin" -Cnu "$WORK_DIR/prefix.expected" 2> "$WORK_DIR/check.err" || status=$?
assert_text_equals "$status" 1 "sort -Cnu must detect duplicate numeric values"
[ ! -s "$WORK_DIR/check.err" ] || fail "sort -Cnu printed a disorder diagnostic"

printf 'z 1 c\nb 1 b\na 1 a\n' | "$sort_bin" -k2 > "$WORK_DIR/open_key.out"
printf 'a 1 a\nb 1 b\nz 1 c\n' > "$WORK_DIR/open_key.expected"
assert_files_equal "$WORK_DIR/open_key.expected" "$WORK_DIR/open_key.out" "sort -k2 stopped before the end of the line"
printf '2:1:b\n1:20:y\n1:2:z\n1:02:a\n' > "$WORK_DIR/multi_key"
"$sort_bin" -nt: -k1,1 -k2,2 "$WORK_DIR/multi_key" > "$WORK_DIR/multi_key.out"
printf '1:02:a\n1:2:z\n1:20:y\n2:1:b\n' > "$WORK_DIR/multi_key.expected"
assert_files_equal "$WORK_DIR/multi_key.expected" "$WORK_DIR/multi_key.out" "sort ignored a numeric key or the full-line tiebreak"
"$sort_bin" -Cnt: -k1,1 -k2,2 "$WORK_DIR/multi_key.out"
"$sort_bin" --stable -nt: -k1,1 -k2,2 "$WORK_DIR/multi_key" > "$WORK_DIR/multi_key.stable"
printf '1:2:z\n1:02:a\n1:20:y\n2:1:b\n' > "$WORK_DIR/multi_key.expected"
assert_files_equal "$WORK_DIR/multi_key.expected" "$WORK_DIR/multi_key.stable" "sort --stable reordered numeric ties"
if "$sort_bin" -Cnt: -k1,1 -k2,2 "$WORK_DIR/multi_key.stable"; then fail "sort -Cn ignored numeric tie order"; fi
"$sort_bin" -Csnt: -k1,1 -k2,2 "$WORK_DIR/multi_key.stable"
printf 'x:a:1:Z\ny:a:1:A\nz:a:0:B\nx:a:1:A\n' |
    "$sort_bin" -t: -k2,3 -k4,4 -k1,1 > "$WORK_DIR/key-restart"
printf 'z:a:0:B\nx:a:1:A\ny:a:1:A\nx:a:1:Z\n' > "$WORK_DIR/key-restart.expected"
assert_files_equal "$WORK_DIR/key-restart.expected" "$WORK_DIR/key-restart" "sort did not restart field scanning for an earlier key"
awk 'BEGIN { for (i=0; i<20000; ++i) printf "shared-prefix-1234567890-%02d\n", (i*17)%5 }' > "$WORK_DIR/shared"
NEWOS_SORT_WORKERS=2 "$sort_bin" -ru "$WORK_DIR/shared" > "$WORK_DIR/shared.out"
printf 'shared-prefix-1234567890-%s\n' 04 03 02 01 00 > "$WORK_DIR/shared.expected"
assert_files_equal "$WORK_DIR/shared.expected" "$WORK_DIR/shared.out" "sort lost common-prefix ties during parallel merge"

printf '100E\n2E\n1E\n1.0002K\n1.0001K\n1024\n1KiB\n' | "$sort_bin" --human-numeric-sort -u > "$WORK_DIR/exact_sizes.out"
printf '1024\n1.0001K\n1.0002K\n1E\n2E\n100E\n' > "$WORK_DIR/exact_sizes.expected"
assert_files_equal "$WORK_DIR/exact_sizes.expected" "$WORK_DIR/exact_sizes.out" "human-size keys lost precision or saturated"
printf 'Dec\nJanuary\n???\nJAN\nNov\n' | "$sort_bin" -Mu > "$WORK_DIR/month_equal.out"
printf '???\nJanuary\nNov\nDec\n' > "$WORK_DIR/month_equal.expected"
assert_files_equal "$WORK_DIR/month_equal.expected" "$WORK_DIR/month_equal.out" "sort -M did not group equal month keys"

printf 'first:01\nleft:3\n' > "$WORK_DIR/left"
printf 'second:1\nright:2\n' > "$WORK_DIR/right"
"$sort_bin" -mnu -t: -k2,2 -o "$WORK_DIR/left" "$WORK_DIR/left" "$WORK_DIR/right"
printf 'first:01\nright:2\nleft:3\n' > "$WORK_DIR/merged.expected"
assert_files_equal "$WORK_DIR/merged.expected" "$WORK_DIR/left" "sort -mu lost a stable key or truncated an input"
for mode in -n -mn; do
    status=0
    "$sort_bin" "$mode" -o "$WORK_DIR/left" "$WORK_DIR/right" "$WORK_DIR/missing" 2> "$WORK_DIR/io.err" || status=$?
    assert_text_equals "$status" 2 "sort must distinguish input errors from disorder"
    assert_file_contains "$WORK_DIR/io.err" 'cannot open' "sort did not diagnose an input error"
    assert_files_equal "$WORK_DIR/merged.expected" "$WORK_DIR/left" "sort overwrote -o despite failed input"
done

# Exercise duplicate filtering, then force a real spill with multiple keys.
awk 'BEGIN { for (i = 0; i < 320000; ++i) print i % 7, i; print "-1 tail"; print "8 last" }' > "$WORK_DIR/spill.txt"
printf '%s\n' '-1 tail' '0 0' '1 1' '2 2' '3 3' '4 4' '5 5' '6 6' '8 last' > "$WORK_DIR/spill.expected"
NEWOS_SORT_WORKERS=3 "$sort_bin" -nu "$WORK_DIR/spill.txt" > "$WORK_DIR/spill.out"
assert_files_equal "$WORK_DIR/spill.expected" "$WORK_DIR/spill.out" "sort -u lost stable representatives across runs"
NEWOS_SORT_WORKERS=3 "$sort_bin" -nu -k1,1 -k1,1 "$WORK_DIR/spill.txt" > "$WORK_DIR/spill.multi"
assert_files_equal "$WORK_DIR/spill.expected" "$WORK_DIR/spill.multi" "repeating a key changed the selected records"
NEWOS_SORT_WORKERS=3 "$sort_bin" -nu -k1,1 -k3,3 "$WORK_DIR/spill.txt" > "$WORK_DIR/spill.multi"
assert_files_equal "$WORK_DIR/spill.expected" "$WORK_DIR/spill.multi" "a missing second numeric key was not zero"
NEWOS_SORT_WORKERS=3 "$sort_bin" -nu -k1,1 -k3,3 -k4,4 "$WORK_DIR/spill.txt" > "$WORK_DIR/spill.multi"
assert_files_equal "$WORK_DIR/spill.expected" "$WORK_DIR/spill.multi" "sort lost representatives when merging the in-memory tail"
printf '1:02:first\n+1:2.00:dup\n1:-3:low\n-0:2:zero\n1:1.5:fraction\n1:2:again\n1:1000000000:large\n' |
    "$sort_bin" -t: -nu -k1,1 -k2,2 > "$WORK_DIR/fallback"
printf '%s\n' '-0:2:zero' '1:-3:low' '1:1.5:fraction' '1:02:first' '1:1000000000:large' > "$WORK_DIR/fallback.expected"
assert_files_equal "$WORK_DIR/fallback.expected" "$WORK_DIR/fallback" "packed integer fallback changed order or lost the first representative"
printf '1:2:a\n-1:9:x\n1:02:b\n1:-1:y\n' | "$sort_bin" -t: -nr -k1,1 -k2,2 > "$WORK_DIR/packed"
printf '%s\n' '1:2:a' '1:02:b' '1:-1:y' '-1:9:x' > "$WORK_DIR/packed.expected"
assert_files_equal "$WORK_DIR/packed.expected" "$WORK_DIR/packed" "numeric reverse sort lost or reversed an equal-key pair"
awk 'BEGIN { for (i=0; i<18000; ++i) print i%3, i%4, i }' > "$WORK_DIR/key-ties"
printf '2 3 11\n2 2 2\n2 1 5\n2 0 8\n1 3 7\n1 2 10\n1 1 1\n1 0 4\n0 3 3\n0 2 6\n0 1 9\n0 0 0\n' > "$WORK_DIR/key-ties.expected"
NEWOS_SORT_WORKERS=2 "$sort_bin" -nru -k1,1 -k2,2 "$WORK_DIR/key-ties" > "$WORK_DIR/key-ties.out"
assert_files_equal "$WORK_DIR/key-ties.expected" "$WORK_DIR/key-ties.out" "secondary numeric order or first representative changed across workers"
printf 'abcdefghijklmnoZ\nabcdefghijklmnoA\nabcdefghijklmno\nabcdefghijklmn\n' |
    "$sort_bin" --normalize > "$WORK_DIR/prefix-ties.out"
printf 'abcdefghijklmn\nabcdefghijklmno\nabcdefghijklmnoA\nabcdefghijklmnoZ\n' > "$WORK_DIR/prefix-ties.expected"
assert_files_equal "$WORK_DIR/prefix-ties.expected" "$WORK_DIR/prefix-ties.out" "normalized keys sharing a cached prefix were misordered"
printf '0001 first\n1.0 duplicate\n-0 zero\nn/a equivalent\n1.25 decimal\n1 duplicate-again\n123456789123456789 long\n' |
    "$sort_bin" -nru > "$WORK_DIR/adaptive"
printf '123456789123456789 long\n1.25 decimal\n0001 first\n-0 zero\n' > "$WORK_DIR/adaptive.expected"
assert_files_equal "$WORK_DIR/adaptive.expected" "$WORK_DIR/adaptive" "sort -nru lost stability after switching to exact decimal keys"
printf 'aé\314\243Z\naé\314\243z\nae\314\243\314\201Z\n' | "$sort_bin" --normalize -fu > "$WORK_DIR/mixed"
printf 'aé\314\243Z\n' > "$WORK_DIR/mixed.expected"
assert_files_equal "$WORK_DIR/mixed.expected" "$WORK_DIR/mixed" "mixed ASCII spans broke combining order or folding"
awk 'BEGIN { for (i = 0; i < 3000; ++i) print (i % 3) - 1, i }' > "$WORK_DIR/ties"
awk 'BEGIN { for (j = 2; j >= 0; --j) for (i = j; i < 3000; i += 3) print j - 1, i }' > "$WORK_DIR/ties.expected"
"$sort_bin" -nrs "$WORK_DIR/ties" > "$WORK_DIR/ties.out"
assert_files_equal "$WORK_DIR/ties.expected" "$WORK_DIR/ties.out" "sort -nrs reversed equal records or confused signed keys"
awk 'BEGIN {for(i=0;i<20000;i++) printf "7 %05d\n",(i*29)%20000}' > "$WORK_DIR/radix-ties"
awk 'BEGIN {for(i=19999;i>=0;i--) printf "7 %05d\n",i}' > "$WORK_DIR/radix-expected"
NEWOS_SORT_WORKERS=2 "$sort_bin" -nr "$WORK_DIR/radix-ties" > "$WORK_DIR/radix-out"
assert_files_equal "$WORK_DIR/radix-expected" "$WORK_DIR/radix-out" "sort -nr omitted the reversed full-line tiebreak"
printf 'z%04194304d\na' 0 > "$WORK_DIR/oversize"
"$sort_bin" "$WORK_DIR/oversize" > "$WORK_DIR/oversize.out"
printf 'a\nz%04194304d\n' 0 > "$WORK_DIR/oversize.expected"
assert_files_equal "$WORK_DIR/oversize.expected" "$WORK_DIR/oversize.out" "sort rejected or truncated a record larger than a run"

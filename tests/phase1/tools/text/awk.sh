#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir awk)

note "phase1 text: awk"

printf 'alpha one\nbeta two three\nalpha four\n' > "$WORK_DIR/input.txt"
"${TEST_BIN_DIR}/awk" 'BEGIN { print "begin" } /alpha/ { print NR, NF, $2 } END { print "end", NR }' "$WORK_DIR/input.txt" > "$WORK_DIR/out.txt"
cat > "$WORK_DIR/expected.txt" <<'INNER'
begin
1 2 one
3 2 four
end 3
INNER
assert_files_equal "$WORK_DIR/expected.txt" "$WORK_DIR/out.txt" "awk BEGIN/END, NR, or NF handling regressed"

printf 'eins\302\240zwei\n' > "$WORK_DIR/unicode_space.txt"
"${TEST_BIN_DIR}/awk" '{ print NF }' "$WORK_DIR/unicode_space.txt" > "$WORK_DIR/unicode_nf.out"
assert_line_equals "$WORK_DIR/unicode_nf.out" '2' "awk did not split fields on Unicode whitespace"

printf ':x::12345678:rest\nabcdefghijk:y:z::\n' | "$TEST_BIN_DIR/awk" -F: '{print NR,$1,$4,$5,NF}' > "$WORK_DIR/fields"
printf '1  12345678 rest 5\n2 abcdefghijk   5\n' > "$WORK_DIR/fields.expected"
assert_files_equal "$WORK_DIR/fields.expected" "$WORK_DIR/fields" "awk lost empty or long delimited fields"
"$TEST_BIN_DIR/awk" 'BEGIN {for (i=0; i<5; ++i) print i++; print i}' > "$WORK_DIR/loop"
printf '0\n2\n4\n6\n' > "$WORK_DIR/loop.expected"
assert_files_equal "$WORK_DIR/loop.expected" "$WORK_DIR/loop" "awk lost side effects in a single print loop"

cat > "$WORK_DIR/script.awk" <<'INNER'
FNR == 1 { print FILENAME }
{ print prefix, FNR, $1 }
END { print "records", NR }
INNER
printf 'left:1\nleft:2\n' > "$WORK_DIR/left.txt"
printf 'right:3\n' > "$WORK_DIR/right.txt"
"${TEST_BIN_DIR}/awk" -F: -v prefix=tag -v OFS='|' -f "$WORK_DIR/script.awk" \
    "$WORK_DIR/left.txt" "$WORK_DIR/right.txt" > "$WORK_DIR/script.out"
cat > "$WORK_DIR/script.expected" <<EOF
$WORK_DIR/left.txt
tag|1|left
tag|2|left
$WORK_DIR/right.txt
tag|1|right
records|3
EOF
assert_files_equal "$WORK_DIR/script.expected" "$WORK_DIR/script.out" "awk -F/-v/-f or FNR/FILENAME handling regressed"

"${TEST_BIN_DIR}/awk" 'BEGIN { print ARGC }' "$WORK_DIR/left.txt" "$WORK_DIR/right.txt" > "$WORK_DIR/argc.out"
assert_line_equals "$WORK_DIR/argc.out" '3' "awk ARGC did not include awk plus input files"

printf 'alpha--beta--gamma' > "$WORK_DIR/records.txt"
"${TEST_BIN_DIR}/awk" -v RS='--' -v ORS='|' '{ print $0 }' "$WORK_DIR/records.txt" > "$WORK_DIR/records.out"
records_out=$(cat "$WORK_DIR/records.out")
assert_text_equals "$records_out" 'alpha|beta|gamma|' "awk RS/ORS handling failed"

awk_bin="$TEST_BIN_DIR/awk"
"$awk_bin" 'BEGIN { OFS="::"; ORS="|"; for(i=0;i<2048;++i) print i%7, -i, 1.25 }' > "$WORK_DIR/numeric.out"
"$awk_bin" 'BEGIN { for(i=0;i<2048;++i) printf "%d::%d::1.25|", i%7, -i }' > "$WORK_DIR/numeric.expected"
assert_files_equal "$WORK_DIR/numeric.expected" "$WORK_DIR/numeric.out" "numeric print lost bytes near a buffer boundary"
"$awk_bin" 'BEGIN {print "ready"}' "$WORK_DIR/does-not-exist" > "$WORK_DIR/begin.out"
assert_line_equals "$WORK_DIR/begin.out" 'ready' "BEGIN alone should not open input files"
"$awk_bin" 'BEGIN {} /alpha/ {} END {}' "$WORK_DIR/input.txt" > "$WORK_DIR/empty.out"
[ ! -s "$WORK_DIR/empty.out" ] || fail "empty actions should not imply print"
"$awk_bin" '/beta/' "$WORK_DIR/input.txt" > "$WORK_DIR/default.out"
assert_line_equals "$WORK_DIR/default.out" 'beta two three' "missing action did not imply print"

printf 'a b\nc:d:e' > "$WORK_DIR/change.txt"
"$awk_bin" '{
    print $1
    FS = ":"
    print $NF
} END { print NR, FNR, NF, $1, $NF, $0 }' "$WORK_DIR/change.txt" > "$WORK_DIR/change.out"
printf 'a\nb\nc\ne\n2 2 3 c e c:d:e\n' > "$WORK_DIR/change.expected"
assert_files_equal "$WORK_DIR/change.expected" "$WORK_DIR/change.out" "record fields or END state were lost"
printf 'end:last\n' | "$awk_bin" -F: '{ FS="," } END { print NF, $1, $NF }' > "$WORK_DIR/end.out"
assert_line_equals "$WORK_DIR/end.out" '2 end last' "END must use the separator in effect when the record was read"

for sep in '.' '|'; do
    printf 'a%sb%s\n' "$sep" "$sep" | "$awk_bin" -F "$sep" '{print NF,$1,$2,$NF}' > "$WORK_DIR/literal.out"
    assert_line_equals "$WORK_DIR/literal.out" '3 a b ' "single-character FS must be literal"
done
printf 'abc\nabxxcd\n' | "$awk_bin" -F 'x*' '{print NF,$1,$2}' > "$WORK_DIR/regex.out"
printf '1 abc \n2 ab cd\n' > "$WORK_DIR/regex.expected"
assert_files_equal "$WORK_DIR/regex.expected" "$WORK_DIR/regex.out" "empty separator matches discarded record bytes"
printf 'first\nx::y\nx||z\n' | "$awk_bin" 'NR == 1 { FS=":+" }
    NR == 2 { print $2; FS="[|]+" }
    NR == 3 { print $2 }' > "$WORK_DIR/change_regex.out"
printf 'y\nz\n' > "$WORK_DIR/change_regex.expected"
assert_files_equal "$WORK_DIR/change_regex.expected" "$WORK_DIR/change_regex.out" "FS retained a stale regex"

printf 'one\ntwo\n' | "$awk_bin" 'NR == 1 {NR=20; FNR=10} END {print NR,FNR}' > "$WORK_DIR/counters.out"
assert_line_equals "$WORK_DIR/counters.out" '21 11' "counter assignments did not update subsequent records"

printf '%0256d' 0 | tr 0 , > "$WORK_DIR/fields.txt"
printf 'last\n' >> "$WORK_DIR/fields.txt"
"$awk_bin" -F, '{print NF,$257,$NF}' "$WORK_DIR/fields.txt" > "$WORK_DIR/fields.out"
assert_line_equals "$WORK_DIR/fields.out" '257 last last' "fields after 256 were inaccessible"

printf '%065535d\n%0131073d' 0 0 > "$WORK_DIR/long.txt"
"$awk_bin" '{print}' "$WORK_DIR/long.txt" > "$WORK_DIR/long.out"
cat "$WORK_DIR/long.txt" > "$WORK_DIR/long.expected"
printf '\n' >> "$WORK_DIR/long.expected"
assert_files_equal "$WORK_DIR/long.expected" "$WORK_DIR/long.out" "terminated or final records were truncated"
printf '%065535d--next--' 0 > "$WORK_DIR/boundary.txt"
"$awk_bin" -v RS=-- '{print $0}' "$WORK_DIR/boundary.txt" > "$WORK_DIR/boundary.out"
printf '%065535d\nnext\n' 0 > "$WORK_DIR/boundary.expected"
assert_files_equal "$WORK_DIR/boundary.expected" "$WORK_DIR/boundary.out" "record separator spanning reads was lost"

printf '%04096dtail rest\nnext row\n' 0 > "$WORK_DIR/assign.txt"
"$awk_bin" '$1 ~ /tail$/ { x=$1 } END { printf "%s\n",x }' "$WORK_DIR/assign.txt" > "$WORK_DIR/assign.out"
printf '%04096dtail\n' 0 > "$WORK_DIR/assign.expected"
assert_files_equal "$WORK_DIR/assign.expected" "$WORK_DIR/assign.out" "long field regex, assignment or printf truncated text"

printf '%s\n' '-9223372036854775808' '42.5' | "$awk_bin" 'BEGIN { printf "%c %c %05d\n",65,"65",-42.5 }
    { printf "%d\n",$1 }' > "$WORK_DIR/numbers.out"
printf 'A 6 -0042\n-9223372036854775808\n42\n' > "$WORK_DIR/numbers.expected"
assert_files_equal "$WORK_DIR/numbers.expected" "$WORK_DIR/numbers.out" "awk printf conversions were incorrect"
"$awk_bin" 'BEGIN {
    for (i=1; i<=3; i++) printf "%%[%*.*d]%%\n", i == 1 ? -4 : 4, i, i
    f="%%:%d\n"; printf f, -5.5
    f="%s%%\n"; printf f, "done"
    if (0) printf "%"
}' > "$WORK_DIR/formats"
printf '%%[1   ]%%\n%%[  02]%%\n%%[ 003]%%\n%%:-5\ndone%%\n' > "$WORK_DIR/formats.expected"
assert_files_equal "$WORK_DIR/formats.expected" "$WORK_DIR/formats" "awk reused dynamic widths, precision or the wrong format"

for invalid in '{print $1,}' 'BEGIN {printf "%d"}' 'BEGIN {printf "%q",1}' 'BEGIN {printf "%2147483648s","x"}' \
    'BEGIN {printf "%.2147483648d",1}' 'BEGIN {printf "%d","9223372036854775808"}'; do
    if "$awk_bin" "$invalid" < /dev/null > /dev/null 2> "$WORK_DIR/error"; then
        fail "awk accepted invalid statement: $invalid"
    fi
    assert_diagnostic "$WORK_DIR/error" awk "awk failed without a diagnostic"
done
if "$awk_bin" '{print}' < "$WORK_DIR/long.txt" 1<&0 2> "$WORK_DIR/error"; then
    fail "awk did not signal an output failure"
fi
assert_file_contains "$WORK_DIR/error" 'write error' "awk misreported an output error"

"$awk_bin" -v limit=5 'BEGIN {
    for (i=1; i<=limit; ++i) {
        if (i == 3) continue
        printf "%s%03d", i == 1 ? "" : ":", (i * 11 + 1) % 7
    }
    print ""
    while (--i > 0) { if (i == 2) break; print "value=" i }
}' > "$WORK_DIR/loops"
printf '005:002:003:000\nvalue=5\nvalue=4\nvalue=3\n' > "$WORK_DIR/loops.expected"
assert_files_equal "$WORK_DIR/loops.expected" "$WORK_DIR/loops" "loop control, modulo, ternary or concatenation"
"$awk_bin" 'BEGIN { for (i=0; i<5; ++i) { total+=i; if (i==2) i="3" }; print total, i }' > "$WORK_DIR/step"
assert_text_equals "$(cat "$WORK_DIR/step")" '7 5' "awk reused a numeric step after reassignment to a string"
"$awk_bin" 'BEGIN { x=1; for(i=0;i<4;i=i+1) { if(i==2) x="5"; x=x+i }; print x, i, i%3 }' > "$WORK_DIR/update"
assert_line_equals "$WORK_DIR/update" '10 4 1' "awk self-update lost dynamic string conversion"
printf 'abc\000invalid' | "$awk_bin" '{print $1}' >/dev/null 2>"$WORK_DIR/error" && fail "awk accepted a NUL in a record"
assert_diagnostic "$WORK_DIR/error" awk "awk lost its binary-input diagnostic"

printf 'ignore 99\nkeep 4 8\nkeep 3\nstop\nkeep 999\n' | "$awk_bin" '
    $1 == "ignore" {next}
    $1 == "stop" {exit}
    $1 != "keep" || NF < 2 {next}
    {for (i=2; i<=NF; i++) sum += $i; ++count}
    END {printf "%d %.2f %d\n",sum,sum/count,NR}' > "$WORK_DIR/aggregate"
assert_line_equals "$WORK_DIR/aggregate" '15 7.50 4' "dynamic fields, arithmetic or next/exit"
assert_text_equals "$("$awk_bin" 'BEGIN {print 1+2*3, (1+2)*3, int(-7/2), 0 && 1/0, 1?42:1/0}')" \
    '7 9 -3 0 42' "awk precedence or short-circuit evaluation"
assert_text_equals "$("$awk_bin" 'BEGIN {s="caf\303\251"; print s, length(s)}')" \
    'café 4' "awk literal octal escapes or UTF-8 length"
assert_text_equals "$(printf '9223372036854775807 -9223372036854775808\n' | "$awk_bin" '{printf "%d %d",$1,$2}')" \
    '9223372036854775807 -9223372036854775808' "integer fields lost precision"
assert_text_equals "$("$awk_bin" 'BEGIN {printf "%d","1234.00000000000e3"}')" 1234000 "decimal exponent lost"
assert_text_equals "$(printf '%%d:%%s test\n' | "$awk_bin" '{printf $1, ($2 ~ /test/), $2}')" \
    '1:test' "dynamic format overwritten by regex argument"
rc=0
"$awk_bin" 'BEGIN {exit 7} END {print "done"}' "$WORK_DIR/does-not-exist" > "$WORK_DIR/exit" || rc=$?
assert_text_equals "$rc" 7 "awk explicit exit status"
assert_line_equals "$WORK_DIR/exit" 'done' "exit skipped END"
for invalid in 'BEGIN {break}' 'BEGIN {continue}' 'END {next}' 'BEGIN {print 1/0}' \
    'BEGIN {for(i=0;i<2;++i print i}' 'BEGIN {printf "%d", -9223372036854775809}'; do
    if "$awk_bin" "$invalid" </dev/null >/dev/null 2> "$WORK_DIR/error"; then fail "awk accepted $invalid"; fi
    assert_diagnostic "$WORK_DIR/error" awk "awk missing control flow or numeric diagnostic"
done

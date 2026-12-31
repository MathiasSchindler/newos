#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

WORK_DIR=$(phase1_text_workdir echo_printf)

note "phase1 text: echo/printf"

echo_out=$("${TEST_BIN_DIR}/echo" -n 'phase1 ready')
assert_text_equals "$echo_out" 'phase1 ready' "echo -n did not preserve the text exactly"

"${TEST_BIN_DIR}/echo" -e 'line1\nline2\tend' > "$WORK_DIR/echo_escape.out"
printf 'line1\nline2\tend\n' > "$WORK_DIR/echo_escape.expected"
assert_files_equal "$WORK_DIR/echo_escape.expected" "$WORK_DIR/echo_escape.out" "echo -e did not decode common escapes"

echo_literal_out=$("${TEST_BIN_DIR}/echo" -E 'left\nright')
assert_text_equals "$echo_literal_out" 'left\nright' "echo -E should leave backslash sequences untouched"

"$TEST_BIN_DIR/echo" -nX 'a\nb' > "$WORK_DIR/options"
printf '%s\n' '-nX a\nb' > "$WORK_DIR/expected"
assert_files_equal "$WORK_DIR/expected" "$WORK_DIR/options" "invalid echo option partially changed output"
span=$(printf '%017000d' 0)
"$TEST_BIN_DIR/echo" -Ee "$span"'\tA\cignored' tail > "$WORK_DIR/options"
printf '%s\tA' "$span" > "$WORK_DIR/expected"
assert_files_equal "$WORK_DIR/expected" "$WORK_DIR/options" "echo lost a long literal span or ignored the stop escape"

"${TEST_BIN_DIR}/printf" 'value:%04d:%s\n' 7 ok > "$WORK_DIR/printf.out"
printf 'value:0007:ok\n' > "$WORK_DIR/printf.expected"
assert_files_equal "$WORK_DIR/printf.expected" "$WORK_DIR/printf.out" "printf formatting output changed unexpectedly"

printf_cycle=$("${TEST_BIN_DIR}/printf" '%s:' A B C)
assert_text_equals "$printf_cycle" 'A:B:C:' "printf format cycling failed"

"${TEST_BIN_DIR}/printf" '%b' 'one\ntwo\n' > "$WORK_DIR/printf_b.out"
printf 'one\ntwo\n' > "$WORK_DIR/printf_b.expected"
assert_files_equal "$WORK_DIR/printf_b.expected" "$WORK_DIR/printf_b.out" "printf %b escape decoding failed"

printf_stop=$("${TEST_BIN_DIR}/printf" '%b%s' 'stop\c' tail)
assert_text_equals "$printf_stop" 'stop' "printf %b \\c did not stop output"

printf_q=$("${TEST_BIN_DIR}/printf" '%q' "can't stop")
assert_text_equals "$printf_q" "'can'\''t stop'" "printf %q shell quoting failed"

printf_float=$("${TEST_BIN_DIR}/printf" '%.3f|%.2e|%.4g' 12.5 12.5 12.5)
assert_text_equals "$printf_float" '12.500|1.25e+01|12.5' "printf floating formatting changed unexpectedly"

printf_special=$("${TEST_BIN_DIR}/printf" '%.1f|%e|%G|%f' -0 inf nan -infinity)
assert_text_equals "$printf_special" '-0.0|inf|NAN|-inf' "printf special floating formatting mismatch"

fmt="$TEST_BIN_DIR/printf"
"$fmt" '\317\372\355\376\x00\x41\101' > "$WORK_DIR/magic"
"$TEST_BIN_DIR/od" -A n -t x1 "$WORK_DIR/magic" > "$WORK_DIR/magic.hex"
assert_file_contains "$WORK_DIR/magic.hex" 'cf fa ed fe 00 41 41' "printf octal and hexadecimal format bytes"
"$fmt" '%b-%b!' 'a\0000b' '\0101\x42\cignored' > "$WORK_DIR/binary"
printf 'a\000b-AB' > "$WORK_DIR/binary.expected"
assert_files_equal "$WORK_DIR/binary.expected" "$WORK_DIR/binary" "printf %b lost bytes after NUL or ignored \\c"
long_arg=$(printf '%02048d' 1)
"$fmt" '%b:%q' "$long_arg" "$long_arg" > "$WORK_DIR/long"
printf "%s:'%s'" "$long_arg" "$long_arg" > "$WORK_DIR/long.expected"
assert_files_equal "$WORK_DIR/long.expected" "$WORK_DIR/long" "printf long escaped and quoted arguments"
assert_text_equals "$("$fmt" '%+08d|%#08x|%#.0o|% .3i' 12 0x2a 0 010)" \
    '+0000012|0x00002a|0| 008' "printf flags, alternate forms or numeric prefixes"
assert_text_equals "$("$fmt" '%2$s:%1$s;' a b c d)" 'b:a;d:c;' "printf positional cycling"
assert_text_equals "$("$fmt" '%*.*s|%#g|%g|%.0e|%.0f' -4 2 abc 100 100000 9.999 2.5)" \
    'ab  |100.000|100000|1e+01|2' "printf dynamic width, rounding or significant zeros"
assert_text_equals "$("$fmt" '%d:%u' -9223372036854775808 18446744073709551615)" \
    '-9223372036854775808:18446744073709551615' "printf integer limits"
for invalid in '%' '%z' '%0$s' '%2147483648d' '%.2147483648f' '%99999999999999999999$s' '\x'; do
    if "$fmt" "$invalid" 1 > /dev/null 2> "$WORK_DIR/error"; then fail "printf accepted $invalid"; fi
    assert_diagnostic "$WORK_DIR/error" printf "printf missing invalid format diagnostic"
done
for bad in 9223372036854775808 -9223372036854775809 12junk; do
    if "$fmt" '%d' "$bad" >/dev/null 2>&1; then fail "printf accepted invalid integer $bad"; fi
done
if "$fmt" '%s' test < "$WORK_DIR/magic" 1<&0 2> "$WORK_DIR/error"; then fail "printf ignored output failure"; fi
assert_file_contains "$WORK_DIR/error" 'write error' "printf missing write diagnostic"

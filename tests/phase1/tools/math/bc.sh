#!/bin/sh
set -eu

. "$(dirname "$0")/common.inc"

phase1_math_setup bc

bc_large_add=$("${TEST_BIN_DIR}/bc" '12345678901234567890 + 98765432109876543210' | tr -d '\r\n')
assert_text_equals "$bc_large_add" '111111111011111111100' "bc large addition failed"

"${TEST_BIN_DIR}/bc" --json '1+2; scale=4; 1/2' > "$WORK_DIR/bc_json.out"
assert_file_contains "$WORK_DIR/bc_json.out" '"schema":"newos.tool.v1"' "bc --json did not use the shared JSON envelope"
assert_file_contains "$WORK_DIR/bc_json.out" '"event":"bc_result"' "bc --json did not emit bc_result events"
assert_file_contains "$WORK_DIR/bc_json.out" '"text":"3"' "bc --json did not report the first result"
assert_file_contains "$WORK_DIR/bc_json.out" '"text":"0.5000"' "bc --json did not preserve formatted scale output"
assert_file_contains "$WORK_DIR/bc_json.out" '"obase":10' "bc --json did not report the output base"

bc_pow_64=$("${TEST_BIN_DIR}/bc" '2^64' | tr -d '\r\n')
assert_text_equals "$bc_pow_64" '18446744073709551616' "bc 2^64 failed"

bc_pow_100=$("${TEST_BIN_DIR}/bc" '2^100' | tr -d '\r\n')
assert_text_equals "$bc_pow_100" '1267650600228229401496703205376' "bc 2^100 failed"

bc_pow_tower_size=$("${TEST_BIN_DIR}/bc" '2^2^2^2^2' | wc -c | tr -d '[:space:]')
assert_text_equals "$bc_pow_tower_size" '19730' "bc larger power tower exceeded the bignum range"

bc_large_mul=$("${TEST_BIN_DIR}/bc" '999999999999 * 888888888888' | tr -d '\r\n')
assert_text_equals "$bc_large_mul" '888888888887111111111112' "bc large multiplication failed"

bc_abs=$("${TEST_BIN_DIR}/bc" 'abs(-42.5)' | tr -d '\r\n')
assert_text_equals "$bc_abs" '42.5' "bc abs() failed"

bc_integer_helpers=$("${TEST_BIN_DIR}/bc" 'gcd(48, 18); gcd(-48, 18); lcm(21, 6); lcm(0, 99); fact(10); factorial(0)' | tr -d '\r')
cat > "$WORK_DIR/bc_integer_helpers.expected" <<'EOF'
6
6
42
0
3628800
1
EOF
printf '%s\n' "$bc_integer_helpers" > "$WORK_DIR/bc_integer_helpers.out"
assert_files_equal "$WORK_DIR/bc_integer_helpers.expected" "$WORK_DIR/bc_integer_helpers.out" "bc integer helper functions failed"

bc_large_length=$("${TEST_BIN_DIR}/bc" 'length(12345678901234567890123456789012345678901234567890123456789012345678901234567890)' | tr -d '\r\n')
assert_text_equals "$bc_large_length" '80' "bc large length() failed"

bc_high_scale=$("${TEST_BIN_DIR}/bc" 'scale=30; 1/7' | tr -d '\r\n')
assert_text_equals "$bc_high_scale" '0.142857142857142857142857142857' "bc high-scale division failed"

bc_extended_scale_size=$("${TEST_BIN_DIR}/bc" 'scale=128; 1/3' | wc -c | tr -d '[:space:]')
assert_text_equals "$bc_extended_scale_size" '131' "bc extended scale division failed"

bc_decimal_mod=$("${TEST_BIN_DIR}/bc" '5.5 % 2' | tr -d '\r\n')
assert_text_equals "$bc_decimal_mod" '1.5' "bc decimal remainder failed"

bc_loop_control=$("${TEST_BIN_DIR}/bc" 'sum=0; for(i=0;i<10;i=i+1){ if(i==3) continue; if(i==6) break; sum=sum+i }; sum' | tr -d '\r\n')
assert_text_equals "$bc_loop_control" '12' "bc break/continue flow control failed"

bc_special_vars=$("${TEST_BIN_DIR}/bc" 'scale=9; scale; 1/8; obase=16; obase; ibase=16; A' | tr -d '\r')
cat > "$WORK_DIR/bc_special_vars.expected" <<'EOF'
9
0.125000000
10
A
EOF
printf '%s\n' "$bc_special_vars" > "$WORK_DIR/bc_special_vars.out"
assert_files_equal "$WORK_DIR/bc_special_vars.expected" "$WORK_DIR/bc_special_vars.out" "bc special variable cache behavior failed"

bc_math_mode=$("${TEST_BIN_DIR}/bc" -l 'pi > 3 && e > 2; scale' | tr -d '\r')
cat > "$WORK_DIR/bc_math_mode.expected" <<'EOF'
1
32
EOF
printf '%s\n' "$bc_math_mode" > "$WORK_DIR/bc_math_mode.out"
assert_files_equal "$WORK_DIR/bc_math_mode.expected" "$WORK_DIR/bc_math_mode.out" "bc -l constants or default scale failed"

bc_math_library=$("${TEST_BIN_DIR}/bc" -l 'scale=10; e(1); l(1); l(10); a(1); s(pi/2); c(pi); j(0,0); j(1,0); exp(0); sin(pi)' | tr -d '\r')
cat > "$WORK_DIR/bc_math_library.expected" <<'EOF'
2.7182818284
0.0000000000
2.3025850929
0.7853981633
1.0000000000
-1.0000000000
1.0000000000
0.0000000000
1.0000000000
0.0000000000
EOF
printf '%s\n' "$bc_math_library" > "$WORK_DIR/bc_math_library.out"
assert_files_equal "$WORK_DIR/bc_math_library.expected" "$WORK_DIR/bc_math_library.out" "bc math library functions failed"

bc_minmax=$("${TEST_BIN_DIR}/bc" 'min(-3, 8); max(1.25, 1.5)' | tr -d '\r')
cat > "$WORK_DIR/bc_minmax.expected" <<'EOF'
-3
1.5
EOF
printf '%s\n' "$bc_minmax" > "$WORK_DIR/bc_minmax.out"
assert_files_equal "$WORK_DIR/bc_minmax.expected" "$WORK_DIR/bc_minmax.out" "bc min()/max() failed"

bc_comments=$("${TEST_BIN_DIR}/bc" '1 + 2 # comment
/* skip */
3 + 4' | tr -d '\r')
cat > "$WORK_DIR/bc_comments.expected" <<'EOF'
3
7
EOF
printf '%s\n' "$bc_comments" > "$WORK_DIR/bc_comments.out"
assert_files_equal "$WORK_DIR/bc_comments.expected" "$WORK_DIR/bc_comments.out" "bc comment handling failed"

if "${TEST_BIN_DIR}/bc" 'while(1){}' > "$WORK_DIR/loop.out" 2> "$WORK_DIR/loop.err"; then
    fail "bc did not reject a runaway loop"
fi
assert_file_contains "$WORK_DIR/loop.err" 'loop iteration limit exceeded' "bc did not report the loop guard"

bc_bin="$TEST_BIN_DIR/bc"
assert_text_equals "$("$bc_bin" '-.125')" '-0.125' "bc treated a negative literal as an option"
"$bc_bin" '1.9/2; 1.2^3; length(12.340); length(.00120); length(0.000); sqrt(2.25); scale(sqrt(0.00))
scale=3; -1/8; -.050; 1.234^3; 0.002^-2; 1.0^100000; -1.000%7; scale(1%3.0); 1%0.003' > "$WORK_DIR/decimal.out"
cat > "$WORK_DIR/decimal.expected" <<'EOF'
0
1.7
5
3
3
1.50
2
-0.125
-0.050
1.879
250000.000
1.000
-0.006
4
0.000001
EOF
assert_files_equal "$WORK_DIR/decimal.expected" "$WORK_DIR/decimal.out" "bc decimal sign, scale, or truncation changed"

"$bc_bin" 'ibase=2;1101.11;ibase=A;obase=16;255.50;-.125;obase=2;0.25' > "$WORK_DIR/bases.out"
printf '13.75\nFF.80\n-0.200\n0.0100000\n' > "$WORK_DIR/bases.expected"
assert_files_equal "$WORK_DIR/bases.expected" "$WORK_DIR/bases.out" "bc lost fractional digits when converting bases"
"$bc_bin" 'obase=2;2^80000' > "$WORK_DIR/binary.out"
printf '1%080000d\n' 0 > "$WORK_DIR/binary.expected"
assert_files_equal "$WORK_DIR/binary.expected" "$WORK_DIR/binary.out" "bc truncated output longer than its decimal capacity"

"$bc_bin" 'n=999999999999999; n+(n=2); last; n
for(i=0;i<3;i=i+1) if(i==1) continue; i
while(0) if(1) 7; 5
i=0; while(i<10000) i=i+1; i
x=3<5; x; 2^3^2' > "$WORK_DIR/control.out"
printf '1000000000000001\n1000000000000001\n2\n3\n5\n10000\n1\n3\n512\n' > "$WORK_DIR/control.expected"
assert_files_equal "$WORK_DIR/control.expected" "$WORK_DIR/control.out" "bc lost variable values, loop position, or precedence"
"$bc_bin" 'for(i=0;i<3;i=i+1){10; if(i==0) ibase=2 else ibase=A}
x=999999998; for(i=0;i<4;i=i+1){x=x+1;x}; x=x-3; x
for(j=0;j<2;j=j+1){for(k=0;k<4;k=k+1){if(k==1) continue; if(k==3) break; j*10+k}}
if(0) 1/0; -1.20+0.20; 999999999*999999999' > "$WORK_DIR/compiled"
printf '10\n2\n10\n999999999\n1000000000\n1000000001\n1000000002\n999999999\n0\n2\n10\n12\n-1.00\n999999998000000001\n' > "$WORK_DIR/compiled.expected"
assert_files_equal "$WORK_DIR/compiled.expected" "$WORK_DIR/compiled" "bc reused stale literals, lost loop flow or failed to promote arithmetic"
if "$bc_bin" 'for(i=0;i<2;i=i+1) scale=i*300' >/dev/null 2>"$WORK_DIR/error"; then fail "bc skipped validation of repeated setting assignments"; fi
assert_file_contains "$WORK_DIR/error" 'scale out of range' "bc missing repeated assignment error"

"$bc_bin" -l 'scale=10; s(1000); c(-1000); e(100)' > "$WORK_DIR/math.out"
printf '0.8268795405\n0.5623790762\n26881171418161354484126255515800135873611118.7737419224\n' > "$WORK_DIR/math.expected"
assert_files_equal "$WORK_DIR/math.expected" "$WORK_DIR/math.out" "bc failed range reduction or exponential precision"

printf '/*%020000d*/\nscale=2; -1/4\n' 0 | "$bc_bin" --json > "$WORK_DIR/large-json.out"
assert_file_contains "$WORK_DIR/large-json.out" '"text":"-0.25","scale":2,"obase":10' "bc long input or JSON scale regressed"
for invalid in '1.2.3' '3 4' '1/0' '2^1.2' 'j(-9223372036854775808,1)' 'j(1.5,1)'; do
    if "$bc_bin" "$invalid" > /dev/null 2> "$WORK_DIR/error"; then
        fail "bc accepted invalid expression: $invalid"
    fi
    assert_file_contains "$WORK_DIR/error" '^bc:' "bc failed without a diagnostic"
done
if printf '0.%0257d\n' 1 | "$bc_bin" > /dev/null 2> "$WORK_DIR/error"; then
    fail "bc silently mis-scaled an over-precision literal"
fi
for mode in '' '--json'; do
    if "$bc_bin" $mode '1+2' 1< /dev/null 2> "$WORK_DIR/error"; then
        fail "bc ignored an output failure"
    fi
    assert_file_contains "$WORK_DIR/error" 'failed to write output' "bc did not diagnose a failed write"
done
